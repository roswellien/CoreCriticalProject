"""Project v1 validation and deterministic BWMESH4/BWTEX1 serialization.

The existing runtime solver consumes absolute donor-space rest matrices and
bone-local corners. Ownership controls motion; visibility controls native draw
and limb removal. They are deliberately separate project assignments.
"""

import hashlib
import json
import math
import os
import re
import struct
import subprocess
import tempfile
from collections import Counter, defaultdict
from pathlib import Path

from .data import (
    Budget,
    ConversionError,
    fields,
    identifier,
    inverse,
    matrix,
    multiply,
    name,
    normal,
    normalization,
    number,
    point,
    read_json,
    require,
    require_cockpit,
    safe_name,
    vector,
)
from .glb import Glb

REQUIRED_BONES = (
    "Pelvis",
    "Torso_Twist",
    "Upperarm_Left",
    "Upperarm_Right",
    "Forearm_Left",
    "Forearm_Right",
    "Thigh_Left",
    "Thigh_Right",
    "Calf_Left",
    "Calf_Right",
    "Foot0_Left",
    "Foot0_Right",
)
REQUIRED_REFERENCES = (
    "hip",
    "torso",
    "larm",
    "rarm",
    "lfoot",
    "rfoot",
    "lthigh",
    "rthigh",
    "lcalf",
    "rcalf",
)
MAX_CORNERS = 60000  # Triangle-aligned, within the reader's 65,535-corner limit.
MAX_BATCHES = 256
SOURCE_SUFFIXES = (".blend", ".glb", ".json")
# The native damage pieces cpit_effects_explosion toggles (runtime/mw3-re/docs/cockpit-damage.md).
COCKPIT_PIECES = tuple(
    f"{kind}{index:02}" for kind in ("crack", "ding", "hcrack") for index in (1, 2, 3)
)
# Node names the cockpit converter generates under the cage; the cage may not reuse one.
COCKPIT_NODES = ("grill", "dbase", "g1", "cpit_ania", "cpit_anib", "cpit_anic") + COCKPIT_PIECES


def _rig(project):
    rig = project["rig"]
    fields(
        rig, ["bones", "references", "hip_drop", "walk_x", "walk_z", "ground_reference"], [], "rig"
    )
    require(type(rig["ground_reference"]) is bool, "rig.ground_reference", "expected Boolean")
    drop = number(rig["hip_drop"], "rig.hip_drop")
    require(0 <= drop <= 10, "rig.hip_drop", "must be between 0 and 10")
    vector(rig["walk_x"], 2, "rig.walk_x")
    vector(rig["walk_z"], 2, "rig.walk_z")
    bones, references = rig["bones"], rig["references"]
    require(isinstance(bones, list) and 0 < len(bones) <= 256, "rig.bones", "expected 1–256 bones")
    require(
        isinstance(references, list) and 0 < len(references) <= 128,
        "rig.references",
        "expected 1–128 references",
    )
    lookup = {}
    for index, bone in enumerate(bones):
        fields(bone, ["name", "control", "parent", "rest"], [], f"bone {index}")
        label = name(bone["name"], f"bone {index}")
        name(bone["control"], label, optional=True)
        require(label not in lookup, label, "duplicate bone")
        lookup[label] = index
        require(
            type(bone["parent"]) is int and -1 <= bone["parent"] < index,
            label,
            "parent must precede bone",
        )
        matrix(bone["rest"], label)
    reference_names = set()
    for reference in references:
        fields(reference, ["name", "rest"], [], "reference")
        label = name(reference["name"], "reference")
        require(label not in reference_names, label, "duplicate reference")
        reference_names.add(label)
        matrix(reference["rest"], f"reference {label}")
    require(set(REQUIRED_BONES) <= lookup.keys(), "rig", "missing required canonical donor bones")
    require(
        set(REQUIRED_REFERENCES) <= reference_names, "rig", "missing required source references"
    )
    for bone in bones:
        require(
            not bone["control"] or bone["control"] in reference_names,
            bone["name"],
            "unknown control reference",
        )
    # These are orientation/scale sanity checks, not a new motion solver.
    for side in ("Left", "Right"):
        thigh, calf, foot = [
            bones[lookup[f"{part}_{side}"]]["rest"] for part in ("Thigh", "Calf", "Foot0")
        ]
        require(
            thigh[11] > calf[11] > foot[11],
            f"rig {side} leg",
            "wrong axes: expected +Z up in donor rest",
        )
        require(
            all(
                sum((a[k] - b[k]) ** 2 for k in (3, 7, 11)) > 1e-8
                for a, b in ((thigh, calf), (calf, foot))
            ),
            side,
            "zero leg segment",
        )
    return bones, references, lookup


def _project(project):
    fields(
        project,
        [
            "version",
            "model",
            "motion_donor",
            "target_height",
            "donor_height",
            "normalization",
            "rig",
            "lods",
            "materials",
        ],
        ["triangle_owner", "cockpit"],
        "project",
    )
    require(
        type(project["version"]) is int and project["version"] == 1,
        "project.version",
        "unsupported version",
    )
    identifier(project["model"], "model")
    identifier(project["motion_donor"], "motion_donor")
    height = number(project["target_height"], "target_height")
    donor = number(project["donor_height"], "donor_height")
    require(
        donor > 0 and 0.5 <= height / donor <= 2,
        "target_height",
        "outside 0.5–2 times donor standing height",
    )
    require(
        project.get("triangle_owner", "strict") in ("strict", "majority"),
        "triangle_owner",
        "expected strict or majority",
    )
    normalization(project["normalization"])
    bones, references, lookup = _rig(project)
    require(
        isinstance(project["lods"], list) and len(project["lods"]) == 2,
        "lods",
        "LOD 0 and LOD 1 required",
    )
    for lod, config in enumerate(project["lods"]):
        context = f"LOD {lod}"
        fields(
            config,
            ["source", "parts", "controls", "emitters"],
            ["objects", "collection", "armature", "armature_world", "height_tolerance"],
            context,
        )
        tolerance = number(config.get("height_tolerance", 0.02), context)
        require(0 <= tolerance <= 0.1, context, "height_tolerance must be 0–0.1")
        require(isinstance(config["source"], str) and config["source"], context, "source required")
        for field in ("controls", "emitters"):
            values = config[field]
            require(
                isinstance(values, list) and len(values) == len(set(values)),
                context,
                f"ambiguous {field}",
            )
            for value in values:
                name(value, context)
        require(
            {r["name"] for r in references} <= set(config["controls"]),
            context,
            "missing reference control",
        )
        require(
            set(config["emitters"]) <= set(config["controls"]),
            context,
            "emitter must be a control node",
        )
        if "armature_world" in config:
            require("armature" in config, context, "armature_world requires armature")
            matrix(config["armature_world"], context)
        _selection(config, config["source"], context, require)
        require(
            isinstance(config["parts"], dict) and config["parts"], context, "part mapping required"
        )
        for label, part in config["parts"].items():
            fields(part, ["visibility"], ["bone", "groups"], f"{context}, object {label}")
            require(
                ("bone" in part) != ("groups" in part), label, "supply bone or groups, exclusively"
            )
            require(
                "groups" not in part or isinstance(part["groups"], dict),
                label,
                "groups must be an object",
            )
            mapped = [part["bone"]] if "bone" in part else list(part["groups"].values())
            require(mapped and all(b in lookup for b in mapped), label, "unmapped canonical bone")
            require(isinstance(part["visibility"], dict), label, "visibility mapping required")
            for control, emitter in part["visibility"].items():
                require(
                    control in config["controls"] and emitter in config["emitters"],
                    f"{context}, object {label}",
                    f"unknown owner/visibility {control}/{emitter}",
                )
    _material_map(project["materials"], "materials", "material", 256, require)
    names = [m.get("output_name", label) for label, m in project["materials"].items()]
    require(len(set(names)) == len(names), "materials", "duplicate output material names")
    if "cockpit" in project:
        _cockpit_section(project)
    return bones, references, lookup


def validate_project(project):
    """Validate candidate input with the same contract used by conversion."""
    return _project(project)


def _selection(config, source, context, check):
    """The Blender collection/armature and exact object selectors shared by LODs and cockpits.

    `check(condition, context, message)` raises the caller's error type.
    """
    for selector in ("collection", "armature"):
        if selector in config:
            check(
                isinstance(config[selector], str) and bool(config[selector].strip()),
                f"{context}.{selector}",
                "expected non-empty string",
            )
    check(
        Path(source).suffix.lower() == ".blend"
        or not any(key in config for key in ("collection", "armature", "armature_world")),
        context,
        "collection/armature selectors require a Blender source",
    )
    if "objects" in config:
        check(
            isinstance(config["objects"], list)
            and all(isinstance(n, str) and n for n in config["objects"])
            and len(set(config["objects"])) == len(config["objects"]),
            context,
            "ambiguous object selection",
        )


def _material_map(materials, field, prefix, maximum, check):
    """Material assignments: exact source name to one of image, color or source_base_color.

    The LOD map and the cockpit map share these rules; output names are checked by the caller
    (the cockpit holds them to stricter rules).
    """
    check(
        isinstance(materials, dict) and 0 < len(materials) <= maximum,
        field,
        f"expected 1–{maximum} assignments",
    )
    for label, material in materials.items():
        context = f"{prefix} {label}"
        check(isinstance(material, dict), context, "expected an object")
        check(
            material.keys() <= {"image", "color", "source_base_color", "output_name"},
            context,
            "unknown field",
        )
        if field == "materials":
            name(material.get("output_name", label), context)
        # LOD errors keep their historical bare-label context; cockpit errors name the map.
        where = label if field == "materials" else context
        check(
            len(set(material) - {"output_name"}) == 1,
            where,
            "choose image, color or source_base_color",
        )
        if "image" in material:
            check(
                isinstance(material["image"], str) and material["image"],
                where,
                "image path required",
            )
        if "color" in material and field == "materials":
            values = vector(material["color"], 3, label)
            require(all(0 <= v <= 1 for v in values), label, "color must be 0–1")
        elif "color" in material:
            values = material["color"]
            check(
                isinstance(values, list)
                and len(values) == 3
                and all(type(v) in (int, float) and math.isfinite(v) for v in values)
                and all(0 <= v <= 1 for v in values),
                where,
                "color must be three numbers 0–1",
            )
        if "source_base_color" in material:
            check(material["source_base_color"] is True, where, "source_base_color must be true")


def cockpit_output_name(cockpit, label):
    """The BWTEX1 image and marks name of cockpit source material `label`."""
    return cockpit["materials"][label].get("output_name", label)


def cockpit_cage(project):
    return project["cockpit"].get("cage", f"{project['model']}_cage")


def cockpit_roles(cockpit):
    """Source material name to its role: "glass", ("screen", slot) or ("damage", piece)."""
    roles = {}
    for label in cockpit["glass"]:
        roles[label] = "glass"
    for screen in cockpit.get("screens", []):
        roles[screen["material"]] = ("screen", screen["slot"])
    for entry in cockpit.get("damage", []):
        roles[entry["material"]] = ("damage", entry["piece"])
    return roles


def _cockpit_fields(value, required, optional, context):
    invalid = "cockpit-section-invalid"
    require_cockpit(isinstance(value, dict), context, invalid, "expected an object")
    missing = [key for key in required if key not in value]
    require_cockpit(not missing, context, invalid, f"required fields: {', '.join(missing)}")
    unknown = sorted(set(value) - set(required) - set(optional))
    require_cockpit(not unknown, context, invalid, f"unknown field: {', '.join(unknown)}")


def _cockpit_source(source, context):
    require_cockpit(
        isinstance(source, str) and bool(source),
        context,
        "cockpit-section-invalid",
        "source required",
    )
    require_cockpit(
        Path(source).suffix.lower() in SOURCE_SUFFIXES,
        context,
        "cockpit-source-invalid",
        f"unsupported input {Path(source).suffix}; use .blend, .glb or normalized .json",
    )


def _whole_number(value, low, high, context):
    require_cockpit(
        type(value) is int and low <= value <= high,
        context,
        "cockpit-section-invalid",
        f"expected a whole number {low}–{high}",
    )


def _cockpit_section(project):
    """Validate the optional cockpit section (docs/packs/mech-model-converter.md, Cockpit).

    Nothing here reads a source file: convert() validates the section without converting it.
    """
    invalid, naming, conflict = (
        "cockpit-section-invalid",
        "cockpit-name-invalid",
        "cockpit-role-conflict",
    )
    cockpit = project["cockpit"]
    _cockpit_fields(
        cockpit,
        ["source", "materials", "glass", "base"],
        ["collection", "objects", "cage", "screens", "damage"],
        "cockpit",
    )
    _cockpit_source(cockpit["source"], "cockpit")

    def check(condition, context, message):
        require_cockpit(condition, context, invalid, message)

    _selection(cockpit, cockpit["source"], "cockpit", check)
    _material_map(cockpit["materials"], "cockpit.materials", "cockpit material", 64, check)
    model = project["model"]
    outputs = {}
    for label in cockpit["materials"]:
        output = cockpit_output_name(cockpit, label)
        context = f"cockpit material {label}"
        # A cockpit output name is both a marks material name and a BWTEX1 image name; the
        # image name field holds 31 bytes (prepared_visuals.cpp Reader::name).
        require_cockpit(safe_name(output), context, naming, "output name must be 1–31 safe bytes")
        # The runtime looks a damage texture's name up in every texture library and draws a
        # library picture it finds instead; a model prefix keeps stock art out, and "@" is
        # the library-art syntax reserved for issue 973 (docs/packs/contracts.md, Cockpits).
        require_cockpit(
            output.startswith(f"{model}_") and "@" not in output,
            context,
            naming,
            f"output name {output} must start with {model}_ and contain no @",
        )
        require_cockpit(output not in outputs, context, naming, f"duplicate output name {output}")
        outputs[output] = label

    glass = cockpit["glass"]
    check(
        isinstance(glass, list)
        and 0 < len(glass) <= 64
        and all(isinstance(label, str) for label in glass)
        and len(set(glass)) == len(glass),
        "cockpit.glass",
        "expected 1–64 unique material names",
    )
    screens = cockpit.get("screens", [])
    check(isinstance(screens, list) and len(screens) <= 16, "cockpit.screens", "at most 16")
    for index, screen in enumerate(screens):
        context = f"cockpit.screens[{index}]"
        _cockpit_fields(screen, ["slot", "material"], [], context)
        _whole_number(screen["slot"], 0, 15, f"{context}.slot")
        check(isinstance(screen["material"], str), context, "material name required")
    slots = [screen["slot"] for screen in screens]
    check(len(set(slots)) == len(slots), "cockpit.screens", "each slot at most once")
    damage = cockpit.get("damage", [])
    check(isinstance(damage, list) and len(damage) <= 64, "cockpit.damage", "at most 64")
    for index, entry in enumerate(damage):
        context = f"cockpit.damage[{index}]"
        _cockpit_fields(entry, ["material", "piece"], [], context)
        check(isinstance(entry["material"], str), context, "material name required")
        check(
            entry["piece"] in COCKPIT_PIECES,
            context,
            f"piece must be one of {', '.join(COCKPIT_PIECES)}",
        )
    # One role per source material: the runtime's tie-breaks (screen over glass, the first
    # of two slots) are not something an author should rely on.
    marked = list(glass) + [s["material"] for s in screens] + [d["material"] for d in damage]
    for label in marked:
        context = f"cockpit material {label}"
        require_cockpit(
            label in cockpit["materials"], context, conflict, "not in cockpit.materials"
        )
        require_cockpit(
            marked.count(label) == 1, context, conflict, "marked for more than one role"
        )

    base = cockpit["base"]
    _cockpit_fields(
        base,
        ["mode"],
        ["target_triangles", "source", "collection", "objects", "stock_eye", "scale"],
        "cockpit.base",
    )
    mode = base["mode"]
    check(
        mode in ("generate", "authored", "stock"),
        "cockpit.base",
        "mode must be generate, authored or stock",
    )
    allowed = {
        "generate": {"mode", "target_triangles"},
        "authored": {"mode", "target_triangles", "source", "collection", "objects"},
        "stock": {"mode", "stock_eye", "scale"},
    }[mode]
    extra = sorted(set(base) - allowed)
    check(not extra, "cockpit.base", f"{mode} mode does not take {', '.join(extra)}")
    if "target_triangles" in base:
        _whole_number(base["target_triangles"], 12, 1000, "cockpit.base.target_triangles")
    if mode == "authored":
        source = base.get("source", cockpit["source"])
        _cockpit_source(source, "cockpit.base")
        _selection(base, source, "cockpit.base", check)
        # A base that shares the cockpit's file must select its own meshes, or the whole
        # file (cockpit, and perhaps the exterior LODs) would become the base.
        same_file = os.path.normcase(os.path.normpath(source)) == os.path.normcase(
            os.path.normpath(cockpit["source"])
        )
        check(
            not same_file or "collection" in base or "objects" in base,
            "cockpit.base",
            "an authored base in the cockpit's own source needs collection or objects",
        )
    if mode == "stock":
        check("stock_eye" in base, "cockpit.base", "stock mode requires stock_eye")
        eye = base["stock_eye"]
        check(
            isinstance(eye, list)
            and len(eye) == 3
            and all(type(v) in (int, float) and math.isfinite(v) for v in eye),
            "cockpit.base.stock_eye",
            "expected three finite numbers",
        )
        scale = base.get("scale", 1)
        check(
            type(scale) in (int, float) and math.isfinite(scale) and 0.1 <= scale <= 10,
            "cockpit.base.scale",
            "expected a number 0.1–10",
        )
        check("cage" not in cockpit, "cockpit.cage", "stock mode writes no native base, so no cage")
    else:
        cage = cockpit_cage(project)
        require_cockpit(safe_name(cage), "cockpit.cage", naming, "expected safe name of 1–31 bytes")
        # The converter also names extra 1,023-corner chunks dbase_base001.., g1_base001..
        require_cockpit(
            cage.lower() not in COCKPIT_NODES
            and not cage.lower().startswith(("dbase_base", "g1_base")),
            "cockpit.cage",
            naming,
            f"{cage} is a node name the converter generates",
        )


def _field(value):
    return value.encode("ascii").ljust(32, b"\0")


def _srgb_byte(linear):
    encoded = 12.92 * linear if linear <= 0.0031308 else 1.055 * linear ** (1 / 2.4) - 0.055
    return round(encoded * 255)


def _textures(materials, used, base, glb, budget=None):
    from PIL import Image

    images = []
    budget = budget if budget is not None else Budget()
    payload_size = 16 + MAX_BATCHES * 4
    for label in used:
        assignment = materials[label]
        factor = [1, 1, 1]
        source = None
        if "source_base_color" in assignment:
            require(
                glb is not None,
                label,
                "source_base_color requires a GLB; bake Blender colors to an assigned image",
            )
            source, factor = glb.base_color(label)
        elif "image" in assignment:
            source = base / assignment["image"]
        else:
            factor = assignment["color"]
        if source is None:
            budget.image(1, f"material {label}")
            # glTF factors are linear; explicit project colors are already sRGB.
            colors = [
                _srgb_byte(v) if "source_base_color" in assignment else round(v * 255)
                for v in factor
            ]
            image = Image.new("RGB", (1, 1), tuple(colors))
        else:
            with Image.open(source) as decoded:
                require(
                    0 < decoded.width <= 4096 and 0 < decoded.height <= 4096,
                    f"material {label}",
                    "texture dimensions must be 1–4096",
                )
                budget.image(decoded.width * decoded.height, f"material {label}")
                payload_size += 48 + decoded.width * decoded.height * 2
                require(
                    payload_size <= 512 * 1024 * 1024, label, "prepared texture exceeds 512 MiB"
                )
                rgba = decoded.convert("RGBA")
                require(
                    rgba.getchannel("A").getextrema() == (255, 255),
                    label,
                    "alpha texture unsupported",
                )
                image = rgba.convert("RGB")
        image = image.transpose(Image.Transpose.FLIP_TOP_BOTTOM)
        lookup = None
        if source is not None and factor != [1, 1, 1]:
            # glTF 2 metallic-roughness materials multiply decoded sRGB in
            # linear space. Precompute 256 values per channel, not per pixel.
            decoded = [
                v / 255 / 12.92 if v / 255 <= 0.04045 else ((v / 255 + 0.055) / 1.055) ** 2.4
                for v in range(256)
            ]
            lookup = [[_srgb_byte(value * scale) for value in decoded] for scale in factor]
        pixels = bytearray()
        for red, green, blue in image.get_flattened_data():
            if lookup is not None:
                red, green, blue = [
                    table[channel] for table, channel in zip(lookup, (red, green, blue))
                ]
            pixels.extend(struct.pack("<H", ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)))
        # Match native_assets.material_pixels: little-endian first 8 SHA-256 bytes.
        digest = int.from_bytes(hashlib.sha256(pixels).digest()[:8], "little")
        images.append(
            _field(assignment.get("output_name", label))
            + struct.pack("<IIQ", image.width, image.height, digest)
            + pixels
        )
    return images


def _owner(index, bones):
    label = bones[index]["name"]
    while index >= 0:
        bone = bones[index]
        if bone["control"]:
            return bone["control"]
        index = bone["parent"]
    raise ConversionError(f"bone {label} has no owning control")


def write_textures(materials, used, base, bindings, *, glb=None, budget=None, originals=None):
    """Encode BWTEX1 with explicit batch order, sharing the converter's RGB565 writer.

    Legacy cache tags are opaque. Preserve their entire original image record
    only when name, dimensions and packed pixels are unchanged.
    """
    require(0 < len(bindings) <= 256, "textures", "invalid batch count")
    require(
        all(type(i) is int and 0 <= i < len(used) for i in bindings),
        "textures",
        "invalid material binding",
    )
    images = _textures(materials, used, Path(base), glb, budget)
    if originals is not None:
        require(len(originals) == len(images), "textures", "original material count mismatch")
        for index, (image, original) in enumerate(zip(images, originals)):
            if image[:40] == original[:40] and image[48:] == original[48:]:
                images[index] = original
    return (
        b"BWTEX1\0\0"
        + struct.pack("<II", len(bindings), len(images))
        + struct.pack(f"<{len(bindings)}I", *bindings)
        + b"".join(images)
    )


def _lod(project, lod, scene, base, glb, budget=None):
    context = f"LOD {lod}"
    fields(scene, ["version", "objects"], [], context)
    require(
        type(scene["version"]) is int and scene["version"] == 1,
        context,
        "unsupported intermediate version",
    )
    require(
        isinstance(scene["objects"], list) and scene["objects"], context, "missing LOD geometry"
    )
    budget = budget if budget is not None else Budget()
    # Refuse aggregate normalized input before grouping/packing any corners.
    for obj in scene["objects"]:
        require(
            isinstance(obj, dict) and isinstance(obj.get("vertices"), list),
            context,
            "expected triangle corners",
        )
        budget.corners(len(obj["vertices"]), context, "prepared")
    config, rig = project["lods"][lod], project["rig"]
    bones, references, lookup = _rig(project)
    inverses = [inverse(b["rest"]) for b in bones]
    transform = normalization(project["normalization"])
    determinant = (
        transform[0] * (transform[5] * transform[10] - transform[6] * transform[9])
        - transform[1] * (transform[4] * transform[10] - transform[6] * transform[8])
        + transform[2] * (transform[4] * transform[9] - transform[5] * transform[8])
    )
    grouped = defaultdict(list)
    minimum, maximum = [float("inf")] * 3, [float("-inf")] * 3
    objects, crossings = set(), 0
    for obj in scene["objects"]:
        fields(obj, ["name", "material", "vertices"], [], context)
        label = obj["name"]
        at = f"{context}, object {label}, material {obj['material']}"
        require(label in config["parts"], at, "unmapped part")
        objects.add(label)
        part = config["parts"][label]
        material = obj["material"]
        require(
            material in project["materials"],
            at,
            "unsupported material input; assign baked image or constant color",
        )
        vertices = obj["vertices"]
        require(
            isinstance(vertices, list) and len(vertices) > 0 and len(vertices) % 3 == 0,
            at,
            "expected triangle corners",
        )
        for offset in range(0, len(vertices), 3):
            corners = []
            controls = []
            for corner_index, vertex in enumerate(vertices[offset : offset + 3], offset):
                at = f"{context}, object {label}, material {material}, corner {corner_index}"
                fields(vertex, ["position", "normal", "uv", "weights"], [], at)
                weights = vertex["weights"]
                require(isinstance(weights, list), at, "invalid weights")
                active = []
                for influence in weights:
                    require(
                        isinstance(influence, list)
                        and len(influence) == 2
                        and isinstance(influence[0], str),
                        at,
                        "invalid weight",
                    )
                    weight = number(influence[1], at)
                    require(0 <= weight <= 1, at, "invalid skin weight")
                    if weight > 0:
                        active.append(influence)
                require(
                    len(active) <= 1,
                    at,
                    f"corner {corner_index}: multi-weight skinning unsupported; author rigid parts",
                )
                if active:
                    require(abs(active[0][1] - 1) <= 1e-6, at, "rigid weight must be one")
                if "bone" in part:
                    bound = part["bone"]
                else:
                    require(len(active) == 1, at, f"corner {corner_index}: missing rigid binding")
                    require(active[0][0] in part["groups"], at, f"unmapped group {active[0][0]}")
                    bound = part["groups"][active[0][0]]
                index = lookup[bound]
                world = point(transform, vector(vertex["position"], 3, at))
                for axis in range(3):
                    minimum[axis] = min(minimum[axis], world[axis])
                    maximum[axis] = max(maximum[axis], world[axis])
                local = point(inverses[index], world)
                combined = multiply(inverses[index], transform)
                direction = normal(combined, vector(vertex["normal"], 3, at), at)
                uv = vector(vertex["uv"], 2, at)
                values = local + direction + uv
                require(
                    all(abs(v) <= 3.402823466e38 for v in values),
                    at,
                    "corner exceeds float32 range",
                )
                corners.append((index, struct.pack("<8f", *values)))
                controls.append(_owner(index, bones))
            counts = Counter(controls).most_common()
            if len(counts) > 1:
                crossings += 1
                require(
                    project.get("triangle_owner", "strict") == "majority"
                    and counts[0][1] > counts[1][1],
                    at,
                    f"triangle {offset // 3}: ambiguous part ownership",
                )
            control = counts[0][0]
            require(control in part["visibility"], at, f"unmapped visibility for {control}")
            visibility = part["visibility"][control]
            if determinant < 0:
                corners[1], corners[2] = corners[2], corners[1]
            # A uniform triangle needs only one donor transform. Keep exact bone
            # identity (not just its native owner) so articulated child parts
            # retain their motion. Only genuine cross-bone seams need the CPU
            # deformation stream; marking every batch mixed disables GPU geometry.
            triangle_bone = corners[0][0]
            if any(index != triangle_bone for index, _ in corners):
                triangle_bone = 0xFFFFFFFF
            grouped[control, visibility, material, triangle_bone].extend(corners)
            require(
                sum((len(v) + MAX_CORNERS - 1) // MAX_CORNERS for v in grouped.values())
                <= MAX_BATCHES,
                at,
                "batch limit exceeded",
            )
    require(
        "objects" not in config or objects == set(config["objects"]),
        context,
        "object selection differs from normalized intermediate",
    )
    require(
        objects == set(config["parts"]),
        context,
        f"mapped parts missing from LOD: {sorted(set(config['parts']) - objects)}",
    )
    height = maximum[2] - minimum[2]
    tolerance = config.get("height_tolerance", 0.02)
    require(
        abs(height / project["target_height"] - 1) <= tolerance,
        context,
        f"wrong scale/axes: height {height:.9g}, target {project['target_height']:.9g} ({tolerance:.0%} tolerance)",
    )
    batches = []
    for key, corners in sorted(grouped.items()):
        for offset in range(0, len(corners), MAX_CORNERS):
            batches.append((key, corners[offset : offset + MAX_CORNERS]))
    require(0 < len(batches) <= MAX_BATCHES, context, f"batch limit exceeded: {len(batches)} > 256")
    mesh = bytearray(b"BWMESH4\0")
    mesh.extend(
        struct.pack(
            "<IIII5d",
            len(batches),
            len(bones),
            len(references),
            int(rig["ground_reference"]),
            rig["hip_drop"],
            *rig["walk_x"],
            *rig["walk_z"],
        )
    )
    for bone in bones:
        mesh.extend(
            _field(bone["name"])
            + _field(bone["control"])
            + struct.pack("<i16d", bone["parent"], *bone["rest"])
        )
    for reference in references:
        mesh.extend(_field(reference["name"]) + struct.pack("<16d", *reference["rest"]))
    for (owner, visibility, material, donor_bone), corners in batches:
        mesh.extend(
            _field(owner)
            + _field(visibility)
            + struct.pack("<III", donor_bone, len(corners), 0xFFFFFFFF)
        )
        mesh.extend(b"".join(packed for _, packed in corners))
        if donor_bone == 0xFFFFFFFF:
            mesh.extend(struct.pack(f"<{len(corners)}I", *(index for index, _ in corners)))
    used = sorted({key[2] for key, _ in batches})
    textures = write_textures(
        project["materials"],
        used,
        base,
        [used.index(key[2]) for key, _ in batches],
        glb=glb,
        budget=budget,
    )
    require(
        len(mesh) <= 512 * 1024 * 1024 and len(textures) <= 512 * 1024 * 1024,
        context,
        "prepared payload exceeds 512 MiB",
    )
    report = {
        "lod": lod,
        "triangles": sum(len(v) for _, v in batches) // 3,
        "bones": len(bones),
        "references": len(references),
        "bounds": {"min": minimum, "max": maximum},
        "bindings": [
            {"owner": key[0], "visibility": key[1], "material": key[2], "corners": len(v)}
            for key, v in batches
        ],
        "warnings": (
            [f"{crossings} seam triangles use explicit majority ownership"] if crossings else []
        ),
    }
    return bytes(mesh), bytes(textures), report


def _check_blender(blender, context):
    require(
        blender is not None and Path(blender).is_file(),
        context,
        ".blend requires --blender PATH",
    )
    version = subprocess.run(
        [str(Path(blender).resolve()), "--version"],
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    match = re.search(r"^Blender (\d+)\.(\d+)\.\d+\b", version.stdout, re.MULTILINE)
    require(
        version.returncode == 0
        and match is not None
        and (4, 2) <= tuple(map(int, match.groups())) < (6, 0),
        f"{context} Blender",
        "supported Blender versions are 4.2–5.x",
    )


def blender_scene(blender, source, project_path, selector, temporary, context):
    """Extract one scene selection with the modder's Blender into the normalized form.

    `selector` is a LOD index, "cockpit" or "cockpit-base" (blender_export.py). Blender runs
    in background with auto-execution disabled and offline mode before the scene argument.
    Its version is checked once per output directory.
    """
    temporary = Path(temporary)
    checked = temporary / "blender-version-checked"
    if not checked.exists():
        _check_blender(blender, context)
        checked.touch()
    intermediate = temporary / f"{selector}.json"
    log = temporary / f"blender-{selector}.log"
    command = [
        str(Path(blender).resolve()),
        "--background",
        "--factory-startup",
        "--disable-autoexec",
        "--offline-mode",
        str(source.resolve()),
        "--python-exit-code",
        "1",
        "--python",
        str(Path(__file__).with_name("blender_export.py")),
        "--",
        str(project_path),
        selector,
        str(intermediate),
    ]
    with log.open("w", encoding="utf-8") as stream:
        result = subprocess.run(
            command,
            stdout=stream,
            stderr=subprocess.STDOUT,
            timeout=300,
            check=False,
        )
    require(result.returncode == 0, f"{context} Blender", log.read_text(encoding="utf-8")[-6000:])
    return read_json(intermediate, 512 * 1024 * 1024)


def convert(project_path, output, *, blender=None):
    """Validate both LODs before publishing a fresh output directory.

    Relative input paths resolve against the project, never a game/profile root.
    Failure removes the private staging directory and leaves no partial export.
    """
    project_path, output = Path(project_path).resolve(), Path(output).resolve()
    try:
        project = read_json(project_path)
        _project(project)
    except (
        ValueError,
        KeyError,
        IndexError,
        TypeError,
        AttributeError,
        OverflowError,
        RecursionError,
    ) as error:
        raise ConversionError(f"project {project_path.name}: {error}") from error
    require(not output.exists(), output, "output already exists; choose a fresh directory")
    # Prevent replacing/obscuring an input tree, including a Blender image folder.
    inputs = [project_path] + [project_path.parent / lod["source"] for lod in project["lods"]]
    inputs += [
        project_path.parent / material["image"]
        for material in project["materials"].values()
        if "image" in material
    ]
    require(
        all(output != path.resolve() and output not in path.resolve().parents for path in inputs),
        output,
        "output contains an input",
    )
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mech-convert-", dir=output.parent) as temporary:
        temporary = Path(temporary)
        payload = temporary / "payload"
        payload.mkdir()
        reports = []
        for lod, config in enumerate(project["lods"]):
            source = project_path.parent / config["source"]
            suffix = source.suffix.lower()
            try:
                budget = Budget()
                glb = None
                if suffix == ".blend":
                    scene = blender_scene(
                        blender, source, project_path, str(lod), temporary, f"LOD {lod}"
                    )
                elif suffix == ".glb":
                    glb = Glb(source, budget)
                    scene = glb.scene(config.get("objects"))
                elif suffix == ".json":
                    scene = read_json(source, 512 * 1024 * 1024)
                else:
                    require(
                        False,
                        source.name,
                        f"unsupported input {suffix}; use .blend, .glb or normalized .json",
                    )
                mesh, textures, report = _lod(project, lod, scene, project_path.parent, glb, budget)
            except (
                OSError,
                ValueError,
                KeyError,
                IndexError,
                TypeError,
                AttributeError,
                OverflowError,
                struct.error,
                subprocess.TimeoutExpired,
            ) as error:
                raise ConversionError(f"LOD {lod} ({source.name}): {error}") from error
            for extension, data in (("bwmesh", mesh), ("bwtex", textures)):
                filename = f"{project['model']}-lod{lod}.{extension}"
                (payload / filename).write_bytes(data)
                report[extension] = {
                    "path": filename,
                    "sha256": hashlib.sha256(data).hexdigest(),
                    "bytes": len(data),
                }
            reports.append(report)
        report = {
            "version": 1,
            "model": project["model"],
            "motion_donor": project["motion_donor"],
            "target_height": project["target_height"],
            "lods": reports,
            "warnings": [
                "Color only: explicit image/color assignments replace source shaders; no PBR, emission or normals exported.",
                "Declared donor controls/references require native --check-mech-source against the actual controller.",
            ],
        }
        (payload / "report.json").write_text(
            json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8"
        )
        require(not output.exists(), output, "output appeared during conversion")
        payload.rename(output)
    return report
