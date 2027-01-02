"""Map preparation and asset-extraction handlers for games/mw3/mod-tools/studio_bridge.py.

Loaded directly by exact sibling path from studio_bridge.py when a map command runs.
This module has no CLI and never writes JSON to stdout or raises SystemExit on import;
studio_bridge.py owns argument parsing, dispatch and the single-JSON-object stdout
contract.
"""

from __future__ import annotations

import contextlib
import io
import json
from pathlib import Path
from typing import Any

from editor.core import (
    map_assets,
    map_cache,
    map_export,
    map_lighting,
    map_loadout,
    map_terrain_check,
)


def map_prepare(
    base: str,
    *,
    game_root: Path,
    mech3ax_dir: Path,
    cache_dir: Path,
) -> dict[str, Any]:
    """Prepare every immutable cache generation a build of `base` reads."""
    diagnostics = io.StringIO()
    with contextlib.redirect_stdout(diagnostics), contextlib.redirect_stderr(diagnostics):
        prepared = map_cache.prepare_map_caches(
            base,
            game_root=game_root,
            mech3ax_dir=mech3ax_dir,
            cache_dir=cache_dir,
        )
    return {
        "ok": True,
        "base": base,
        "caches": {name: str(Path(folder).absolute()) for name, folder in prepared.items()},
    }


def map_extract_assets(
    base: str,
    *,
    game_root: Path,
    mech3ax_dir: Path,
    cache_dir: Path,
) -> dict[str, Any]:
    """Extract welded terrain, object meshes, original parts, and terrain textures."""
    diagnostics = io.StringIO()
    with contextlib.redirect_stdout(diagnostics), contextlib.redirect_stderr(diagnostics):
        result = map_assets.extract_map_assets(
            base,
            game_root=game_root,
            mech3ax_dir=mech3ax_dir,
            cache_dir=cache_dir,
        )
    return {
        "ok": True,
        "base": base,
        "folder": str(Path(result["folder"]).absolute()),
        "terrain": str(Path(result["terrain"]).absolute()),
        "objects": str(Path(result["objects"]).absolute()),
        "scenery": str(Path(result["scenery"]).absolute()),
        "textures": str(Path(result["textures"]).absolute()),
        "missing_textures": list(result["missing_textures"]),
    }


def map_check_project(project: Path) -> dict[str, Any]:
    """List what stops a map project's export, without reading the game."""
    return {"ok": True, **map_export.check_project(project)}


def map_check_terrain(project: Path, output: Path, *, cache_dir: Path) -> dict[str, Any]:
    """Write the ground an export would have, and list the height changes it refuses."""
    return {
        "ok": True,
        **map_terrain_check.check_terrain(project, output, cache_dir=cache_dir),
    }


def map_describe_lighting(base: str) -> dict[str, Any]:
    """List what an editor needs to know about the lighting of a map on this base."""
    return {"ok": True, **map_lighting.describe_lighting(base)}


def map_loadout_options(
    *,
    game_root: Path,
    mech3ax_dir: Path,
    cache_dir: Path,
) -> dict[str, Any]:
    """What a map's drop loadout may use, from the prepared global reader cache."""
    # The cache was prepared from game_root with mech3ax_dir's converters; only the
    # cache is read here, so the options match what a build of it would accept.
    del game_root, mech3ax_dir
    generation = map_cache.current_generation(cache_dir, "global_reader")
    if generation is None:
        raise ValueError(
            "cache: no prepared global reader cache in the cache folder; run map-prepare first."
        )
    options = map_loadout.loadout_options(generation)
    # the Studio only lists the options; the weapons document stays on disk
    listed = {key: value for key, value in options.items() if not key.startswith("_")}
    return {"ok": True, "cache": str(generation), "options": listed}


def map_check_loadout(drop_config_file: Path, *, cache_dir: Path) -> dict[str, Any]:
    """Check one drop_config document against the prepared global reader cache."""
    # The same generation map-loadout-options reads, so a check weighs what a build accepts.
    generation = map_cache.current_generation(cache_dir, "global_reader")
    if generation is None:
        raise ValueError(
            "cache: no prepared global reader cache in the cache folder; run map-prepare first."
        )
    try:
        drop_config = json.loads(Path(drop_config_file).read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        message = f"drop-config: the drop config file could not be read: {error}"
        raise ValueError(message) from error
    check = map_loadout.check_loadout(drop_config, generation)
    return {
        "ok": True,
        "problems": check["problems"],
        "tons": check["tons"],
        "max_tons": check["max_tons"],
    }


def map_build_pack(
    project: Path,
    output: Path,
    *,
    game_root: Path,
    mech3ax_dir: Path,
    cache_dir: Path,
    replace: bool,
    skip_unsupported: bool,
) -> dict[str, Any]:
    """Export a map project as an archive in an existing folder."""
    diagnostics = io.StringIO()
    with contextlib.redirect_stdout(diagnostics), contextlib.redirect_stderr(diagnostics):
        result = map_export.build_project(
            project,
            output,
            game_root=game_root,
            mech3ax_dir=mech3ax_dir,
            cache_dir=cache_dir,
            replace=replace,
            skip_unsupported=skip_unsupported,
        )
    return {"ok": True, **result}
