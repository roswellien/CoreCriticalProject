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
import re
import shutil
import sys
import tempfile
from pathlib import Path

MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2] if len(MOD_TOOLS_DIR.parents) > 2 else MOD_TOOLS_DIR
for _path in (MOD_TOOLS_DIR, REPO_ROOT / "tools" / "packs"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

from donor_bases import BasesError, _check, _hash, _verified_file, _verified_record  # noqa: E402
from mech_model_converter import core as converter_core  # noqa: E402
from mech_model_converter import cockpit as cockpit_module  # noqa: E402
from mech_model_converter.data import Budget, CockpitError, ConversionError  # noqa: E402
from mw3_donor import decode, local_path  # noqa: E402

MODEL_PATTERN = re.compile(r"[a-z][a-z0-9_]{0,14}")
# cockpit-visual.json, cockpit-report.json and this module's own prepare report are
# build-only: schema 3 forbids unknown payload files and native admission rejects
# untraversed ones, so P14/P15 must not stage them. Every other produced file is a
# payload candidate.
BUILD_ONLY_FILES = {"cockpit-visual.json", "cockpit-report.json", "cockpit-prepare-report.json"}
MAX_SECTION_BYTES = 1024 * 1024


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


def _load_candidate(run):
    candidate_path = _verified_file(run, "project.candidate.json", "run")
    candidate = decode(candidate_path.read_bytes())
    _check(isinstance(candidate, dict) and candidate.get("version") == 1, "candidate",
           "The accepted candidate must be converter project v1.")
    model = candidate.get("model")
    _check(isinstance(model, str) and MODEL_PATTERN.fullmatch(model), "model",
           "Model must match ^[a-z][a-z0-9_]{0,14}$.")
    _check(model not in ("soil", "icon"), "model", f"{model} is a reserved model name.")
    _check(isinstance(candidate.get("lods"), list) and len(candidate["lods"]) == 2,
           "candidate.lods", "Exactly two LODs required.")
    return candidate_path, candidate


def _load_fit_report(run):
    report_path = _verified_file(run, "fit-report.json", "run")
    report = decode(report_path.read_bytes())
    _check(report.get("run") == run.name, "fit-report.run",
           "The fit report belongs to a different run directory.")
    _verified_record(run, report["candidate"], "candidate")
    return report_path, report


def _verify_bases(bases, model):
    """The P11 output must be the current one: its report's role hashes are rechecked
    against the files on disk before the cockpit appends to its materials."""
    report_path = _verified_file(bases, "bases-report.json", "bases")
    report = decode(report_path.read_bytes())
    _check(report.get("model") == model, "bases-report",
           "The native bases were built for a different model.")
    files = {}
    for role, record in report["roles"].items():
        path = _verified_record(bases, record, f"bases {role}")
        files[role] = path
    materials = decode(files["materials"].read_bytes())
    _check(isinstance(materials, list) and materials, "bases materials",
           "The bases material table must be a non-empty list.")
    return report_path, report, files, materials


def _convert_own_cockpit(request, run, report, candidate, bases_files, bases_materials, raw_output):
    """Convert the run's cockpit.json through the existing cockpit step."""
    section_path = local_path(Path(request["section"]))
    _check(section_path.is_file() and section_path.stat().st_size <= MAX_SECTION_BYTES,
           "section", "The cockpit section file is missing or exceeds 1 MiB.")
    section = decode(section_path.read_bytes(), MAX_SECTION_BYTES)
    _check(isinstance(section, dict), "section", "Expected a cockpit section object.")
    cockpit_scene_record = report.get("cockpit")
    _check(isinstance(cockpit_scene_record, dict), "fit-report.cockpit",
           "This run has no accepted source interior.")
    scene_path = _verified_record(run, cockpit_scene_record, "cockpit")

    # Assemble the conversion project: the accepted candidate plus the project's
    # cockpit section, with the source bound to the run's immutable cockpit scene.
    section = dict(section)
    section["source"] = "cockpit.json"
    project = dict(candidate)
    project["cockpit"] = section
    converter_core.validate_project(project)
    base = section["base"]
    _check(base.get("mode") in ("generate", "authored"), "cockpit.base",
           "An own interior is converted (generate/authored); the stock share is the "
           "no-interior path and is never combined with an own cockpit.")

    overlays = None
    if request.get("overlays"):
        overlays_path = local_path(Path(request["overlays"]))
        _check(overlays_path.is_file(), "overlays", "The named overlays file is missing.")
        overlays = decode(overlays_path.read_bytes())

    raw_output.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix=".donor-cockpit-", dir=raw_output.parent))
    try:
        folder = stage / "project"
        folder.mkdir()
        _write_json(folder / "project.json", project)
        shutil.copyfile(scene_path, folder / "cockpit.json")
        budget = Budget()
        scene, _glb = cockpit_module.load_scene(
            folder / "project.json", "cockpit.json", section, "cockpit", None, stage, budget)
        outputs = cockpit_module.build_cockpit(
            project, scene, None, folder,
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
                "run/cockpit.json": {"path": "cockpit.json", "sha256": _hash(scene_path),
                                      "bytes": scene_path.stat().st_size},
                "section": {"path": section_path.name, "sha256": _hash(section_path),
                            "bytes": section_path.stat().st_size},
                "bases/materials.json": {"path": "materials.json",
                                         "sha256": _hash(bases_files["materials"]),
                                         "bytes": bases_files["materials"].stat().st_size},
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


def _stock_share(request, run, candidate, raw_output):
    """No source interior: the exclusive stock cockpit.hud share and the decoded donor
    eye/cage. No HD binding is invented for the share."""
    definition_path = local_path(Path(request["definition"]))
    _check(definition_path.is_file(), "definition", "The decoded definition is missing.")
    definition = decode(definition_path.read_bytes())
    desired = _definition_row(definition, "desired_pos")
    _check(isinstance(desired, list) and len(desired) == 3
           and all(isinstance(value, str) and math.isfinite(float(value)) for value in desired),
           "definition", "The decoded donor eye (camera attach desired_pos) is missing or invalid.")
    cage = _definition_row(definition, "cage")
    _check(isinstance(cage, list) and cage and isinstance(cage[0], str) and cage[0],
           "definition", "The decoded donor hud cage is missing or invalid.")
    texts, _values = cockpit_module.format_eye([float(value) for value in desired])
    eye = {
        "source": [float(value) for value in desired],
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
            "definition": {"path": definition_path.name, "sha256": _hash(definition_path),
                           "bytes": definition_path.stat().st_size},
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
    """Convert the accepted run's cockpit, or return the exclusive stock share."""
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

    candidate_path, candidate = _load_candidate(run)
    _report_path, fit_report = _load_fit_report(run)
    model = candidate["model"]
    _bases_report_path, _bases_report, bases_files, bases_materials = _verify_bases(bases, model)
    # The conversion directory only binds the model identity for this preparation.
    conversion_report = decode(_verified_file(conversion, "report.json", "conversion").read_bytes())
    _check(conversion_report.get("model") == model, "conversion report",
           "The HD conversion was made for a different model.")

    if isinstance(fit_report.get("cockpit"), dict):
        _check(isinstance(request.get("section"), str), "section",
               "An own interior needs the project's cockpit section JSON.")
        return _convert_own_cockpit(request, run, fit_report, candidate, bases_files,
                                   bases_materials, raw_output)
    _check(isinstance(request.get("definition"), str), "definition",
           "Without a source interior the decoded donor definition is required for the "
           "stock eye and cage.")
    return _stock_share(request, run, candidate, raw_output)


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
            TypeError, IndexError, RecursionError) as error:
        parser.exit(1, f"Cockpit preparation failed: {error}\n")


if __name__ == "__main__":
    main()
