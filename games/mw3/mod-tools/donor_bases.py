"""Rebuild both native bases (close and distance) from an accepted donor fit run.

P11 of the donor-import plan: the accepted fit run (controller-0.json,
controller-1.json, project.candidate.json, fit-report.json) plus the newest verified
HD conversion pair (<model>-lod{0,1}.bwmesh/.bwtex and report.json) go in; the two
native bases mech_<model>.flt.json and mech_<model>_1.flt.json, their shared
materials.json and a build-only bases-report.json come out. The close LOD is built
first and the distance build appends to its material table, so existing material
indices are preserved.

This module never fits, stretches or otherwise edits geometry: it feeds the fitted
controllers and the converted meshes to build_mech_base unchanged, and refuses when
the two LOD controllers disagree on the standing landmarks and rest rotations the
later common gait frame needs. All outputs are build-only artifacts for P14; nothing
under the project's authored source/ is read for writing or written at all.

Every path is explicit and resolved from this file's fixed shipped layout, so the whole
chain imports and runs under `python -I -B` from the installed bundle without the
checkout, PYTHONPATH or the current directory.
"""

from __future__ import annotations

import copy
import hashlib
import json
import math
import re
import shutil
import sys
import tempfile
from pathlib import Path

import numpy as np

MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2] if len(MOD_TOOLS_DIR.parents) > 2 else MOD_TOOLS_DIR
for _path in (MOD_TOOLS_DIR, REPO_ROOT / "tools" / "packs"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

from build_mech_base import (  # noqa: E402
    LOD_TRIANGLES,
    build_base,
    palette_materials,
)
from mech_controller_io import normalize_node_name, reference_frames  # noqa: E402
from mw3_donor import MAX_JSON, _schema, decode, local_path  # noqa: E402

# mech-model-project-v1 limits the model name; mech_source.cpp additionally reserves
# these two names, which the regex alone would allow.
MODEL_PATTERN = re.compile(r"[a-z][a-z0-9_]{0,14}")
RESERVED_MODELS = {"soil", "icon"}
# gmod_draw.h kModelVerts: one native model must stay under 1024 vertices/normals.
# build_mech_base chunks drawables at NATIVE_CHUNK_CORNERS; this is the hard limit
# the builder's splitting has to respect, verified here on the finished bases.
WORKSPACE_LIMIT = 1024
# The gait frame (P12) needs the fitted standing hip at zero fore/aft translation
# and both LODs to agree on landmarks/rests; see the spec's build-time gait section.
STANDING_TRANSLATION_TOLERANCE = 1e-5
STANDING_ROTATION_TOLERANCE = 1e-4
# Some small parts can't be reduced to their share without tearing, so a base model may end
# up above the usual 600 and 300 triangles, which match MW3's own mechs. This limit is our
# own, not the game's: it stops a model whose many loose pieces hardly got simpler.
BASE_OVERRUN = 1.5
MAX_BASE_JSON_BYTES = 16 * 1024 * 1024
MAX_INPUT_BYTES = 512 * 1024 * 1024
FIREPOINT_NAME = re.compile(r"firepoint(?:0[1-9]|[1-9][0-9])")


class BasesError(ValueError):
    """A refusal with the input field or file that caused it in the message."""


def _check(condition, context, message):
    if not condition:
        raise BasesError(f"{context}: {message}")


def _hash(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def _record(path):
    path = Path(path)
    return {"sha256": _hash(path), "bytes": path.stat().st_size}


def _verified_file(root, relative, label):
    """A run/conversion-relative input that must exist and match an expected digest."""
    _check(
        isinstance(relative, str)
        and not Path(relative).is_absolute()
        and "\\" not in relative
        and ":" not in relative
        and all(part not in ("", ".", "..") for part in relative.split("/")),
        label,
        "Unsafe relative input path.",
    )
    path = local_path(Path(root) / relative)
    _check(path.is_file(), label, f"Missing input file {relative}.")
    return path


class InputSnapshot:
    """Keep validation, consumers and provenance bound to one bounded file read.

    read() keeps the bytes for consumers that parse them. stream() and copy() check
    a bounded file by streaming, so huge scene files are never held in memory.
    """

    def __init__(self):
        self.files = {}
        self.records = {}

    def read(self, path, label, limit=MAX_INPUT_BYTES):
        path = local_path(Path(path))
        if path not in self.files:
            _check(path.is_file(), label, "Missing input file.")
            size = path.stat().st_size
            _check(size <= limit, label,
                   f"Missing input or file exceeds {limit} bytes.")
            with path.open("rb") as stream:
                data = stream.read(size + 1)
            _check(len(data) == size, label, "Input size changed while reading; regenerate.")
            self.files[path] = data
        data = self.files[path]
        _check(len(data) <= limit, label, f"Input exceeds {limit} bytes.")
        return data

    def _stream_record(self, path, label, limit):
        """Size and digest of one bounded file, read in blocks; bytes are not kept."""
        _check(path.is_file(), label, "Missing input file.")
        size = path.stat().st_size
        _check(size <= limit, label,
               f"Input {path.name} exceeds the {limit}-byte limit.")
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
        _check(path.stat().st_size == size, label,
               "Input size changed while reading; regenerate.")
        return {"sha256": digest.hexdigest(), "bytes": size}

    def stream(self, path, label, limit=MAX_INPUT_BYTES):
        """Check a bounded file's size and digest without keeping its bytes."""
        path = local_path(Path(path))
        if path not in self.records:
            self.records[path] = self._stream_record(path, label, limit)
        record = self.records[path]
        _check(record["bytes"] <= limit, label,
               f"Input {path.name} exceeds the {limit}-byte limit.")
        return record

    def copy(self, path, label, destination, limit=MAX_INPUT_BYTES):
        """Stream a bounded file to destination in one pass, digesting it on the way."""
        path = local_path(Path(path))
        _check(path.is_file(), label, "Missing input file.")
        size = path.stat().st_size
        _check(size <= limit, label,
               f"Input {path.name} exceeds the {limit}-byte limit.")
        digest = hashlib.sha256()
        destination = Path(destination)
        destination.parent.mkdir(parents=True, exist_ok=True)
        with path.open("rb") as stream, destination.open("wb") as output:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
                output.write(block)
        _check(path.stat().st_size == size, label,
               "Input size changed while reading; regenerate.")
        record = {"sha256": digest.hexdigest(), "bytes": size}
        self.records[path] = record
        return record

    def record(self, path):
        path = Path(path)
        if path in self.records:
            return dict(self.records[path])
        return _record_bytes(self.files[path])


def _verified_record(root, record, label, *, inputs=None, limit=MAX_INPUT_BYTES, stream=False):
    """A {path, sha256, bytes} record from a fit/conversion report, checked on disk.

    stream=True verifies the digest by streaming, for files whose bytes are never
    consumed. A file over the limit gets its own message, not "malformed"."""
    _check(isinstance(record, dict) and set(record) == {"path", "sha256", "bytes"}, label,
           "Malformed input record.")
    _check(type(record["bytes"]) is int and 0 <= record["bytes"], label,
           "Malformed input record size.")
    _check(record["bytes"] <= limit, label,
           f"Input {record['path']} is {record['bytes']} bytes, over the {limit}-byte limit.")
    _check(isinstance(record["sha256"], str) and re.fullmatch(r"[0-9a-f]{64}", record["sha256"]),
           label, "Malformed input record sha256.")
    path = _verified_file(root, record["path"], label)
    _check(path.stat().st_size == record["bytes"], label,
           f"Input {record['path']} changed; regenerate (stale digest or size).")
    inputs = inputs if inputs is not None else InputSnapshot()
    if stream:
        actual = inputs.stream(path, label, limit)
    else:
        actual = _record_bytes(inputs.read(path, label, limit))
    _check(actual["sha256"] == record["sha256"], label,
           f"Input {record['path']} changed; regenerate (stale digest).")
    return path


def check_mesh_references(mesh, controller, lod, height):
    references = {normalize_node_name(name): _matrix16(values)
                  for name, values in controller["references"].items()}
    tolerance = STANDING_TRANSLATION_TOLERANCE * max(1.0, height)
    for name, frame in reference_frames(mesh).items():
        _check(name in references, name,
               f"LOD {lod}: converted reference is missing in controller.")
        expected = references[name]
        _check(np.allclose(frame[:3, :3], expected[:3, :3], rtol=0,
                           atol=STANDING_ROTATION_TOLERANCE)
               and np.allclose(frame[:3, 3], expected[:3, 3], rtol=0, atol=tolerance),
               name, f"LOD {lod}: converted reference differs from the fitted controller; "
               "regenerate the conversion from this fit.")


def constructor_subtree(nodes, lod, label):
    """The surviving constructor subtree rig() checks: root->children[0] for the close
    LOD, root->children[0]->children[0] for the distant one."""
    names = [normalize_node_name(node["name"]) for node in nodes]
    _check(len(set(names)) == len(names), label, "Controller node names must be unique.")
    roots = [index for index, node in enumerate(nodes) if not node["parent_indices"]]
    _check(len(roots) == 1, label, "Controller must have exactly one root.")
    start = roots[0]
    for _ in range(lod + 1):
        children = nodes[start]["child_indices"] or []
        _check(bool(children), label, "Missing surviving constructor subtree.")
        _check(type(children[0]) is int and 0 <= children[0] < len(nodes), label,
               "Invalid controller child.")
        start = children[0]
    # Iterative traversal: a schema-valid 4096-node chain must not hit the recursion
    # limit, and a missing child list (null) simply means no children.
    surviving = set()
    stack = [start]
    while stack:
        index = stack.pop()
        _check(index not in surviving, label, "Duplicate or cyclic controller child.")
        surviving.add(index)
        for child in nodes[index]["child_indices"] or []:
            _check(type(child) is int and 0 <= child < len(nodes), label,
                   "Invalid controller child.")
            stack.append(child)
    return names, names[start], surviving


def check_controller(controller, lod):
    """Schema plus the per-LOD control/reference/emitter invariants the builder relies on."""
    _schema(controller, "mw3-controller")
    _check(controller["lod"] == lod, "controller", f"Controller LOD identity must be {lod}.")
    nodes = controller["nodes"]
    names, root_name, surviving = constructor_subtree(nodes, lod, f"LOD {lod}")
    references = controller["references"]
    controls = controller["controls"]
    emitters = controller["emitters"]
    _check(isinstance(controls, list) and len(set(controls)) == len(controls), "controls",
           f"LOD {lod}: controls must be unique names.")
    # Native names compare case-insensitively (normalize_node_name); a control named
    # "HIP" still carries the "hip" reference.
    lowered_controls = [name.lower() for name in controls]
    _check(set(name.lower() for name in references) <= set(lowered_controls), "controls",
           f"LOD {lod}: every reference name must be a control.")
    _check(set(name.lower() for name in emitters) <= set(lowered_controls), "emitters",
           f"LOD {lod}: emitters must be a subset of controls.")
    for name in list(references) + controls + emitters:
        _check(name.lower() in names and names.index(name.lower()) in surviving,
               name, f"LOD {lod}: {name} is outside the surviving constructor subtree.")
    return {
        "lod": lod,
        "root": root_name,
        "controls": sorted(controls),
        "emitters": sorted(emitters),
        "firepoints": sorted(name for name in emitters if FIREPOINT_NAME.fullmatch(name)),
        "references": sorted(references),
        "nodes": len(nodes),
    }


def _matrix16(values):
    return np.asarray(values, dtype=float).reshape(4, 4)


def _rotation_delta(first, second):
    """Angle of first^-1 * second, for two proper 3x3 rotations.

    MW3 stores 32-bit matrices. For tiny angles an arccosine would turn their rounding
    into about 3e-4 rad, so the sine comes from the antisymmetric part instead.
    """
    turn = first.T @ second
    twice_sine = np.linalg.norm(
        [turn[2, 1] - turn[1, 2], turn[0, 2] - turn[2, 0], turn[1, 0] - turn[0, 1]]
    )
    return math.atan2(float(twice_sine), float(np.trace(turn)) - 1.0)


def _normalized_references(controller, lod):
    """Reference name -> matrix, keyed by normalize_node_name, with each matrix checked
    against MW3's float32 contract: an affine bottom row and a proper rotation. The
    refusal names the reference (and LOD) that is wrong."""
    references = {}
    for name, values in controller["references"].items():
        key = normalize_node_name(name)
        _check(key not in references, f"LOD {lod} references",
               f"Reference names collide once normalized: {key}.")
        matrix = _matrix16(values)
        _check(np.isfinite(matrix).all(), name,
               f"LOD {lod}: reference {name} has a nonfinite matrix.")
        _check(np.allclose(matrix[3], [0.0, 0.0, 0.0, 1.0], rtol=0, atol=1e-4), name,
               f"LOD {lod}: reference {name} has a non-affine bottom row.")
        rotation = matrix[:3, :3]
        _check(np.allclose(rotation.T @ rotation, np.eye(3), rtol=0, atol=1e-4)
               and abs(float(np.linalg.det(rotation)) - 1.0) <= 1e-4, name,
               f"LOD {lod}: reference {name} is not a proper rotation "
               "(MW3 stores float32 matrices; tolerance 1e-4).")
        references[key] = matrix
    return references


def check_standing_agreement(controllers, height):
    """Both LODs must agree on the standing landmarks and rest rotations the common
    gait frame is derived from, and the standing hip must sit at zero fore/aft
    translation. A disagreement is a corrected-fit request, never a builder patch."""
    epsilon_t = STANDING_TRANSLATION_TOLERANCE * max(1.0, height)
    first = _normalized_references(controllers[0], 0)
    second = _normalized_references(controllers[1], 1)
    _check("hip" in first and "hip" in second, "references",
           "Both controllers must carry the hip reference for the gait frame.")
    shared = sorted(set(first) & set(second))
    _check(bool(shared), "references", "The two controllers share no references to compare.")
    max_translation = 0.0
    max_rotation = 0.0
    for name in shared:
        a, b = first[name], second[name]
        translation = float(np.linalg.norm(a[:3, 3] - b[:3, 3]))
        rotation = _rotation_delta(a[:3, :3], b[:3, :3])
        max_translation = max(max_translation, translation)
        max_rotation = max(max_rotation, rotation)
        _check(translation <= epsilon_t, name,
               f"LOD 0 and LOD 1 disagree on the standing landmark {name} by {translation:g} "
               f"(allowed {epsilon_t:g}). Correct the fit and regenerate both LODs; the "
               "bases are not patched here.")
        _check(rotation <= STANDING_ROTATION_TOLERANCE, name,
               f"LOD 0 and LOD 1 disagree on the rest rotation of {name} by {rotation:g} rad "
               f"(allowed {STANDING_ROTATION_TOLERANCE}). Correct the fit and regenerate "
               "both LODs.")
    # References use the fitted model's axes: X is forward and Z is up.
    hip_forward = float(first["hip"][0, 3])
    _check(abs(hip_forward) <= epsilon_t, "hip",
           f"The hip stands {hip_forward:g} units away from the origin, forward or back. "
           "MW3 needs it over the origin. Fit the mech again.")
    return {
        "epsilon_translation": epsilon_t,
        "rotation_tolerance": STANDING_ROTATION_TOLERANCE,
        "compared_references": shared,
        "max_translation_delta": max_translation,
        "max_rotation_delta_rad": max_rotation,
        "hip_forward": hip_forward,
    }


def _check_workspace(base, label):
    """Every native model must respect the 1024 vertex/normal workspace the builder
    splits drawables for; record the worst case in the report."""
    worst = 0
    for index, model in enumerate(base["models"]):
        vertices = model["vertices"] or []
        normals = model["normals"] or []
        worst = max(worst, len(vertices), len(normals))
        _check(len(vertices) <= WORKSPACE_LIMIT and len(normals) <= WORKSPACE_LIMIT,
               f"{label} model {index}",
               f"Native model holds {max(len(vertices), len(normals))} vertices/normals, "
               f"over the {WORKSPACE_LIMIT} workspace limit; the builder must split drawables.")
    for node in base["nodes"]:
        model_index = node["model_index"]
        # -1 marks a node without its own model; anything else must reference one.
        if model_index is not None and model_index != -1:
            _check(type(model_index) is int and 0 <= model_index < len(base["models"]),
                   node["name"], "Node references a missing native model.")
    return worst


def _dump_json(document):
    return json.dumps(document, allow_nan=False, separators=(",", ":")).encode("utf-8") + b"\n"


def build_native_bases(request):
    """Build both native bases into a fresh output directory; all files or none.

    request: {version, run, conversion, output, expect?}. `run` is the accepted fit
    run directory (controller-0.json, controller-1.json, project.candidate.json,
    fit-report.json); `conversion` is the verified HD conversion directory
    (report.json plus the per-LOD .bwmesh/.bwtex it records); `expect` optionally maps
    run-relative file names to the accepted SHA-256 digests, so a regenerated run is
    refused as stale. Returns the report dictionary.
    """
    _check(isinstance(request, dict), "request", "Expected a request object.")
    _check(request.get("version") == 1, "request.version", "Unsupported request version.")
    for key in ("run", "conversion", "output"):
        _check(isinstance(request.get(key), str), key, f"Request needs an absolute {key} path.")
    run = local_path(Path(request["run"]))
    conversion = local_path(Path(request["conversion"]))
    raw_output = local_path(Path(request["output"]))
    _check(run.is_dir() and conversion.is_dir(), "request",
           "The fit run and the HD conversion must be existing directories.")
    _check(not raw_output.exists() and not raw_output.is_symlink(), "output",
           "Output already exists; choose a fresh build directory.")
    expect = request.get("expect", {})
    inputs = InputSnapshot()
    _check(isinstance(expect, dict), "expect", "expect must map run-relative names to sha256.")
    for name, digest in expect.items():
        path = _verified_file(run, name, "expect")
        # The digest shape is checked before the file is read.
        _check(isinstance(digest, str) and re.fullmatch(r"[0-9a-f]{64}", digest) is not None,
               name, "Accepted digests must be 64 lowercase hex characters.")
        _check(hashlib.sha256(inputs.read(path, name)).hexdigest() == digest, name,
               "Accepted digest mismatch; the fit run is stale, reconfirm the fit.")

    candidate_path = _verified_file(run, "project.candidate.json", "run")
    candidate = decode(inputs.read(candidate_path, "candidate", MAX_JSON))
    _check(isinstance(candidate, dict) and candidate.get("version") == 1, "candidate",
           "The accepted candidate must be converter project v1.")
    model = candidate.get("model")
    _check(isinstance(model, str) and MODEL_PATTERN.fullmatch(model), "model",
           "Model must match ^[a-z][a-z0-9_]{0,14}$.")
    _check(model not in RESERVED_MODELS, "model", f"{model} is a reserved model name.")
    lods = candidate.get("lods")
    _check(isinstance(lods, list) and len(lods) == 2
           and all(isinstance(lod, dict) for lod in lods), "candidate.lods",
           "Exactly two LOD objects required.")
    height = candidate.get("target_height")
    _check(type(height) in (int, float) and math.isfinite(height) and height > 0,
           "candidate.target_height", "Expected a positive finite target height.")

    # The run's own report binds the candidate and LOD scenes; a regenerated or edited
    # run is refused here before any geometry is read.
    report_path = _verified_file(run, "fit-report.json", "run")
    fit_report = decode(inputs.read(report_path, "fit-report", MAX_JSON))
    _schema(fit_report, "donor-fit-report")
    _check(fit_report.get("run") == run.name, "fit-report.run",
           "The fit report belongs to a different run directory.")
    candidate_record = fit_report["candidate"]
    _check(candidate_record.get("path") == "project.candidate.json", "fit-report.candidate",
           "The fit report must record the accepted project.candidate.json.")
    _verified_record(run, candidate_record, "candidate", inputs=inputs, limit=MAX_JSON)
    _check(len(fit_report["lods"]) == 2, "fit-report.lods", "The fit report must record both LODs.")
    for lod, record in enumerate(fit_report["lods"]):
        source = candidate["lods"][lod].get("source")
        _check(isinstance(record, dict) and isinstance(record.get("path"), str)
               and record["path"] in (source, f"lod{lod}.json"),
               "fit-report.lods", f"LOD {lod}'s record must point at its accepted source scene.")
        # The LOD scenes are verified but never parsed: check them by streaming with
        # the converter's own 512 MiB scene limit, without keeping their bytes.
        _verified_record(run, record, "fit-report.lods", inputs=inputs,
                         limit=MAX_INPUT_BYTES, stream=True)

    controller_records = fit_report.get("controllers")
    if controller_records is None:
        _check(all(f"controller-{lod}.json" in expect for lod in (0, 1)), "controllers",
               "This fit has no controller records; fit this mech again, or supply both "
               "accepted controller hashes in expect.")
    else:
        _check(isinstance(controller_records, list) and len(controller_records) == 2,
               "fit-report.controllers", "The fit must record both controllers.")
        for lod, record in enumerate(controller_records):
            _check(isinstance(record, dict) and record.get("path") == f"controller-{lod}.json",
                   "fit-report.controllers", f"Expected controller-{lod}.json.")
            _verified_record(run, record, f"controller-{lod}.json", inputs=inputs, limit=MAX_JSON)

    controllers = []
    for lod in (0, 1):
        controller_path = _verified_file(run, f"controller-{lod}.json", "run")
        controllers.append(decode(inputs.read(controller_path, "controller", MAX_JSON)))
    controller_info = [
        check_controller(controller, lod) for lod, controller in enumerate(controllers)
    ]
    standing = check_standing_agreement(controllers, float(height))

    # The newest verified HD conversion: its report names the exact mesh/texture
    # bytes, and every record is re-hashed on disk so an edited or swapped file is
    # refused as stale.
    conversion_report_path = _verified_file(conversion, "report.json", "conversion")
    conversion_report = decode(inputs.read(conversion_report_path, "conversion report", MAX_JSON))
    _check(isinstance(conversion_report, dict) and conversion_report.get("version") == 1,
           "conversion report", "Expected conversion report v1.")
    _check(conversion_report.get("model") == model, "conversion report",
           "The HD conversion was made for a different model.")
    converted_height = conversion_report.get("target_height")
    _check(type(converted_height) in (int, float) and math.isfinite(converted_height)
           and abs(converted_height - height) <= 1e-6 * max(1.0, height), "conversion report",
           "The HD conversion's target height differs from the accepted candidate.")
    _check(isinstance(conversion_report.get("lods"), list) and len(conversion_report["lods"]) == 2,
           "conversion report", "The conversion report must record both LODs.")
    pairs = []
    for lod, lod_report in enumerate(conversion_report["lods"]):
        _check(isinstance(lod_report, dict) and lod_report.get("lod") == lod,
               "conversion report", "Expected an object with matching LOD identity.")
        pair = {}
        for kind, extension in (("mesh", "bwmesh"), ("textures", "bwtex")):
            record = lod_report.get(extension)
            path = _verified_record(conversion, record, f"conversion LOD {lod} {extension}",
                                    inputs=inputs)
            pair[kind] = inputs.files[path]
        check_mesh_references(pair["mesh"], controllers[lod], lod, float(height))
        pairs.append(pair)
    conversion_inputs = {}
    for lod_report in conversion_report["lods"]:
        for record in (lod_report["bwmesh"], lod_report["bwtex"]):
            path = _verified_file(conversion, record["path"], "conversion")
            conversion_inputs[record["path"]] = {**inputs.record(path), "path": record["path"]}

    # Build close first, then distance appending to the same material table, so the
    # distance base preserves every close material index.
    materials = palette_materials()
    close_warnings = []
    close = build_base(
        controllers[0], pairs[0]["mesh"], pairs[0]["textures"],
        target_triangles=LOD_TRIANGLES[0], materials=materials, accept_closest=True,
        warnings=close_warnings,
    )
    close_materials = copy.deepcopy(materials)
    distance_warnings = []
    distance = build_base(
        controllers[1], pairs[1]["mesh"], pairs[1]["textures"],
        target_triangles=LOD_TRIANGLES[1], materials=materials, accept_closest=True,
        warnings=distance_warnings,
    )
    warnings = ([f"LOD 0: {warning}" for warning in close_warnings]
                + [f"LOD 1: {warning}" for warning in distance_warnings])
    _check(materials[: len(close_materials)] == close_materials, "materials",
           "The distance build must append after the close materials, preserving their indices.")

    worst_workspace = max(
        _check_workspace(close, "close"), _check_workspace(distance, "distance")
    )
    close_triangles = sum(len(m["polygons"]) for m in close["models"])
    distance_triangles = sum(len(m["polygons"]) for m in distance["models"])
    for label, triangles, target in zip(
        ("close", "distance"), (close_triangles, distance_triangles), LOD_TRIANGLES
    ):
        _check(triangles <= target * BASE_OVERRUN, label,
               f"The base model needs {triangles} triangles, far above the usual {target}. "
               "Merge small loose pieces in the model, or make a base model by hand.")

    close_bytes = _dump_json(close)
    distance_bytes = _dump_json(distance)
    materials_bytes = _dump_json(materials)
    for name, encoded in (("close", close_bytes), ("distance", distance_bytes)):
        _check(len(encoded) <= MAX_BASE_JSON_BYTES, name,
               "Base JSON exceeds the native 16 MiB text limit.")

    report = {
        "version": 1,
        "model": model,
        "run": run.name,
        "conversion": conversion.name,
        "target_height": height,
        "roles": {
            "close": {"path": f"mech_{model}.flt.json", **_record_bytes(close_bytes)},
            "distance": {"path": f"mech_{model}_1.flt.json", **_record_bytes(distance_bytes)},
            "materials": {"path": "materials.json", **_record_bytes(materials_bytes)},
        },
        "inputs": {
            f"run/{relative}": {**inputs.record(path), "path": relative}
            for relative, path in (
                ("project.candidate.json", candidate_path),
                ("fit-report.json", report_path),
                ("controller-0.json", _verified_file(run, "controller-0.json", "run")),
                ("controller-1.json", _verified_file(run, "controller-1.json", "run")),
            )
        },
        "conversion_inputs": {
            "conversion/report.json": {
                "path": "report.json", **inputs.record(conversion_report_path),
            },
            **{
                f"conversion/{record['path']}": conversion_inputs[record["path"]]
                for lod_report in conversion_report["lods"]
                for record in (lod_report["bwmesh"], lod_report["bwtex"])
            },
        },
        "controllers": controller_info,
        "standing": standing,
        "warnings": warnings,
        "counts": {
            "close_triangles": close_triangles,
            "distance_triangles": distance_triangles,
            "close_models": len(close["models"]),
            "distance_models": len(distance["models"]),
            "materials": len(materials),
            "materials_appended_by_distance": len(materials) - len(close_materials),
        },
        "workspace": {
            "limit": WORKSPACE_LIMIT,
            "max_vertices_or_normals_per_model": worst_workspace,
        },
        "tools": [
            {"name": path.name, "sha256": _hash(path)}
            for path in (
                Path(__file__).resolve(),
                MOD_TOOLS_DIR / "build_mech_base.py",
                MOD_TOOLS_DIR / "mech_base_simplify.py",
                MOD_TOOLS_DIR / "mech_controller_io.py",
            )
        ],
    }
    report_bytes = _dump_json(report)

    # Publish atomically: stage beside the output, re-check freshness, then rename.
    # A failure leaves no partial build and never touches the inputs.
    raw_output.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix=".donor-bases-", dir=raw_output.parent))
    try:
        outputs = {
            f"mech_{model}.flt.json": close_bytes,
            f"mech_{model}_1.flt.json": distance_bytes,
            "materials.json": materials_bytes,
            "bases-report.json": report_bytes,
        }
        for name, data in outputs.items():
            (stage / name).write_bytes(data)
        local_path(raw_output)
        _check(not raw_output.exists() and not raw_output.is_symlink(), "output",
               "Output appeared during the base build.")
        stage.rename(raw_output)
    finally:
        if stage.exists():
            shutil.rmtree(stage, ignore_errors=True)
    return {
        "ok": True,
        "output": str(raw_output),
        "report": str(raw_output / "bases-report.json"),
        "bases": [str(raw_output / f"mech_{model}.flt.json"),
                  str(raw_output / f"mech_{model}_1.flt.json")],
        "materials": str(raw_output / "materials.json"),
    }


def _record_bytes(data):
    return {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}


def main(argv=None):
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--request", required=True, type=Path,
                        help="absolute path to a JSON build request")
    args = parser.parse_args(argv)
    try:
        request_path = local_path(args.request)
        _check(request_path.is_file() and request_path.stat().st_size <= 128 * 1024,
               "request", "Request is missing or exceeds 128 KiB.")
        result = build_native_bases(decode(request_path.read_bytes(), 128 * 1024))
        print(json.dumps(result, allow_nan=False))
    except (BasesError, ValueError, OSError, KeyError, TypeError, IndexError,
            RecursionError) as error:
        parser.exit(1, f"Native base build failed: {error}\n")


if __name__ == "__main__":
    main()
