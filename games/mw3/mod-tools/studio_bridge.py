"""JSON-over-stdout bridge between Core Critical Mod Studio and the Python mod tools.

Run with isolated Python (`python -I studio_bridge.py <command> ...`). Every call
prints exactly one JSON object on standard output and exits 0 only when `"ok": true`.
Errors print `{"ok": false, "context": ..., "message": ...}` and exit non-zero; any
argparse exit (`-h`/`--help` included) prints the same shape with context `"arguments"`.

Commands:
- `version`: report bridge, Python and Pillow versions.
- `inspect-source`: extract one LOD's normalized scene JSON to `--geometry-out` and
  return object summaries (name, material, triangle count) on standard output.
- `convert`: run the converter's convert() on a project into a fresh `--output`
  directory and return `{ok, output, report}`; a failure reports the innermost
  field/object context instead of convert()'s wrapper text.
- `build-pack`: build a complete source with native admission and return its archive.
- `check-pack`: check an archive against the runtime and stock installation.

Inputs stay read-only; Blender runs offline with scene auto-execution disabled.
"""

from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import platform
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

BRIDGE_VERSION = "1"
MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
PACKS_TOOLS_DIR = REPO_ROOT / "tools" / "packs"
SITE_PACKAGES_DIR = REPO_ROOT / "site-packages"

BLENDER_MIN_VERSION = (4, 2)
BLENDER_MAX_EXCLUSIVE_VERSION = (6, 0)
BLENDER_VERSION_TIMEOUT_SECONDS = 30
BLENDER_EXPORT_TIMEOUT_SECONDS = 300
BLENDER_ERROR_TAIL_CHARS = 6000
MAX_SCENE_JSON_BYTES = 512 * 1024 * 1024
BLENDER_LOD_KEYS = ("source", "armature", "armature_world", "collection", "objects")


def _configure_import_paths() -> None:
    """Put mod tools, pack tools and optional bundled site-packages on sys.path.

    Mod Studio runs Python with -I (isolated mode) and the installer ships an
    embeddable Python whose ._pth ignores PYTHONPATH. Adding these folders here lets
    the bridge import the converter, tools/packs modules and bundled Pillow without
    relying on environment variables.
    """
    candidates = [MOD_TOOLS_DIR, PACKS_TOOLS_DIR]
    if SITE_PACKAGES_DIR.is_dir():
        candidates.append(SITE_PACKAGES_DIR)
    for path in reversed(candidates):
        path_text = str(path)
        if path_text not in sys.path:
            sys.path.insert(0, path_text)


_configure_import_paths()

try:
    from mech_model_converter import ConversionError, convert, core  # noqa: E402
    from mech_model_converter.data import (  # noqa: E402
        Budget, fields, matrix, read_json, require)
    from mech_model_converter.glb import Glb  # noqa: E402
except Exception as error:
    # Mod Studio parses stdout as exactly one JSON object, so a missing or broken
    # converter must still emit {"ok": false, ...} and exit 1, never a traceback
    # with empty stdout.
    print(json.dumps(
        {
            "ok": False,
            "context": "bridge",
            "message": (
                "mech_model_converter import failed: "
                f"{type(error).__name__}: {error}"
            ),
        },
        allow_nan=False,
    ))
    raise SystemExit(1) from None


class _BridgeArgumentError(Exception):
    """Raised on CLI argument errors so main emits JSON instead of exiting silently."""


class _BridgeParser(argparse.ArgumentParser):
    """ArgumentParser that turns CLI usage mistakes and -h/--help into bridge errors."""

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        super().__init__(*args, **kwargs)
        self.help_text = ""

    def error(self, message: str) -> None:
        raise _BridgeArgumentError(message)

    def print_help(self, file: Any = None) -> None:
        # Keep the usage text for the JSON error instead of writing plain text to stdout.
        self.help_text = self.format_help()

    def exit(self, status: int = 0, message: str | None = None) -> None:
        # Mod Studio never passes -h, but any argparse exit (help included) must still
        # produce one JSON object on stdout rather than plain text or a silent exit 0.
        raise _BridgeArgumentError(message or self.help_text or self.format_help())


def split_error_message(text: str, default_context: str = "bridge") -> tuple[str, str]:
    """Split converter '<context>: <message>' text at the first ': '."""
    if ": " in text:
        context, message = text.split(": ", 1)
        if context:
            return context, message
    return default_context, text


# convert()'s per-LOD handler wraps inner failures as "LOD <n> (<source>): ...";
# only that wrapper carries the LOD number in parentheses.
LOD_WRAPPER_PREFIX = re.compile(r"^LOD (\d+) \(")
LOD_CONTEXT_PREFIX = re.compile(r"^LOD \d+")


def _innermost_conversion_error(error: ConversionError) -> ConversionError:
    """Walk the __cause__ chain down to the innermost ConversionError."""
    innermost = error
    while isinstance(innermost.__cause__, ConversionError):
        innermost = innermost.__cause__
    return innermost


def unwrap_convert_error(error: ConversionError) -> ConversionError:
    """Unwrap convert()'s wrapper so Mod Studio sees the context the error names.

    convert() re-wraps every inner error as "project <file>: ..." or
    "LOD <n> (<source>): ...", keeping the original as __cause__. Mod Studio routes
    an error by the field or object its context names, so use the innermost
    ConversionError's text. When that text has no "LOD <n>" prefix but the wrapper
    was the per-LOD one, keep the wrapper's LOD number as a "LOD <n>, " prefix,
    giving "LOD <n>, object X, primitive i: ..." or, for a bare GLB node label,
    "LOD <n>, <label>: ...".
    """
    innermost = _innermost_conversion_error(error)
    text = str(innermost)
    wrapper = LOD_WRAPPER_PREFIX.match(str(error))
    if wrapper is not None and LOD_CONTEXT_PREFIX.match(text) is None:
        text = f"LOD {wrapper.group(1)}, {text}"
    return ConversionError(text)


def _pillow_version() -> str | None:
    """Return the installed Pillow version when PIL.Image can be imported, else None."""
    try:
        import PIL
        from PIL import Image  # noqa: F401
    except ImportError:
        return None
    version = getattr(PIL, "__version__", None)
    return version if isinstance(version, str) else None


def command_version() -> dict[str, Any]:
    """Return bridge, Python and Pillow versions."""
    return {
        "ok": True,
        "bridge_version": BRIDGE_VERSION,
        "python": platform.python_version(),
        "pillow": _pillow_version(),
    }


def _check_blender_version(blender_exe: Path, lod: int) -> None:
    """Enforce the same 4.2-5.x Blender version rule as convert()."""
    context = f"LOD {lod} Blender"
    try:
        completed = subprocess.run(
            [str(blender_exe), "--version"],
            capture_output=True,
            text=True,
            timeout=BLENDER_VERSION_TIMEOUT_SECONDS,
            check=False,
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        raise ConversionError(f"{context}: {error}") from error
    match = re.search(r"^Blender (\d+)\.(\d+)\.\d+\b", completed.stdout, re.MULTILINE)
    version_supported = (
        completed.returncode == 0
        and match is not None
        and BLENDER_MIN_VERSION
        <= (int(match.group(1)), int(match.group(2)))
        < BLENDER_MAX_EXCLUSIVE_VERSION
    )
    require(version_supported, context, "supported Blender versions are 4.2–5.x")


def _inspect_blend(
    source_path: Path,
    source_value: str,
    config: dict[str, Any],
    lod: int,
    blender: Path | None,
) -> dict[str, Any]:
    """Run the converter's blender_export.py on a single-LOD temporary project."""
    context = f"LOD {lod}"
    require(
        blender is not None and Path(blender).is_file(),
        context,
        ".blend requires --blender PATH",
    )
    blender_exe = Path(blender).resolve()
    _check_blender_version(blender_exe, lod)
    require(source_path.is_file(), context, f"source file not found: {source_value}")

    # Pass only the fields blender_export.py uses so inspecting a fresh or unmapped
    # project never depends on finished rig/part/material tables. blender_export.py
    # indexes project["lods"][int(lod)], so pad earlier slots when inspecting LOD 1.
    lod_only_config = {key: config[key] for key in BLENDER_LOD_KEYS if key in config}
    temp_lods: list[dict[str, Any]] = [{} for _ in range(lod)]
    temp_lods.append(lod_only_config)
    temp_project = {"lods": temp_lods}

    exporter_script = Path(core.__file__).with_name("blender_export.py")
    with tempfile.TemporaryDirectory(prefix="studio-bridge-blend-") as temporary_dir:
        temporary = Path(temporary_dir)
        temp_project_path = temporary / "project.json"
        intermediate_path = temporary / f"lod{lod}.json"
        log_path = temporary / f"blender{lod}.log"
        temp_project_path.write_text(
            json.dumps(temp_project, allow_nan=False),
            encoding="utf-8",
        )
        command = [
            str(blender_exe),
            "--background",
            "--factory-startup",
            "--disable-autoexec",
            "--offline-mode",
            str(source_path.resolve()),
            "--python-exit-code",
            "1",
            "--python",
            str(exporter_script),
            "--",
            str(temp_project_path),
            str(lod),
            str(intermediate_path),
        ]
        try:
            with log_path.open("w", encoding="utf-8") as stream:
                completed = subprocess.run(
                    command,
                    stdout=stream,
                    stderr=subprocess.STDOUT,
                    timeout=BLENDER_EXPORT_TIMEOUT_SECONDS,
                    check=False,
                )
        except (OSError, subprocess.TimeoutExpired) as error:
            raise ConversionError(f"LOD {lod} Blender: {error}") from error
        log_tail = log_path.read_text(encoding="utf-8", errors="replace")[
            -BLENDER_ERROR_TAIL_CHARS:
        ]
        error_detail = log_tail.strip() or f"Blender exited with code {completed.returncode}"
        require(completed.returncode == 0, f"LOD {lod} Blender", error_detail)
        require(
            intermediate_path.is_file(),
            f"LOD {lod} Blender",
            "Blender did not write normalized scene output",
        )
        return read_json(intermediate_path, MAX_SCENE_JSON_BYTES)


def _load_lod_config(project_file: Path, lod: int) -> dict[str, Any]:
    """Read project.json and validate only the fields needed to inspect one LOD."""
    require(project_file.is_file(), f"project {project_file.name}", "file not found")
    try:
        project = read_json(project_file)
    except (OSError, ValueError, RecursionError) as error:
        raise ConversionError(f"project {project_file.name}: {error}") from error
    require(isinstance(project, dict), f"project {project_file.name}", "expected a JSON object")
    require(
        type(project.get("version")) is int and project["version"] == 1,
        "project.version",
        "unsupported version",
    )
    require(type(lod) is int and lod in (0, 1), f"LOD {lod}", "expected LOD 0 or 1")
    lods = project.get("lods")
    require(isinstance(lods, list) and lod < len(lods), f"LOD {lod}", "missing LOD configuration")
    config = lods[lod]
    context = f"LOD {lod}"
    require(isinstance(config, dict), context, "expected a JSON object")

    source_value = config.get("source")
    require(isinstance(source_value, str) and bool(source_value), context, "source required")
    if "armature_world" in config:
        require("armature" in config, context, "armature_world requires armature")
        matrix(config["armature_world"], context)
    for selector in ("collection", "armature"):
        if selector in config:
            selector_value = config[selector]
            require(
                isinstance(selector_value, str) and bool(selector_value.strip()),
                f"{context}.{selector}",
                "expected non-empty string",
            )
    source_suffix = Path(source_value).suffix.lower()
    has_blender_selectors = any(
        key in config for key in ("collection", "armature", "armature_world")
    )
    require(
        source_suffix == ".blend" or not has_blender_selectors,
        context,
        "collection/armature selectors require a Blender source",
    )
    if "objects" in config:
        selected = config["objects"]
        require(
            isinstance(selected, list)
            and all(isinstance(item, str) and bool(item) for item in selected)
            and len(set(selected)) == len(selected),
            context,
            "ambiguous object selection",
        )
    return config


def _summarize_scene(scene: Any, lod: int) -> list[dict[str, Any]]:
    """Validate a converter normalized scene v1 document and return object summaries."""
    context = f"LOD {lod}"
    fields(scene, ["version", "objects"], [], context)
    require(
        type(scene["version"]) is int and scene["version"] == 1,
        context,
        "unsupported intermediate version",
    )
    require(
        isinstance(scene["objects"], list) and bool(scene["objects"]),
        context,
        "missing LOD geometry",
    )
    budget = Budget()
    summaries: list[dict[str, Any]] = []
    for entry in scene["objects"]:
        fields(entry, ["name", "material", "vertices"], [], context)
        object_name = entry["name"]
        material_name = entry["material"]
        vertices = entry["vertices"]
        require(isinstance(object_name, str) and bool(object_name), context, "invalid object name")
        require(
            isinstance(material_name, str) and bool(material_name),
            context,
            "invalid material name",
        )
        at = f"{context}, object {object_name}, material {material_name}"
        require(
            isinstance(vertices, list) and len(vertices) > 0 and len(vertices) % 3 == 0,
            at,
            "expected triangle corners",
        )
        budget.corners(len(vertices), context, "prepared")
        summaries.append(
            {
                "name": object_name,
                "material": material_name,
                "triangles": len(vertices) // 3,
            }
        )
    return summaries


def _write_scene_atomic(geometry_path: Path, scene: dict[str, Any]) -> None:
    """Write normalized scene JSON atomically so failures never leave a partial file."""
    geometry_path.parent.mkdir(parents=True, exist_ok=True)
    serialized = json.dumps(scene, allow_nan=False)
    temporary_path: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w",
            encoding="utf-8",
            prefix="studio-scene-",
            suffix=".tmp",
            dir=geometry_path.parent,
            delete=False,
        ) as stream:
            temporary_path = Path(stream.name)
            stream.write(serialized)
        os.replace(temporary_path, geometry_path)
    except BaseException:
        if temporary_path is not None:
            temporary_path.unlink(missing_ok=True)
        raise


def inspect_source(
    project_path: Path,
    lod: int,
    geometry_out: Path,
    *,
    blender: Path | None = None,
) -> dict[str, Any]:
    """Inspect one LOD's source, write normalized scene JSON and return object summaries."""
    project_file = Path(project_path).resolve()
    config = _load_lod_config(project_file, lod)
    context = f"LOD {lod}"
    source_value = config["source"]
    source_path = project_file.parent / source_value
    suffix = source_path.suffix.lower()
    geometry_path = Path(geometry_out).resolve()
    require(
        geometry_path != project_file and geometry_path != source_path.resolve(),
        context,
        "geometry output must not overwrite project or source input",
    )
    require(not geometry_path.is_dir(), context, "geometry output path is a directory")

    try:
        if suffix == ".glb":
            require(source_path.is_file(), context, f"source file not found: {source_value}")
            scene = Glb(source_path, Budget()).scene(config.get("objects"))
        elif suffix == ".blend":
            scene = _inspect_blend(source_path, source_value, config, lod, blender)
        elif suffix == ".json":
            require(source_path.is_file(), context, f"source file not found: {source_value}")
            scene = read_json(source_path, MAX_SCENE_JSON_BYTES)
        else:
            require(
                False,
                source_path.name,
                f"unsupported input {suffix}; use .blend, .glb or normalized .json",
            )
        summaries = _summarize_scene(scene, lod)
        if suffix == ".json" and "objects" in config:
            found_names = {item["name"] for item in summaries}
            require(
                found_names == set(config["objects"]),
                context,
                "object selection differs from normalized intermediate",
            )
    except ConversionError:
        raise
    except (
        OSError,
        ValueError,
        KeyError,
        IndexError,
        TypeError,
        AttributeError,
        OverflowError,
        RecursionError,
        struct.error,
    ) as error:
        raise ConversionError(f"{context} ({source_path.name}): {error}") from error

    _write_scene_atomic(geometry_path, scene)
    # Report the path as the caller gave it. resolve() expands junctions, subst drives and
    # 8.3 names, so returning it would not match the path Mod Studio asked for and checks.
    return {
        "ok": True,
        "lod": lod,
        "objects": summaries,
        "geometry": str(Path(geometry_out).absolute()),
    }


def convert_project(
    project_path: Path,
    output: Path,
    *,
    blender: Path | None = None,
) -> dict[str, Any]:
    """Convert both LODs with the converter's convert() into a fresh output directory.

    The converter owns validation and publication; the bridge only unwraps its
    error contexts (see unwrap_convert_error) and reports the published paths.
    """
    try:
        convert(project_path, output, blender=blender)
    except ConversionError as error:
        raise unwrap_convert_error(error) from None
    # Report the path as Mod Studio passed it (absolute, links not expanded): the client
    # compares it with the path it asked for, as inspect-source does.
    output_directory = Path(output).absolute()
    return {
        "ok": True,
        "output": str(output_directory),
        "report": str(output_directory / "report.json"),
    }


def build_pack(source: Path, output: Path, runtime: Path, install: Path) -> dict[str, Any]:
    """Build a complete mech while keeping tool diagnostics off bridge stdout."""
    diagnostics = io.StringIO()
    try:
        with contextlib.redirect_stdout(diagnostics), contextlib.redirect_stderr(diagnostics):
            import complete_mech_builder

            archive = complete_mech_builder.build_complete_mech(
                source, output, native_runtime=runtime, stock_root=install
            )
    except Exception as error:
        if diagnostics.getvalue():
            raise RuntimeError(f"{error}\n{diagnostics.getvalue()}") from error
        raise
    return {"ok": True, "archive": str(Path(archive).absolute())}


def check_pack(pack: Path, runtime: Path, install: Path) -> dict[str, Any]:
    """Check one pack; argparse exits and diagnostics still obey the JSON transport."""
    diagnostics = io.StringIO()
    try:
        with contextlib.redirect_stdout(diagnostics), contextlib.redirect_stderr(diagnostics):
            import pack_checker

            try:
                exit_code = pack_checker.main(
                    ["--runtime", str(runtime), "--install", str(install), "--", str(pack)]
                )
            except SystemExit as error:
                exit_code = 0 if error.code is None else error.code
    except Exception as error:
        if diagnostics.getvalue():
            raise RuntimeError(f"{error}\n{diagnostics.getvalue()}") from error
        raise
    checker_output = diagnostics.getvalue()
    if exit_code != 0:
        raise RuntimeError(checker_output or f"pack checker exited with code {exit_code}")
    return {"ok": True, "pack": str(Path(pack).absolute()), "message": checker_output}


def build_parser() -> _BridgeParser:
    """Create the CLI argument parser for bridge commands."""
    parser = _BridgeParser(prog="studio_bridge.py", description=__doc__.splitlines()[0])
    subparsers = parser.add_subparsers(dest="command", required=True)

    subparsers.add_parser("version", help="report bridge, Python and Pillow versions")

    inspect_parser = subparsers.add_parser(
        "inspect-source",
        help="extract one LOD's normalized scene JSON and list its objects",
    )
    inspect_parser.add_argument("--project", type=Path, required=True)
    inspect_parser.add_argument("--lod", type=int, required=True)
    inspect_parser.add_argument("--blender", type=Path, default=None)
    inspect_parser.add_argument("--geometry-out", type=Path, required=True)

    convert_parser = subparsers.add_parser(
        "convert",
        help="convert both LODs of a project into a fresh output directory",
    )
    convert_parser.add_argument("--project", type=Path, required=True)
    convert_parser.add_argument("--output", type=Path, required=True)
    convert_parser.add_argument("--blender", type=Path, default=None)

    build_pack_parser = subparsers.add_parser("build-pack", help="build a complete mech pack")
    build_pack_parser.add_argument("--source", type=Path, required=True)
    build_pack_parser.add_argument("--output", type=Path, required=True)
    build_pack_parser.add_argument("--runtime", type=Path, required=True)
    build_pack_parser.add_argument("--install", type=Path, required=True)

    check_pack_parser = subparsers.add_parser("check-pack", help="check a complete mech pack")
    check_pack_parser.add_argument("--pack", type=Path, required=True)
    check_pack_parser.add_argument("--runtime", type=Path, required=True)
    check_pack_parser.add_argument("--install", type=Path, required=True)
    return parser


def _emit(payload: dict[str, Any]) -> None:
    print(json.dumps(payload, allow_nan=False))


def main(arguments: list[str] | None = None) -> int:
    """Dispatch one bridge command and always emit a single JSON object on stdout."""
    try:
        args = build_parser().parse_args(arguments)
        if args.command == "version":
            payload = command_version()
        elif args.command == "inspect-source":
            payload = inspect_source(
                args.project,
                args.lod,
                args.geometry_out,
                blender=args.blender,
            )
        elif args.command == "convert":
            payload = convert_project(args.project, args.output, blender=args.blender)
        elif args.command == "build-pack":
            payload = build_pack(args.source, args.output, args.runtime, args.install)
        elif args.command == "check-pack":
            payload = check_pack(args.pack, args.runtime, args.install)
        else:
            raise _BridgeArgumentError(f"unknown command: {args.command}")
    except _BridgeArgumentError as error:
        _emit({"ok": False, "context": "arguments", "message": str(error)})
        return 1
    except ConversionError as error:
        context, message = split_error_message(str(error))
        _emit({"ok": False, "context": context, "message": message})
        return 1
    except Exception as error:
        context, message = split_error_message(str(error))
        _emit({"ok": False, "context": context, "message": message})
        return 1

    _emit(payload)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
