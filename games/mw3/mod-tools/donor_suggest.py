"""Rank the installed MW3 mechs by how well an imported model could move like them.

The knees must bend the same way, or the fit is refused. A mech whose movements can't be
exported yet is never suggested. The others are ordered by how close their legs and bodies are
in proportion. Every length is divided by the height of the
body without antennas, so the sizes of the two models don't matter.
"""

from __future__ import annotations

import json
import math
import os
import tempfile
from pathlib import Path

import numpy as np

from donor_body_height import body_height, controller_triangles, scene_triangles
from donor_fit import (
    DATA,
    NATIVE_TO_DONOR,
    FitError,
    _array,
    _check,
    _definition_value,
    _knee_kind,
    _transform_scene,
    _verified,
    basis_from_sides,
    controller_standing,
    map_joints,
    select_joints,
    source_basis,
)
from donor_movement_ranges import MovementRangesError, movement_ranges
from mech_model_converter.data import Budget, read_json
from mech_model_converter.glb import Glb
from mw3_donor import _schema, decode, local_path, read_controller

# The importer never writes a larger preview than this.
MAX_PREVIEW_BYTES = 64 * 1024 * 1024

# Raise this whenever a measurement below changes, so that saved ones are taken again.
MEASUREMENT_VERSION = 2

LEG_MEASURES = ("thigh", "calf", "ankle_height", "hip_height", "hip_width")
BODY_MEASURES = ("shoulder_height", "shoulder_width", "width")
# A mech's gait comes mostly from its legs, so they count twice as much as the body.
LEG_WEIGHT = 2

# The joints that are measured, with the MW3 control that turns at the same place.
MEASURED_JOINTS = {
    "Thigh_Left": "lthigh",
    "Thigh_Right": "rthigh",
    "Calf_Left": "lcalf",
    "Calf_Right": "rcalf",
    "Foot0_Left": "lfoot",
    "Foot0_Right": "rfoot",
    "Upperarm_Left": "larm",
    "Upperarm_Right": "rarm",
}


def measure(joints, triangles):
    """Return the proportions of a mech that faces +X with Z up."""
    height = body_height(triangles)
    ground = triangles[:, :, 2].min()

    def length(first, second):
        sides = [
            np.linalg.norm(joints[f"{first}_{side}"] - joints[f"{second}_{side}"])
            for side in ("Left", "Right")
        ]
        return float(np.mean(sides)) / height

    def level(name):
        sides = [joints[f"{name}_{side}"][2] for side in ("Left", "Right")]
        return float(np.mean(sides) - ground) / height

    def spacing(name):
        return float(abs(joints[f"{name}_Left"][1] - joints[f"{name}_Right"][1])) / height

    result = {
        "thigh": length("Thigh", "Calf"),
        "calf": length("Calf", "Foot0"),
        "ankle_height": level("Foot0"),
        "hip_height": level("Thigh"),
        "hip_width": spacing("Thigh"),
        "width": float(np.ptp(triangles[:, :, 1])) / height,
    }
    if "Upperarm_Left" in joints and "Upperarm_Right" in joints:
        result["shoulder_height"] = level("Upperarm")
        result["shoulder_width"] = spacing("Upperarm")
    return result


def difference(first, second):
    """Return how far apart two sets of proportions are, as a share of the body height."""

    def average(names):
        shared = [name for name in names if name in first and name in second]
        return float(np.mean([abs(first[name] - second[name]) for name in shared]))

    return (LEG_WEIGHT * average(LEG_MEASURES) + average(BODY_MEASURES)) / (LEG_WEIGHT + 1)


def measure_import(import_path, chosen_basis):
    """Return an imported model's knee direction and proportions, in the pose of its file."""
    root = import_path.parent
    imports = decode(import_path.read_bytes())
    _schema(imports, "donor-import")
    _check(
        bool(imports["skeleton"]),
        "skeleton",
        "This model has no skeleton, so Studio can't compare its legs with the MW3 mechs.",
    )
    skeleton = decode(_verified(root, imports["skeleton"]).read_bytes())
    _schema(skeleton, "donor-skeleton")
    canonical = read_json(DATA / "joints/canonical-v1.json")
    table = "mw5-v1.json" if imports["source_kind"] == "mw5" else "file-v1.json"
    aliases = read_json(DATA / "joints" / table)["aliases"]
    direct, _, _ = map_joints(skeleton, aliases, {})
    orientation = chosen_basis or imports["basis"]
    if orientation["forward"] == "unverified":
        orientation = basis_from_sides(orientation, skeleton, direct) or orientation
    basis = source_basis(orientation)
    selected = select_joints(skeleton, aliases, direct, canonical, {})
    worlds = {key: _array(joint["rest"]) for key, joint in skeleton["joints"].items()}
    reverse_knees = bool(_knee_kind(selected, worlds, basis))
    joints = {
        name: (basis @ worlds[selected[name]])[:3, 3]
        for name in MEASURED_JOINTS
        if name in selected
    }
    if imports.get("preview"):
        # The same triangles as the exterior, without the textures that make that file large.
        scene = read_json(_verified(root, imports["preview"]), MAX_PREVIEW_BYTES)
    else:
        scene = Glb(_verified(root, imports["exterior"]), Budget(), lazy_accessors=True).scene()
    _transform_scene(scene, basis)
    return reverse_knees, measure(joints, scene_triangles(scene))


def measure_mw3_mech(folder):
    """Return the knee direction and proportions of a mech that read_controller decoded."""
    summary = decode((folder / "stock-summary.json").read_bytes())
    controller = decode(_verified(folder, summary["controllers"][0]).read_bytes())
    stand = decode(_verified(folder, summary["motions"]["stand"]).read_bytes())
    definition = decode(_verified(folder, summary["definition"]).read_bytes())
    references, worlds = controller_standing(controller, stand)
    triangles = controller_triangles(controller, worlds, NATIVE_TO_DONOR)
    joints = {
        name: references[control][:3, 3]
        for name, control in MEASURED_JOINTS.items()
        if control in references
    }
    reverse_knees = str(_definition_value(definition, "chicken")).lower() in ("true", "1")
    return summary["containers"], {
        "reverse_knees": reverse_knees,
        "proportions": measure(joints, triangles),
        # Kept as the game has it, so that the rule for refusing a mech can change later.
        "motion": _motion_block(definition),
    }


def _motion_block(definition):
    """Return the part of a definition that describes the movements."""
    if isinstance(definition, list):
        for index, item in enumerate(definition[:-1]):
            if item == "motion":
                return definition[index + 1]
        for item in definition:
            found = _motion_block(item)
            if found is not None:
                return found
    return None


def _is_measurement(value):
    """Say whether a saved measurement can be used; the file could be damaged or edited."""
    if not isinstance(value, dict) or type(value.get("reverse_knees")) is not bool:
        return False
    if "motion" not in value:
        return False
    proportions = value.get("proportions")
    if not isinstance(proportions, dict) or not set(LEG_MEASURES) < set(proportions):
        return False
    return "width" in proportions and all(
        type(number) in (int, float) and math.isfinite(number) for number in proportions.values()
    )


def read_saved(path, install):
    """Return the saved measurements, or nothing if the game files are different now."""
    nothing = {"version": MEASUREMENT_VERSION, "containers": {}, "mechs": {}}
    if not path.is_file():
        return nothing
    try:
        saved = decode(path.read_bytes())
        if saved["version"] != MEASUREMENT_VERSION or not saved["containers"]:
            return nothing
        for record in saved["containers"].values():
            _verified(install, record)
        mechs = {name: row for name, row in saved["mechs"].items() if _is_measurement(row)}
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        # Losing saved measurements only costs the time to take them again.
        return nothing
    return dict(saved, mechs=mechs)


def write_saved(path, saved):
    """Replace the file in one step, so that a second Studio never reads half of it."""
    path.parent.mkdir(parents=True, exist_ok=True)
    handle, temporary = tempfile.mkstemp(prefix=".measurements-", dir=path.parent)
    with os.fdopen(handle, "w", encoding="utf-8") as stream:
        json.dump(saved, stream, allow_nan=False)
    os.replace(temporary, path)


def measure_installed(names, saved_path, work_folder, runtime, install):
    """Return the measurements of these mechs, reading only the new ones from the game."""
    saved = read_saved(saved_path, install)
    missing = [name for name in names if name not in saved["mechs"]]
    for name in missing:
        request = work_folder / f"{name}.json"
        output = work_folder / name
        request.write_text(
            json.dumps({"version": 1, "motion_donor": name, "output": str(output)}),
            encoding="utf-8",
        )
        read_controller(request, runtime, install)
        containers, measured = measure_mw3_mech(output)
        _check(
            not saved["containers"] or saved["containers"] == containers,
            "suggestion",
            "The MW3 game files changed while they were read. Open this window again.",
        )
        saved["containers"] = containers
        saved["mechs"][name] = measured
    if missing:
        write_saved(saved_path, saved)
    return {name: saved["mechs"][name] for name in names}


def refuse_movements(mechs):
    """Return why an import can't move like some of these mechs, by name."""
    reasons = {}
    for name, mech in mechs.items():
        try:
            movement_ranges(["motion", mech["motion"]])
        except MovementRangesError as error:
            reasons[name] = str(error)
    return reasons


def suggest(import_path, chosen_basis, mechs, refusals):
    """Return the import's knee direction and the usable mechs, best one first."""
    reverse_knees, proportions = measure_import(import_path, chosen_basis)
    ranking = rank(reverse_knees, proportions, mechs)
    if not ranking:
        bend = "backwards" if reverse_knees else "forwards"
        raise FitError("knees", f"No installed MW3 mech has knees that bend {bend}.")
    usable = [row for row in ranking if row["name"] not in refusals]
    if not usable:
        names = ", ".join(row["name"].capitalize() for row in ranking)
        raise FitError(
            "refused",
            "This model's knees bend like those of "
            f"{names}, but none of these can be used yet. The list says why.",
        )
    return reverse_knees, usable


def rank(reverse_knees, proportions, mechs):
    """Return the mechs with matching knees, closest proportions first."""
    rows = [
        {"name": name, "difference": difference(proportions, mech["proportions"])}
        for name, mech in mechs.items()
        if mech["reverse_knees"] == reverse_knees
    ]
    return sorted(rows, key=lambda row: (row["difference"], row["name"]))


def run_donor_suggest(request_path, runtime, install):
    request_path = local_path(Path(request_path))
    request = decode(request_path.read_bytes(), 128 * 1024)
    _schema(request, "donor-suggest-request")
    import_path = local_path(Path(request["import"]))
    saved_path = local_path(Path(request["measurements"]))
    install = local_path(Path(install))
    with tempfile.TemporaryDirectory(prefix=".measure-", dir=request_path.parent) as work:
        mechs = measure_installed(
            request["motion_donors"], saved_path, Path(work), Path(runtime), install
        )
    refusals = refuse_movements(mechs)
    result = {
        "ok": True,
        "reverse_knees": None,
        "ranking": [],
        "refusals": [{"name": name, "reason": reason} for name, reason in refusals.items()],
        "problem": None,
    }
    try:
        result["reverse_knees"], result["ranking"] = suggest(
            import_path, request["source_basis"], mechs, refusals
        )
    except FitError as error:
        # The list must show the unusable mechs, even when nothing can be suggested.
        result["problem"] = {"context": error.context, "message": error.detail}
    return result
