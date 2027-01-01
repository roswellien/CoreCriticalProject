"""Map preparation and asset-extraction handlers for games/mw3/mod-tools/studio_bridge.py.

Loaded directly by exact sibling path from studio_bridge.py when a map command runs.
This module has no CLI and never writes JSON to stdout or raises SystemExit on import;
studio_bridge.py owns argument parsing, dispatch and the single-JSON-object stdout
contract.
"""

from __future__ import annotations

import contextlib
import io
from pathlib import Path
from typing import Any

from editor.core import map_assets, map_cache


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
    """Extract welded terrain, object meshes, and terrain textures into a cache generation."""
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
        "textures": str(Path(result["textures"]).absolute()),
        "missing_textures": list(result["missing_textures"]),
    }
