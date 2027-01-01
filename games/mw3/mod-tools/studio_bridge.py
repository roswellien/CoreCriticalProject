"""JSON-over-stdout bridge between Core Critical Mod Studio and the Python mod tools.

Run with isolated Python (`python -I studio_bridge.py <command> ...`). Every call
prints exactly one JSON object on standard output and exits 0 only when `"ok": true`.
Errors print `{"ok": false, "context": ..., "message": ...}` and exit non-zero; any
argparse exit (`-h`/`--help` included) prints the same shape with context `"arguments"`.

Commands:
- `version`: verify the mech sibling and its converter dependencies, then report
  bridge, Python and Pillow versions.
- `inspect-source`: extract one LOD's normalized scene JSON to `--geometry-out` and
  return object summaries (name, material, triangle count) on standard output.
- `convert`: run the converter's convert() on a project into a fresh `--output`
  directory and return `{ok, output, report}`; a failure reports the innermost
  field/object context instead of convert()'s wrapper text.
- `build-pack`: build a complete source with native admission and return its archive.
- `check-pack`: check an archive against the runtime and stock installation.
- `campaign-maps`: list the installed map packs and their missions.
- `campaign-validate`: list every problem in a campaign project.
- `campaign-build`: compile a campaign project into a checked pack.
- `campaign-check`: check a campaign pack together with the map packs it needs.
- `map-prepare`: prepare immutable map caches for one base operation.
- `map-extract-assets`: extract preview terrain, objects and textures into a map cache generation.
- `map-check-project`: list what stops a map project's export, without reading the game.
- `map-check-terrain`: try a map project's height changes on prepared ground.
- `map-describe-lighting`: list the lighting fields, limits and presets, without reading the game.
- `map-build-pack`: export a map project as an archive in an existing folder.
- `map-loadout-options`: list the weapons and mechs a map's drop loadout may use.
- `map-check-loadout`: check one drop_config document against the prepared cache.

Area handlers live in fixed sibling modules (such as `studio_bridge_mech.py`) loaded
by exact local path. Inputs stay read-only; Blender runs offline with scene
auto-execution disabled.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import platform
import sys
from pathlib import Path
from types import ModuleType
from typing import Any

BRIDGE_VERSION = "1"
MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2] if len(MOD_TOOLS_DIR.parents) > 2 else MOD_TOOLS_DIR
PACKS_TOOLS_DIR = REPO_ROOT / "tools" / "packs"
SITE_PACKAGES_DIR = REPO_ROOT / "site-packages"

MECH_AREA_MODULE = "studio_bridge_mech"
MECH_AREA_PATH = MOD_TOOLS_DIR / f"{MECH_AREA_MODULE}.py"
CAMPAIGN_AREA_MODULE = "studio_bridge_campaign"
CAMPAIGN_AREA_PATH = MOD_TOOLS_DIR / f"{CAMPAIGN_AREA_MODULE}.py"
MAP_AREA_MODULE = "studio_bridge_map"
MAP_AREA_PATH = MOD_TOOLS_DIR / f"{MAP_AREA_MODULE}.py"


def _configure_import_paths() -> None:
    """Put mod tools, pack tools and optional bundled site-packages on sys.path.

    Mod Studio runs Python with -I (isolated mode) and the installer ships an
    embeddable Python whose ._pth ignores PYTHONPATH. Adding these folders here lets
    the bridge import area dependencies, tools/packs modules and bundled Pillow
    without relying on environment variables.
    """
    candidates = [MOD_TOOLS_DIR, PACKS_TOOLS_DIR]
    if SITE_PACKAGES_DIR.is_dir():
        candidates.append(SITE_PACKAGES_DIR)
    for path in reversed(candidates):
        path_text = str(path)
        if path_text not in sys.path:
            sys.path.insert(0, path_text)


_configure_import_paths()


class _BridgeArgumentError(Exception):
    """Raised on CLI argument errors so main emits JSON instead of exiting silently."""


class _BridgeLoadError(Exception):
    """Raised when loading a sibling area module fails; emitted with context 'bridge'."""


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


def _is_same_file(first: str | Path, second: Path) -> bool:
    """Return True when both paths refer to the same existing file."""
    try:
        return os.path.samefile(first, second)
    except OSError:
        return False


def _load_area_module(module_name: str, module_path: Path) -> ModuleType:
    """Load one fixed sibling area module by exact path, never via sys.path search."""
    if not module_path.is_file():
        raise _BridgeLoadError(
            f"{module_name} import failed: missing local sibling {module_path.name}"
        )

    existing = sys.modules.get(module_name)
    existing_file = getattr(existing, "__file__", None) if existing is not None else None
    if (
        existing is not None
        and existing_file is not None
        and _is_same_file(existing_file, module_path)
    ):
        return existing

    spec = importlib.util.spec_from_file_location(module_name, module_path)
    if spec is None or spec.loader is None:
        raise _BridgeLoadError(
            f"{module_name} import failed: could not load {module_path.name}"
        )

    module = importlib.util.module_from_spec(spec)
    previous = sys.modules.get(module_name)
    sys.modules[module_name] = module
    try:
        spec.loader.exec_module(module)
    except (Exception, SystemExit) as error:
        if previous is None:
            sys.modules.pop(module_name, None)
        else:
            sys.modules[module_name] = previous
        message = str(error)
        if isinstance(error, ImportError) and "mech_model_converter" in message:
            raise _BridgeLoadError(message) from error
        raise _BridgeLoadError(
            f"{module_name} import failed: {type(error).__name__}: {error}"
        ) from error
    return module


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

    campaign_maps_parser = subparsers.add_parser(
        "campaign-maps", help="list installed map packs for campaign authoring"
    )
    campaign_maps_parser.add_argument("--runtime", type=Path, required=True)
    campaign_maps_parser.add_argument("--install", type=Path, required=True)
    campaign_maps_parser.add_argument("--pack-library", type=Path, required=True)

    campaign_validate_parser = subparsers.add_parser(
        "campaign-validate", help="validate a campaign project against installed map packs"
    )
    campaign_validate_parser.add_argument("--project", type=Path, required=True)
    campaign_validate_parser.add_argument("--runtime", type=Path, required=True)
    campaign_validate_parser.add_argument("--install", type=Path, required=True)
    campaign_validate_parser.add_argument("--pack-library", type=Path, required=True)

    campaign_build_parser = subparsers.add_parser(
        "campaign-build", help="compile and check a campaign pack from a campaign project"
    )
    campaign_build_parser.add_argument("--project", type=Path, required=True)
    campaign_build_parser.add_argument("--output", type=Path, required=True)
    campaign_build_parser.add_argument("--runtime", type=Path, required=True)
    campaign_build_parser.add_argument("--install", type=Path, required=True)
    campaign_build_parser.add_argument("--pack-library", type=Path, required=True)

    campaign_check_parser = subparsers.add_parser(
        "campaign-check", help="check a campaign pack against the runtime and map dependencies"
    )
    campaign_check_parser.add_argument("--pack", type=Path, required=True)
    campaign_check_parser.add_argument("--runtime", type=Path, required=True)
    campaign_check_parser.add_argument("--install", type=Path, required=True)
    campaign_check_parser.add_argument("--pack-library", type=Path, required=True)

    map_prepare_parser = subparsers.add_parser(
        "map-prepare", help="prepare immutable map caches for one base operation"
    )
    map_prepare_parser.add_argument("--base", required=True)
    map_prepare_parser.add_argument("--game-root", type=Path, required=True)
    map_prepare_parser.add_argument("--mech3ax-dir", type=Path, required=True)
    map_prepare_parser.add_argument("--cache-dir", type=Path, required=True)

    map_assets_parser = subparsers.add_parser(
        "map-extract-assets",
        help="extract preview terrain, object meshes and terrain textures for one base",
    )
    map_assets_parser.add_argument("--base", required=True)
    map_assets_parser.add_argument("--game-root", type=Path, required=True)
    map_assets_parser.add_argument("--mech3ax-dir", type=Path, required=True)
    map_assets_parser.add_argument("--cache-dir", type=Path, required=True)

    map_check_parser = subparsers.add_parser(
        "map-check-project", help="list what stops a map project's export"
    )
    map_check_parser.add_argument("--project", type=Path, required=True)

    map_terrain_parser = subparsers.add_parser(
        "map-check-terrain", help="try a map project's height changes on prepared ground"
    )
    map_terrain_parser.add_argument("--project", type=Path, required=True)
    map_terrain_parser.add_argument("--output", type=Path, required=True)
    map_terrain_parser.add_argument("--cache-dir", type=Path, required=True)

    map_lighting_parser = subparsers.add_parser(
        "map-describe-lighting", help="list the lighting fields, their limits and presets"
    )
    map_lighting_parser.add_argument("--base", required=True)

    map_build_parser = subparsers.add_parser(
        "map-build-pack", help="export a map project as an archive in an existing folder"
    )
    map_build_parser.add_argument("--project", type=Path, required=True)
    map_build_parser.add_argument("--output", type=Path, required=True)
    map_build_parser.add_argument("--game-root", type=Path, required=True)
    map_build_parser.add_argument("--mech3ax-dir", type=Path, required=True)
    map_build_parser.add_argument("--cache-dir", type=Path, required=True)
    map_build_parser.add_argument("--replace", action="store_true")
    map_build_parser.add_argument("--skip-unsupported", action="store_true")

    map_loadout_parser = subparsers.add_parser(
        "map-loadout-options",
        help="list the weapons and mechs a map's drop loadout may use, from the cache",
    )
    map_loadout_parser.add_argument("--game-root", type=Path, required=True)
    map_loadout_parser.add_argument("--mech3ax-dir", type=Path, required=True)
    map_loadout_parser.add_argument("--cache-dir", type=Path, required=True)

    map_check_loadout_parser = subparsers.add_parser(
        "map-check-loadout",
        help="check one drop_config document against the prepared global reader cache",
    )
    map_check_loadout_parser.add_argument("--drop-config", type=Path, required=True)
    map_check_loadout_parser.add_argument("--cache-dir", type=Path, required=True)
    return parser


def _emit(payload: dict[str, Any]) -> None:
    print(json.dumps(payload, allow_nan=False))


def main(arguments: list[str] | None = None) -> int:
    """Dispatch one bridge command and always emit a single JSON object on stdout."""
    try:
        args = build_parser().parse_args(arguments)
        if args.command == "version":
            _load_area_module(MECH_AREA_MODULE, MECH_AREA_PATH)
            payload = command_version()
        elif args.command == "inspect-source":
            mech = _load_area_module(MECH_AREA_MODULE, MECH_AREA_PATH)
            payload = mech.inspect_source(
                args.project,
                args.lod,
                args.geometry_out,
                blender=args.blender,
            )
        elif args.command == "convert":
            mech = _load_area_module(MECH_AREA_MODULE, MECH_AREA_PATH)
            payload = mech.convert_project(args.project, args.output, blender=args.blender)
        elif args.command == "build-pack":
            mech = _load_area_module(MECH_AREA_MODULE, MECH_AREA_PATH)
            payload = mech.build_pack(args.source, args.output, args.runtime, args.install)
        elif args.command == "check-pack":
            mech = _load_area_module(MECH_AREA_MODULE, MECH_AREA_PATH)
            payload = mech.check_pack(args.pack, args.runtime, args.install)
        elif args.command == "campaign-maps":
            campaign_area = _load_area_module(CAMPAIGN_AREA_MODULE, CAMPAIGN_AREA_PATH)
            payload = campaign_area.list_maps(args.runtime, args.install, args.pack_library)
        elif args.command == "campaign-validate":
            campaign_area = _load_area_module(CAMPAIGN_AREA_MODULE, CAMPAIGN_AREA_PATH)
            payload = campaign_area.validate(
                args.project, args.runtime, args.install, args.pack_library
            )
        elif args.command == "campaign-build":
            campaign_area = _load_area_module(CAMPAIGN_AREA_MODULE, CAMPAIGN_AREA_PATH)
            payload = campaign_area.build(
                args.project, args.output, args.runtime, args.install, args.pack_library
            )
        elif args.command == "campaign-check":
            campaign_area = _load_area_module(CAMPAIGN_AREA_MODULE, CAMPAIGN_AREA_PATH)
            payload = campaign_area.check(
                args.pack, args.runtime, args.install, args.pack_library
            )
        elif args.command == "map-prepare":
            map_area = _load_area_module(MAP_AREA_MODULE, MAP_AREA_PATH)
            payload = map_area.map_prepare(
                args.base,
                game_root=args.game_root,
                mech3ax_dir=args.mech3ax_dir,
                cache_dir=args.cache_dir,
            )
        elif args.command == "map-extract-assets":
            map_area = _load_area_module(MAP_AREA_MODULE, MAP_AREA_PATH)
            payload = map_area.map_extract_assets(
                args.base,
                game_root=args.game_root,
                mech3ax_dir=args.mech3ax_dir,
                cache_dir=args.cache_dir,
            )
        elif args.command == "map-check-project":
            map_area = _load_area_module(MAP_AREA_MODULE, MAP_AREA_PATH)
            payload = map_area.map_check_project(args.project)
        elif args.command == "map-check-terrain":
            map_area = _load_area_module(MAP_AREA_MODULE, MAP_AREA_PATH)
            payload = map_area.map_check_terrain(
                args.project, args.output, cache_dir=args.cache_dir
            )
        elif args.command == "map-describe-lighting":
            map_area = _load_area_module(MAP_AREA_MODULE, MAP_AREA_PATH)
            payload = map_area.map_describe_lighting(args.base)
        elif args.command == "map-build-pack":
            map_area = _load_area_module(MAP_AREA_MODULE, MAP_AREA_PATH)
            payload = map_area.map_build_pack(
                args.project,
                args.output,
                game_root=args.game_root,
                mech3ax_dir=args.mech3ax_dir,
                cache_dir=args.cache_dir,
                replace=args.replace,
                skip_unsupported=args.skip_unsupported,
            )
        elif args.command == "map-loadout-options":
            map_area = _load_area_module(MAP_AREA_MODULE, MAP_AREA_PATH)
            payload = map_area.map_loadout_options(
                game_root=args.game_root,
                mech3ax_dir=args.mech3ax_dir,
                cache_dir=args.cache_dir,
            )
        elif args.command == "map-check-loadout":
            map_area = _load_area_module(MAP_AREA_MODULE, MAP_AREA_PATH)
            payload = map_area.map_check_loadout(
                args.drop_config, cache_dir=args.cache_dir
            )
        else:
            raise _BridgeArgumentError(f"unknown command: {args.command}")
    except _BridgeArgumentError as error:
        _emit({"ok": False, "context": "arguments", "message": str(error)})
        return 1
    except _BridgeLoadError as error:
        _emit({"ok": False, "context": "bridge", "message": str(error)})
        return 1
    except Exception as error:
        context, message = split_error_message(str(error))
        _emit({"ok": False, "context": context, "message": message})
        return 1

    _emit(payload)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
