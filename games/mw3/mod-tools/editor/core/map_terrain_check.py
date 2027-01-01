"""Try a map project's height changes on the prepared ground of its base.

The builder splits polygons and adds corners where a height change would tear the ground, and it
refuses some changes. An editor that guessed at this would show ground the game doesn't have, so
it asks the builder's own code instead.
"""

from __future__ import annotations

import json
import os
import tempfile
from pathlib import Path
from typing import Any

from . import map_assets, map_cache, map_export, map_scenery

# A refusal names only the first thing that is wrong, so the rest is tried again without it.
# The limit keeps a badly damaged project from being tried for minutes.
MAX_REFUSALS = 25


def _apply_what_can_be(
    ground: dict[str, list[Any]], heights: dict[str, Any]
) -> tuple[list[dict[str, Any]], map_scenery.TerrainEditResult]:
    """Apply the height changes the builder accepts, and name each one it refuses."""
    remaining = dict(heights)
    refused: list[dict[str, Any]] = []
    while True:
        try:
            # A refusal leaves the ground as it was, so the next try starts clean.
            result = map_scenery.apply_terrain_edits(
                ground["nodes"], ground["models"], remaining
            )
            return refused, result
        except map_scenery.SceneryError as error:
            keys = [key for key in error.request_keys if key in remaining]
            if not keys:
                raise
            if len(refused) >= MAX_REFUSALS:
                # What was found is still worth showing, over the ground without any change.
                message = "More changes are refused. Put these points back to see the rest."
                refused.append({"message": message, "keys": []})
                remaining = {}
                continue
            refused.append({"message": str(error).split(": ", 1)[-1], "keys": sorted(keys)})
            for key in keys:
                del remaining[key]


def check_terrain(
    project_folder: Path, output_folder: Path, *, cache_dir: Path
) -> dict[str, Any]:
    """Write the ground an export would have to <output>/terrain.json, and list refusals."""
    document = map_export.read_project_document(project_folder)
    project = map_export._load_project(document)
    base = project.base_operation
    if base not in map_cache.BASE_WORLDS:
        raise ValueError(f"base: {base} has no ground that can be changed.")
    output_folder = Path(output_folder).absolute()
    if not output_folder.is_dir():
        raise ValueError(f"output: {output_folder} is not a folder.")
    ground = map_assets.read_prepared_ground(base, cache_dir)
    refused, result = _apply_what_can_be(ground, project.terrain.height_modifications or {})
    terrain, _ = map_assets._extract_terrain_with_textures(
        ground["nodes"], ground["models"], ground["materials"], ground["textures"]
    )
    path = output_folder / "terrain.json"
    # Written beside it first, so a reader never sees half a file.
    with tempfile.NamedTemporaryFile(
        "w", encoding="utf-8", dir=output_folder, suffix=".tmp", delete=False
    ) as stream:
        json.dump(terrain, stream, separators=(",", ":"))
    os.replace(stream.name, path)
    return {
        "base": base,
        "terrain": str(path),
        "changed_points": result.changed_vertices,
        "refused": refused,
        "unmatched": sorted(result.unmatched),
    }
