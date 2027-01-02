"""Prepare the donor cockpit: an own converted interior, or the exclusive stock share.

P13 of the donor-import plan. With an accepted source interior (the fit run's
cockpit.json scene carrying markers.cockpit_eye) this converts it through the existing
cockpit step, after both native bases, using their current materials.json (and optional
named overlays): exterior material entries are preserved while cockpit materials are
appended. Without an interior it returns the exclusive stock cockpit.hud share plus the
motion donor's decoded eye and cage — never both, and the share gets no invented HD
binding.

The own-cockpit result is the native HUD tree, the appended materials, images and
named overlays, the HD mesh/textures/marks, and the build-only cockpit-visual.json and
cockpit-report.json. The report supplies eye.definition_line and eye.cage_line for the
final definition writing; the two cockpit JSON sidecars stay build-only and are marked
as such, so P14/P15 never stage them into a payload.
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import re
import shutil
import struct
import sys
import tempfile
from pathlib import Path

MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2] if len(MOD_TOOLS_DIR.parents) > 2 else MOD_TOOLS_DIR
for _path in (MOD_TOOLS_DIR, REPO_ROOT / "tools" / "packs"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

from donor_bases import (  # noqa: E402
    BasesError, InputSnapshot, MAX_INPUT_BYTES, _check, _verified_file, _verified_record,
)
from mech_model_converter import core as converter_core  # noqa: E402
from mech_model_converter import cockpit as cockpit_module  # noqa: E402
from mech_model_converter.data import Budget, CockpitError, ConversionError  # noqa: E402
from mw3_donor import MAX_JSON, _schema, decode, local_path  # noqa: E402

MODEL_PATTERN = re.compile(r"[a-z][a-z0-9_]{0,14}")
# cockpit-visual.json, cockpit-report.json and this module's own prepare report are
# build-only: schema 3 forbids unknown payload files and native admission rejects
# untraversed ones, so P14/P15 must not stage them. Every other produced file is a
# payload candidate.
BUILD_ONLY_FILES = {"cockpit-visual.json", "cockpit-report.json", "cockpit-prepare-report.json"}
MAX_SECTION_BYTES = 1024 * 1024
MAX_IMAGE_BYTES = 64 * 1024 * 1024
CAGE_NAME = re.compile(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,63}")


def _dump_json(document):
    return json.dumps(document, allow_nan=False, separators=(",", ":")).encode("utf-8") + b"\n"


def _write_json(path, document):
    path.write_text(json.dumps(document, allow_nan=False, separators=(",", ":")),
                    encoding="utf-8")


def _definition_row(definition, key):
    """The full value list of the first row named `key`, or None (definition rows
    are [key, values]; the typed reader's JSON keeps text values)."""
    if isinstance(definition, list):
        if key in definition:
            index = definition.index(key)
            if index + 1 < len(definition) and isinstance(definition[index + 1], list):
                return definition[index + 1]
        for item in definition:
            found = _definition_row(item, key)
            if found is not None:
                return found
    return None


def _load_candidate(run, inputs):
    candidate_path = _verified_file(run, "project.candidate.json", "run")
    candidate = decode(inputs.read(candidate_path, "candidate", MAX_JSON))
    _check(isinstance(candidate, dict) and candidate.get("version") == 1, "candidate",
           "The accepted candidate must be converter project v1.")
    model = candidate.get("model")
    _check(isinstance(model, str) and MODEL_PATTERN.fullmatch(model), "model",
           "Model must match ^[a-z][a-z0-9_]{0,14}$.")
    _check(model not in ("soil", "icon"), "model", f"{model} is a reserved model name.")
    _check(isinstance(candidate.get("lods"), list) and len(candidate["lods"]) == 2
           and all(isinstance(lod, dict) for lod in candidate["lods"]),
           "candidate.lods", "Exactly two LOD objects required.")
    return candidate_path, candidate


def _load_fit_report(run, inputs):
    report_path = _verified_file(run, "fit-report.json", "run")
    report = decode(inputs.read(report_path, "fit-report", MAX_JSON))
    _schema(report, "donor-fit-report")
    _check(isinstance(report, dict) and report.get("run") == run.name, "fit-report.run",
           "The fit report belongs to a different run directory.")
    candidate_record = report.get("candidate")
    _check(isinstance(candidate_record, dict)
           and candidate_record.get("path") == "project.candidate.json",
           "fit-report.candidate",
           "The fit report must record the accepted project.candidate.json.")
    _verified_record(run, candidate_record, "candidate", inputs=inputs, limit=MAX_JSON)
    return report_path, report


def _verify_bases(bases, model, run, inputs):
    """The P11 output must be the current one: its report's role hashes are rechecked
    against the files on disk before the cockpit appends to its materials."""
    report_path = _verified_file(bases, "bases-report.json", "bases")
    report = decode(inputs.read(report_path, "bases-report", MAX_JSON), MAX_JSON)
    _check(isinstance(report, dict) and report.get("model") == model, "bases-report",
           "The native bases were built for a different model.")
    recorded_inputs = report.get("inputs")
    _check(isinstance(recorded_inputs, dict), "bases-report", "Missing accepted run records.")
    for name in ("project.candidate.json", "fit-report.json", "controller-0.json",
                 "controller-1.json"):
        record = recorded_inputs.get(f"run/{name}")
        _check(isinstance(record, dict) and record.get("path") == name,
               f"bases-report {name}", "Missing or mismatched accepted run record.")
        _verified_record(run, record, f"bases-report {name}",
                         inputs=inputs, limit=MAX_JSON)
    files = {}
    _check(isinstance(report.get("roles"), dict), "bases-report", "Expected role records.")
    _check(set(report["roles"]) == {"close", "distance", "materials"}, "bases-report",
           "Expected exactly the close, distance and materials roles.")
    for role, record in report["roles"].items():
        path = _verified_record(bases, record, f"bases {role}", inputs=inputs)
        files[role] = path
    materials = decode(inputs.read(files["materials"], "bases materials", MAX_JSON), MAX_JSON)
    _check(isinstance(materials, list) and materials, "bases materials",
           "The bases material table must be a non-empty list.")
    return report_path, report, files, materials


def _same_source(first, second):
    """True when two project-relative source names denote the same file, compared the
    way the converter's own same_file check in core.py compares them."""
    return (os.path.normcase(os.path.normpath(first))
            == os.path.normcase(os.path.normpath(second)))


def _project_input_path(root, relative, label):
    _check(root is not None, label,
           "Supply the real project folder in request.project to read this cockpit input.")
    path = _verified_file(root, relative, label)
    _check(path.stat().st_nlink == 1, label, "Linked cockpit inputs are forbidden.")
    return path


def _project_input(root, relative, label, limit, inputs):
    return inputs.read(_project_input_path(root, relative, label), label, limit)


def _convert_own_cockpit(request, run, report, candidate, bases_files, bases_materials,
                         raw_output, inputs=None):
    """Convert the run's cockpit.json through the existing cockpit step."""
    if inputs is None:
        inputs = InputSnapshot()
    section_path = local_path(Path(request["section"]))
    _check(section_path.is_file() and section_path.stat().st_size <= MAX_SECTION_BYTES,
           "section", "The cockpit section file is missing or exceeds 1 MiB.")
    section = decode(inputs.read(section_path, "section", MAX_SECTION_BYTES), MAX_SECTION_BYTES)
    _check(isinstance(section, dict), "section", "Expected a cockpit section object.")
    cockpit_scene_record = report.get("cockpit")
    _check(isinstance(cockpit_scene_record, dict), "fit-report.cockpit",
           "This run has no accepted source interior.")
    # The converter reads a scene JSON with a 512 MiB limit (the Nova's cockpit.json
    # is 77 MB), so verify the run's scene with the same limit.
    scene_path = _verified_record(run, cockpit_scene_record, "cockpit",
                                  inputs=inputs, limit=MAX_INPUT_BYTES)

    # Assemble the conversion project: the accepted candidate plus the project's
    # cockpit section, with the source bound to the run's immutable cockpit scene.
    section = dict(section)
    original_source = section.get("source")
    section["source"] = "cockpit.json"
    shared_base_file = False
    base = section.get("base")
    authored_base = (isinstance(base, dict) and base.get("mode") == "authored"
                     and isinstance(original_source, str))
    if authored_base:
        base_source = base.get("source", original_source)
        if isinstance(base_source, str) and _same_source(base_source, original_source):
            # The authored base shares the cockpit's own file. When that file has
            # screens it cannot also be the base: refuse with a plain message and
            # ask for a separate base file. Without screens the converter's own
            # same-file rule applies (objects or collection needed), so rewrite the
            # base source before validate_project sees it.
            _check(not section.get("screens"), "cockpit.base",
                   "An authored base that shares the cockpit's own file cannot be used "
                   "when that file has screens; use a separate base file.")
            section["base"] = {**base, "source": "cockpit.json"}
            shared_base_file = True
    project = dict(candidate)
    project["cockpit"] = section
    converter_core.validate_project(project)
    base = section["base"]
    _check(base.get("mode") in ("generate", "authored"), "cockpit.base",
           "An own interior is converted (generate/authored); the stock share is the "
           "no-interior path and is never combined with an own cockpit.")
    project_root = None
    if request.get("project") is not None:
        _check(isinstance(request["project"], str), "project", "Expected a project folder path.")
        project_root = local_path(Path(request["project"]))
        _check(project_root.is_dir(), "project", "The real project folder must exist.")

    overlays = None
    overlays_path = None
    if request.get("overlays"):
        _check(isinstance(request["overlays"], str), "overlays",
               "Expected an overlays file path.")
        overlays_path = local_path(Path(request["overlays"]))
        _check(overlays_path.is_file(), "overlays", "The named overlays file is missing.")
        overlays = decode(inputs.read(overlays_path, "overlays", MAX_JSON), MAX_JSON)

    raw_output.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix=".donor-cockpit-", dir=raw_output.parent))
    try:
        folder = stage / "project"
        folder.mkdir()
        (folder / "cockpit.json").write_bytes(inputs.files[scene_path])
        project_records = {}
        for index, (name, material) in enumerate(section["materials"].items()):
            if "image" not in material:
                continue
            relative = material["image"]
            data = _project_input(project_root, relative, f"cockpit image {name}",
                                  MAX_IMAGE_BYTES, inputs)
            private_name = f"assets/image-{index}{Path(relative).suffix}"
            destination = folder / private_name
            destination.parent.mkdir(exist_ok=True)
            destination.write_bytes(data)
            section["materials"][name] = {**material, "image": private_name}
            project_records[f"project/{relative}"] = {
                "path": relative, **inputs.record(project_root / relative),
            }
        if base["mode"] == "authored" and "source" in base and not shared_base_file:
            relative = base["source"]
            # A separate base source is checked with the converter's own 512 MiB
            # scene limit and streamed into private staging without keeping its bytes.
            source_path = _project_input_path(project_root, relative, "cockpit base source")
            private_name = f"base{Path(relative).suffix}"
            inputs.copy(source_path, "cockpit base source", folder / private_name,
                        MAX_INPUT_BYTES)
            section["base"] = {**base, "source": private_name}
            project_records[f"project/{relative}"] = {
                "path": relative, **inputs.record(source_path),
            }
        _write_json(folder / "project.json", project)
        budget = Budget()
        scene, glb = cockpit_module.load_scene(
            folder / "project.json", "cockpit.json", section, "cockpit", None, stage, budget)
        base_scene = base_glb = None
        if base["mode"] == "authored":
            base_config = section["base"]
            base_scene, base_glb = cockpit_module.load_scene(
                folder / "project.json", base_config.get("source", "cockpit.json"),
                base_config, "cockpit-base", None, stage, budget)
        outputs = cockpit_module.build_cockpit(
            project, scene, base_scene, folder, glb=glb, base_glb=base_glb,
            materials=list(bases_materials), overlays=overlays, budget=budget,
        )
        # The cockpit conversion appends after the native bases' materials: every
        # exterior entry keeps its index.
        appended = decode(outputs.files["materials.json"])
        _check(appended[: len(bases_materials)] == bases_materials, "materials",
               "The cockpit conversion must preserve the exterior material entries while "
               "appending.")
        eye = outputs.report["eye"]
        _check(eye.get("box", {}).get("eye_inside") is True, "cockpit_eye",
               "The cockpit eye must lie inside the cockpit's box grown by the margin.")
        _check("definition_line" in eye and "cage_line" in eye, "cockpit report",
               "The report must supply eye.definition_line and eye.cage_line.")
        files = {}
        for name, data in sorted(outputs.files.items()):
            (stage / name).parent.mkdir(parents=True, exist_ok=True)
            (stage / name).write_bytes(data)
            files[name] = {
                "sha256": hashlib.sha256(data).hexdigest(),
                "bytes": len(data),
                "payload": name not in BUILD_ONLY_FILES,
            }
        report_document = {
            "version": 1,
            "model": candidate["model"],
            "mode": "own",
            "run": run.name,
            "eye": {
                "source": eye["source"],
                "torso": eye["torso"],
                "definition_line": eye["definition_line"],
                "cage_line": eye["cage_line"],
                "box": eye["box"],
            },
            "share": None,
            "files": files,
            "warnings": outputs.report["warnings"],
            "inputs": {
                **project_records,
                "run/cockpit.json": {"path": "cockpit.json", **inputs.record(scene_path)},
                "section": {"path": section_path.name, **inputs.record(section_path)},
                "bases/materials.json": {"path": "materials.json",
                                         **inputs.record(bases_files["materials"])},
                **({"overlays": {"path": overlays_path.name, **inputs.record(overlays_path)}}
                   if overlays_path is not None else {}),
            },
        }
        # The converter's own cockpit-report.json and cockpit-visual.json stay in the
        # output marked build-only; this preparation summary sits beside them.
        prepare_name = "cockpit-prepare-report.json"
        (stage / prepare_name).write_bytes(_dump_json(report_document))
        files[prepare_name] = {
            "sha256": hashlib.sha256((stage / prepare_name).read_bytes()).hexdigest(),
            "bytes": (stage / prepare_name).stat().st_size,
            "payload": False,
        }
        local_path(raw_output)
        _check(not raw_output.exists() and not raw_output.is_symlink(), "output",
               "Output appeared during the cockpit conversion.")
        shutil.rmtree(folder)
        stage.rename(raw_output)
    finally:
        if stage.exists():
            shutil.rmtree(stage, ignore_errors=True)
    return {
        "ok": True,
        "mode": "own",
        "output": str(raw_output),
        "report": str(raw_output / "cockpit-prepare-report.json"),
        "eye": report_document["eye"],
        "files": files,
    }


def _stock_share(request, run, candidate, raw_output, inputs=None):
    """No source interior: the exclusive stock cockpit.hud share and the decoded donor
    eye/cage. No HD binding is invented for the share."""
    if inputs is None:
        inputs = InputSnapshot()
    definition_path = local_path(Path(request["definition"]))
    _check(definition_path.is_file(), "definition", "The decoded definition is missing.")
    definition = decode(inputs.read(definition_path, "definition", MAX_JSON), MAX_JSON)
    desired = _definition_row(definition, "desired_pos")
    valid_eye = isinstance(desired, list) and len(desired) == 3
    values = []
    if valid_eye:
        try:
            values = [float(value) for value in desired if isinstance(value, str)]
            valid_eye = len(values) == 3 and all(
                math.isfinite(value) and abs(value) <= cockpit_module.FLOAT32_MAX
                for value in values)
        except (ValueError, OverflowError):
            valid_eye = False
    _check(valid_eye,
           "definition", "The decoded donor eye (camera attach desired_pos) is missing or invalid.")
    cage = _definition_row(definition, "cage")
    _check(isinstance(cage, list) and cage and isinstance(cage[0], str)
           and CAGE_NAME.fullmatch(cage[0]),
           "definition", "The decoded donor hud cage is missing or invalid.")
    texts, _values = cockpit_module.format_eye(values)
    eye = {
        "source": values,
        "torso": texts,
        "definition_line": cockpit_module.definition_line(texts),
        "cage_line": f'"hud" ("cage" ("{cage[0]}"))',
        "box": None,
    }
    report_document = {
        "version": 1,
        "model": candidate["model"],
        "mode": "stock",
        "run": run.name,
        "eye": eye,
        "share": {
            "resource": "cockpit.hud",
            "source": "stock",
            "motion_donor": candidate.get("motion_donor"),
        },
        "files": {},
        "warnings": [
            "The stock cockpit.hud share creates no HD binding; the runtime draws the "
            "stock HUD tree and the decoded eye/cage above.",
        ],
        "inputs": {
            "definition": {"path": definition_path.name, **inputs.record(definition_path)},
        },
    }
    raw_output.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix=".donor-cockpit-", dir=raw_output.parent))
    try:
        (stage / "cockpit-report.json").write_bytes(_dump_json(report_document))
        local_path(raw_output)
        _check(not raw_output.exists() and not raw_output.is_symlink(), "output",
               "Output appeared during the cockpit preparation.")
        stage.rename(raw_output)
    finally:
        if stage.exists():
            shutil.rmtree(stage, ignore_errors=True)
    return {
        "ok": True,
        "mode": "stock",
        "output": str(raw_output),
        "report": str(raw_output / "cockpit-report.json"),
        "eye": eye,
        "share": report_document["share"],
        "files": {},
    }


def prepare_cockpit(request):
    """Convert the accepted run's cockpit, or return the exclusive stock share.

    Optional request.project is the real project directory for material images and
    a separately authored base source. Checked bytes are copied into private staging.
    """
    _check(isinstance(request, dict), "request", "Expected a request object.")
    _check(request.get("version") == 1, "request.version", "Unsupported request version.")
    for key in ("run", "bases", "conversion", "output"):
        _check(isinstance(request.get(key), str), key, f"Request needs an absolute {key} path.")
    run = local_path(Path(request["run"]))
    bases = local_path(Path(request["bases"]))
    conversion = local_path(Path(request["conversion"]))
    raw_output = local_path(Path(request["output"]))
    _check(run.is_dir() and bases.is_dir() and conversion.is_dir(), "request",
           "run, bases and conversion must be existing directories.")
    _check(not raw_output.exists() and not raw_output.is_symlink(), "output",
           "Output already exists; choose a fresh build directory.")

    inputs = InputSnapshot()
    _candidate_path, candidate = _load_candidate(run, inputs)
    _report_path, fit_report = _load_fit_report(run, inputs)
    model = candidate["model"]
    _bases_report_path, _bases_report, bases_files, bases_materials = _verify_bases(
        bases, model, run, inputs)
    # The conversion directory only binds the model identity for this preparation.
    conversion_report_path = _verified_file(conversion, "report.json", "conversion")
    conversion_report = decode(inputs.read(conversion_report_path, "conversion report", MAX_JSON),
                               MAX_JSON)
    _check(isinstance(conversion_report, dict) and conversion_report.get("model") == model,
           "conversion report",
           "The HD conversion was made for a different model.")

    cockpit_record = fit_report.get("cockpit")
    if cockpit_record is not None:
        _check(isinstance(cockpit_record, dict), "fit-report.cockpit",
               "Malformed cockpit record in the fit report.")
        _check(isinstance(request.get("section"), str), "section",
               "An own interior needs the project's cockpit section JSON.")
        return _convert_own_cockpit(request, run, fit_report, candidate, bases_files,
                                   bases_materials, raw_output, inputs)
    _check(isinstance(request.get("definition"), str), "definition",
           "Without a source interior the decoded donor definition is required for the "
           "stock eye and cage.")
    return _stock_share(request, run, candidate, raw_output, inputs)


def main(argv=None):
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--request", required=True, type=Path,
                        help="absolute path to a JSON cockpit request")
    args = parser.parse_args(argv)
    try:
        request_path = local_path(args.request)
        _check(request_path.is_file() and request_path.stat().st_size <= 128 * 1024,
               "request", "Request is missing or exceeds 128 KiB.")
        result = prepare_cockpit(decode(request_path.read_bytes(), 128 * 1024))
        print(json.dumps(result, allow_nan=False))
    except (BasesError, CockpitError, ConversionError, ValueError, OSError, KeyError,
            TypeError, IndexError, RecursionError, struct.error) as error:
        parser.exit(1, f"Cockpit preparation failed: {error}\n")


if __name__ == "__main__":
    main()
