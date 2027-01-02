"""Extract preview terrain, object meshes, original parts, and terrain textures into generations.

Uses map_cache's locking, pointer, and generation publication scheme under `<base>_assets`.
Original game installations stay read-only and no settings are read by this module.
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import tempfile
from collections import Counter
from pathlib import Path
from typing import Any, Callable

import pack_builder

from . import extract_assets_3d, formats, map_cache, map_original_parts, map_scenery
from .exporter import compute_sha256

ASSETS_EXTRACTOR_VERSION = "map-assets-7"


def _find_texture_archives(game_root: Path, base: str) -> tuple[Path, list[tuple[str, Path]]]:
    """Locate the base's gamez.zbd and any texture*.zbd / rtexture*.zbd archives beside it."""
    gamez_path = map_cache.find_install_file(game_root, f"zbd/{base}/gamez.zbd")
    base_dir = gamez_path.parent
    archives: list[tuple[str, Path]] = []
    try:
        children = list(base_dir.iterdir())
    except OSError as error:
        raise map_cache.CacheError(f"install: Cannot list {base_dir}: {error}.") from error

    for child in children:
        lower = child.name.casefold()
        if not lower.endswith(".zbd"):
            continue
        if not (lower.startswith("texture") or lower.startswith("rtexture")):
            continue
        if pack_builder._is_link(child):
            raise map_cache.CacheError(
                f"install: Refusing linked texture archive zbd/{base}/{child.name}."
            )
        if not child.is_file():
            raise map_cache.CacheError(
                f"install: Texture archive is not a regular file: zbd/{base}/{child.name}."
            )
        archives.append((f"zbd/{base}/{lower}", child))

    archives.sort(key=lambda item: item[0])
    return gamez_path, archives


def _polygon_texture_name(
    polygon: dict[str, Any], materials: list[Any], textures: list[Any]
) -> str | None:
    """Resolve a GameZ polygon's first material to its texture name, or None."""
    polygon_materials = polygon.get("materials") or []
    if not polygon_materials or not isinstance(polygon_materials[0], dict):
        return None
    material_index = polygon_materials[0].get("material_index", -1)
    if not isinstance(material_index, int) or not (0 <= material_index < len(materials)):
        return None
    material = materials[material_index]
    textured = material.get("Textured") if isinstance(material, dict) else None
    if not isinstance(textured, dict):
        return None
    texture_index = textured.get("texture_index", -1)
    if not isinstance(texture_index, int) or not (0 <= texture_index < len(textures)):
        return None
    texture_entry = textures[texture_index]
    if not isinstance(texture_entry, dict):
        return None
    name = texture_entry.get("name")
    return name if isinstance(name, str) and name.strip() else None


def _safe_texture_stem(raw_name: str) -> str | None:
    """Convert a GameZ texture name into a safe lowercase PNG filename stem."""
    cleaned = raw_name.strip().replace("\\", "/")
    if not cleaned:
        return None
    leaf = Path(cleaned).name
    stem = Path(leaf).stem.lower()
    if not stem or "/" in stem or "\\" in stem:
        return None
    if not pack_builder.check_pack.path_is_safe(f"{stem}.png"):
        return None
    return stem


def _terrain_placement(node: dict[str, Any]) -> list[list[float]]:
    """Return the matrix that moves a terrain node's model into the world."""
    translate = {"x": 0.0, "y": 0.0, "z": 0.0}
    rotate = {"x": 0.0, "y": 0.0, "z": 0.0}
    scale = {"x": 1.0, "y": 1.0, "z": 1.0}
    transform = node.get("data", {}).get("Object3d", {}).get("transform", {})
    if isinstance(transform, dict) and isinstance(transform.get("RotateTranslateScale"), dict):
        parts = transform["RotateTranslateScale"]
        translate = parts.get("translate") or translate
        rotate = parts.get("rotate") or rotate
        scale = parts.get("scale") or scale
    return extract_assets_3d.make_transform_matrix(translate, rotate, scale)


def _polygon_uvs(polygon: dict[str, Any], corner_count: int) -> list[list[float]] | None:
    """Texture coordinates for each corner of a polygon's first material, or None."""
    polygon_materials = polygon.get("materials") or []
    if not polygon_materials or not isinstance(polygon_materials[0], dict):
        return None
    coordinates = polygon_materials[0].get("uv_coords")
    if not isinstance(coordinates, list) or len(coordinates) != corner_count:
        return None
    return [[round(point["u"], 4), round(point["v"], 4)] for point in coordinates]


def _world_area(nodes: list[dict[str, Any]]) -> dict[str, float]:
    """The ground rectangle the game keeps scenery in, in world metres."""
    for node in nodes:
        world = node.get("data", {}).get("World") if isinstance(node, dict) else None
        if isinstance(world, dict):
            area = world["area"]
            return {
                "min_x": min(area["left"], area["right"]),
                "max_x": max(area["left"], area["right"]),
                "min_z": min(area["top"], area["bottom"]),
                "max_z": max(area["top"], area["bottom"]),
            }
    raise map_cache.CacheError("terrain: The base operation has no world area.")


def _node_heights_can_change(
    model_use_count: int, placement: list[list[float]]
) -> bool:
    """Whether map_scenery.apply_terrain_edits accepts height edits on this terrain node.

    It refuses a turned or scaled node, and a model that another node also shows.
    """
    only_moved = all(
        abs(placement[row][column] - (1.0 if row == column else 0.0))
        <= map_scenery.TRANSFORM_EPSILON
        for row in range(3)
        for column in range(3)
    )
    return model_use_count == 1 and only_moved


def _stacked_vertices(vertices: list[list[float]], places: list[list[float]]) -> set[int]:
    """Points with another point right above or below, as on a cliff or a bridge.

    A height change names only x and z, so it would move both to one height.
    """
    reach = map_scenery.TERRAIN_MATCH_TOLERANCE
    cells: dict[tuple[int, int], list[int]] = {}
    for index, (x, z) in enumerate(places):
        cells.setdefault((math.floor(x), math.floor(z)), []).append(index)
    stacked: set[int] = set()
    for index, (x, z) in enumerate(places):
        column, row = math.floor(x), math.floor(z)
        for other_column in range(column - 1, column + 2):
            for other_row in range(row - 1, row + 2):
                for other in cells.get((other_column, other_row), ()):
                    other_x, other_z = places[other]
                    same_place = abs(other_x - x) <= reach and abs(other_z - z) <= reach
                    if same_place and abs(vertices[other][1] - vertices[index][1]) > 0.15:
                        stacked.add(index)
    return stacked


def _extract_terrain_with_textures(
    nodes: list[dict[str, Any]],
    models: list[dict[str, Any]],
    materials: list[Any],
    textures: list[Any],
) -> tuple[dict[str, Any], dict[str, str]]:
    """Build welded terrain with per-face texture stems and the needed terrain textures map.

    `locked_vertices` lists the points an editor must leave alone: the map builder refuses to
    change their height, or a height change would also move ground above or below them.
    `vertex_places` holds each point's x and z as the game has them. Height changes name a point
    by these, because the rounded position of a vertex can be nearer to another point.

    Vertex welding and polygon triangulation match extract_assets_3d.extract_welded_terrain,
    which ignores a node's rotation and scale. Here they are applied.
    """
    all_verts: list[list[float]] = []
    all_faces: list[list[int]] = []
    face_textures: list[str | None] = []
    face_uvs: list[list[list[float]] | None] = []
    vertex_places: list[list[float]] = []
    locked_vertices: set[int] = set()
    vert_map: dict[tuple[float, float, float], int] = {}
    needed_textures: dict[str, str] = {}

    terrain_nodes = [
        node
        for node in nodes
        if isinstance(node, dict)
        and node.get("flags", {}).get("terrain")
        and isinstance(node.get("model_index"), int)
        and 0 <= node["model_index"] < len(models)
    ]

    model_use_counts = Counter(
        node.get("model_index") for node in nodes if isinstance(node, dict)
    )
    for node in terrain_nodes:
        model = models[node["model_index"]]
        # c4 turns some of its terrain nodes, so moving the vertices alone is not enough.
        placement = _terrain_placement(node)
        heights_can_change = _node_heights_can_change(
            model_use_counts[node["model_index"]], placement
        )

        local_to_global: list[int] = []
        for vertex in model.get("vertices", []):
            local = (vertex["x"], vertex["y"], vertex["z"], 1.0)
            exact = [
                sum(factor * value for factor, value in zip(row, local)) for row in placement[:3]
            ]
            gx, gy, gz = (round(value, 1) for value in exact)
            key = (gx, gy, gz)
            if key not in vert_map:
                vert_map[key] = len(all_verts)
                all_verts.append([gx, gy, gz])
                vertex_places.append([round(exact[0], 4), round(exact[2], 4)])
            local_to_global.append(vert_map[key])
            if not heights_can_change:
                locked_vertices.add(vert_map[key])

        for polygon in model.get("polygons", []):
            corners = polygon.get("vertex_indices", [])
            flags = polygon.get("flags") or {}
            is_strip = bool(flags.get("tri_strip", False))
            raw_texture = _polygon_texture_name(polygon, materials, textures)
            stem = _safe_texture_stem(raw_texture) if raw_texture is not None else None
            if stem is not None and raw_texture is not None:
                needed_textures.setdefault(stem, raw_texture)
            uvs = _polygon_uvs(polygon, len(corners))
            # Triangles of corner positions, not vertices, because texture coordinates belong
            # to the corners and a vertex can have different ones in each polygon.
            for triangle in extract_assets_3d.polygon_triangles(range(len(corners)), is_strip):
                all_faces.append([local_to_global[corners[position]] for position in triangle])
                face_textures.append(stem)
                face_uvs.append(None if uvs is None else [uvs[position] for position in triangle])

    locked_vertices |= _stacked_vertices(all_verts, vertex_places)
    terrain_document = {
        "vertices": all_verts,
        "vertex_places": vertex_places,
        "faces": all_faces,
        "face_textures": face_textures,
        "face_uvs": face_uvs,
        "locked_vertices": sorted(locked_vertices),
        "area": _world_area(nodes),
    }
    return terrain_document, needed_textures


def _extract_object_meshes(
    base: str, nodes: list[dict[str, Any]], models: list[dict[str, Any]],
    definitions: list[dict[str, Any]],
) -> dict[str, dict[str, Any]]:
    """Extract one preview mesh per verified object archetype for the base operation."""
    # Ours (#1363): previews and exports must choose the same surface template.
    base_templates = map_scenery.OBJECT_TEMPLATES.get(base, {})
    meshes: dict[str, dict[str, Any]] = {}
    for asset_type, family in base_templates.items():
        try:
            root_index = map_scenery._template_index(nodes, family, asset_type, definitions)
        except map_scenery.SceneryError as error:
            raise map_cache.CacheError(f"{base}_assets: {error}") from error
        meshes[asset_type] = extract_assets_3d.extract_gamez_node(
            nodes, models, root_index, split_ngons=True, as_placed=True
        )
    return meshes


def _hash_paths(paths: list[Path]) -> dict[Path, str]:
    hashes: dict[Path, str] = {}
    for path in sorted(set(paths)):
        if pack_builder._is_link(path) or not path.is_file():
            raise map_cache.CacheError(f"source: Missing or linked source {path}.")
        hashes[path] = compute_sha256(path)
    return hashes


def _assets_identity(
    base: str,
    *,
    gamez_identity: str,
    animation_identity: str,
    converter: Path,
    texture_archives: list[tuple[str, Path]],
    hashes: dict[Path, str],
) -> str:
    document = {
        "name": f"{base}_assets",
        "assets_version": ASSETS_EXTRACTOR_VERSION,
        "gamez_identity": gamez_identity,
        "animation_identity": animation_identity,
        "converter": ["unzbd.exe", hashes[converter]],
        "texture_archives": sorted((rel, hashes[path]) for rel, path in texture_archives),
    }
    encoded = json.dumps(document, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def _read_optional_json_list(path: Path) -> list[Any]:
    if not path.is_file():
        return []
    data = json.loads(path.read_text(encoding="utf-8"))
    return data if isinstance(data, list) else []


def read_prepared_ground(base: str, cache_dir: Path) -> dict[str, list[Any]]:
    """The nodes, models, materials and textures an earlier preparation read from the game.

    It takes no lock and checks no game file, so it is quick enough to run while someone edits.
    An export still checks that the prepared files match the game.
    """
    generation = map_cache.current_generation(Path(cache_dir).absolute(), f"{base}_gamez")
    if generation is None:
        raise map_cache.CacheError(f"cache: The map data of {base} has not been prepared yet.")
    return {
        name: _read_optional_json_list(generation / f"{name}.json")
        for name in ("nodes", "models", "materials", "textures")
    }


def _replace_damaged_generation(
    cache_root: Path, name: str, damaged: Path, fill: Callable[[Path], None]
) -> Path:
    """Publish over a generation that lost files, putting it back if publishing fails.

    Publishing reuses a folder that already has the identity, so the damaged one must be out
    of the way first. Its temporary home has the staging prefix, so publishing cleans it up.
    """
    retired_home = Path(
        tempfile.mkdtemp(prefix=map_cache.STAGING_PREFIX, dir=damaged.parent)
    )
    retired = retired_home / "damaged"
    try:
        os.rename(damaged, retired)
        return map_cache.publish_generation(cache_root, name, damaged.name, fill)
    except BaseException:
        if retired.exists() and not damaged.exists():
            os.rename(retired, damaged)
        map_cache._remove_owned_child(damaged.parent, retired_home)
        raise


def extract_map_assets(
    base: str,
    *,
    game_root: Path,
    mech3ax_dir: Path,
    cache_dir: Path,
) -> dict[str, Any]:
    """Lock the cache folder and extract preview terrain, objects, parts, and terrain textures."""
    cache_root = map_cache._validate_cache_root(cache_dir, game_root)
    if base not in map_cache.BASE_WORLDS:
        raise map_cache.CacheError(f"base: Unsupported base {base}.")
    with map_cache.folder_lock(cache_root, "map asset extraction"):
        return extract_map_assets_locked(
            base, game_root=game_root, mech3ax_dir=mech3ax_dir, cache_dir=cache_root
        )


def extract_map_assets_locked(
    base: str,
    *,
    game_root: Path,
    mech3ax_dir: Path,
    cache_dir: Path,
) -> dict[str, Any]:
    """Extract assets while the caller holds folder_lock on cache_dir.

    Besides terrain.json and objects.json this writes scenery.json: the parts the
    mission start shows that are not terrain, worked out by map_original_parts.
    """
    if base not in map_cache.BASE_WORLDS:
        raise map_cache.CacheError(f"base: Unsupported base {base}.")
    cache_root = map_cache._validate_cache_root(cache_dir, game_root)
    try:
        converter = formats.converter_path("unzbd.exe", mech3ax_dir=mech3ax_dir)
    except OSError as error:
        raise map_cache.CacheError(f"converter: {error}.") from error

    gamez_path, texture_archives = _find_texture_archives(game_root, base)
    animation_path = map_cache.find_install_file(game_root, f"zbd/{base}/anim.zbd")
    all_inputs = [converter, gamez_path, animation_path, *(path for _, path in texture_archives)]
    before = _hash_paths(all_inputs)

    animation_name = f"{base}_anim"
    animation_source = map_cache.CacheSource("anim", ((f"zbd/{base}/anim.zbd", animation_path),))
    animation_identity = map_cache._cache_identity(
        animation_name, animation_source, before, converter
    )
    animation_generation = map_cache.current_generation(cache_root, animation_name)
    if animation_generation is None or animation_generation.name != animation_identity:
        raise map_cache.CacheError(f"cache: map-prepare needed: {animation_name}.")
    map_cache._check_generation_tree(animation_generation)

    gamez_name = f"{base}_gamez"
    gamez_source = map_cache.CacheSource("gamez", ((f"zbd/{base}/gamez.zbd", gamez_path),))
    gamez_identity = map_cache._cache_identity(gamez_name, gamez_source, before, converter)

    cache_root.mkdir(parents=True, exist_ok=True)
    gamez_generation = map_cache.current_generation(cache_root, gamez_name)
    if gamez_generation is None or gamez_generation.name != gamez_identity:
        gamez_temp = Path(tempfile.mkdtemp(prefix=map_cache.STAGING_PREFIX, dir=cache_root))
        try:
            try:
                formats.unpack_gamez_zbd(gamez_path, gamez_temp, mech3ax_dir=mech3ax_dir)
            except Exception as error:
                raise map_cache.CacheError(
                    f"{gamez_name}: Extraction failed: {error}."
                ) from error
            after_gamez = _hash_paths([converter, gamez_path])
            if (
                after_gamez[converter] != before[converter]
                or after_gamez[gamez_path] != before[gamez_path]
            ):
                raise map_cache.CacheError(
                    "source: Source files changed during map asset extraction; retry it."
                )

            def fill_gamez(staging: Path, source_folder: Path = gamez_temp) -> None:
                for child in source_folder.iterdir():
                    os.replace(child, staging / child.name)

            gamez_generation = map_cache.publish_generation(
                cache_root, gamez_name, gamez_identity, fill_gamez
            )
        finally:
            try:
                map_cache._remove_owned_child(cache_root, gamez_temp)
            except (OSError, map_cache.CacheError):
                pass
    else:
        map_cache._check_generation_tree(gamez_generation)

    assets_name = f"{base}_assets"
    assets_identity = _assets_identity(
        base,
        gamez_identity=gamez_identity,
        animation_identity=animation_identity,
        converter=converter,
        texture_archives=texture_archives,
        hashes=before,
    )

    existing = map_cache.current_generation(cache_root, assets_name)
    damaged = None
    if existing is not None and existing.name == assets_identity:
        map_cache._check_generation_tree(existing)
        metadata_path = existing / "metadata.json"
        terrain_path = existing / "terrain.json"
        objects_path = existing / "objects.json"
        scenery_path = existing / "scenery.json"
        textures_dir = existing / "textures"
        if (
            metadata_path.is_file()
            and terrain_path.is_file()
            and objects_path.is_file()
            and scenery_path.is_file()
            and textures_dir.is_dir()
        ):
            try:
                metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
                missing = metadata.get("missing_textures")
                if isinstance(missing, list) and all(isinstance(item, str) for item in missing):
                    return {
                        "base": base,
                        "folder": existing,
                        "terrain": terrain_path,
                        "objects": objects_path,
                        "scenery": scenery_path,
                        "textures": textures_dir,
                        "missing_textures": missing,
                    }
            except (OSError, ValueError):
                pass
        damaged = existing

    temporary = Path(tempfile.mkdtemp(prefix=map_cache.STAGING_PREFIX, dir=cache_root))
    try:
        try:
            nodes = json.loads((gamez_generation / "nodes.json").read_text(encoding="utf-8"))
            models = json.loads((gamez_generation / "models.json").read_text(encoding="utf-8"))
            materials = _read_optional_json_list(gamez_generation / "materials.json")
            textures = _read_optional_json_list(gamez_generation / "textures.json")
            animation_metadata = json.loads(
                (animation_generation / "metadata.json").read_text(encoding="utf-8")
            )
            definitions = [
                json.loads((animation_generation / f"{key}.json").read_text(encoding="utf-8"))
                for key in animation_metadata["anim_def_names"]
            ]
        except (OSError, ValueError) as error:
            raise map_cache.CacheError(
                f"{assets_name}: Could not read GameZ JSON: {error}."
            ) from error

        terrain_document, needed_textures = _extract_terrain_with_textures(
            nodes, models, materials, textures
        )
        object_meshes = _extract_object_meshes(base, nodes, models, definitions)
        # The mission number comes from the base world's entry, so the parts the
        # game hides at mission start are the ones this base's mission hides.
        mission_number = map_cache.BASE_WORLDS[base].mission_number
        states = map_original_parts.starting_states(nodes, definitions, mission_number)
        scenery_document = map_original_parts.original_parts(nodes, models, materials, states)

        textures_staging = temporary / "textures"
        textures_staging.mkdir()
        remaining = dict(needed_textures)
        for relative, archive_path in texture_archives:
            if not remaining:
                break
            try:
                extracted = formats.extract_textures_subset(
                    archive_path, remaining, textures_staging, mech3ax_dir=mech3ax_dir
                )
            except Exception as error:
                raise map_cache.CacheError(
                    f"{assets_name}: Texture extraction failed for {relative}: {error}."
                ) from error
            for stem in extracted:
                remaining.pop(stem, None)

        missing_textures = sorted(remaining.keys())
        (temporary / "terrain.json").write_text(
            json.dumps(terrain_document, allow_nan=False), encoding="utf-8"
        )
        (temporary / "objects.json").write_text(
            json.dumps(object_meshes, allow_nan=False), encoding="utf-8"
        )
        (temporary / "scenery.json").write_text(
            json.dumps(scenery_document, allow_nan=False), encoding="utf-8"
        )
        (temporary / "metadata.json").write_text(
            json.dumps({"missing_textures": missing_textures}, allow_nan=False),
            encoding="utf-8",
        )

        after = _hash_paths(all_inputs)
        if after != before:
            raise map_cache.CacheError(
                "source: Source files changed during map asset extraction; retry it."
            )

        def fill_assets(staging: Path, source_folder: Path = temporary) -> None:
            for child in source_folder.iterdir():
                os.replace(child, staging / child.name)

        if damaged is None:
            generation = map_cache.publish_generation(
                cache_root, assets_name, assets_identity, fill_assets
            )
        else:
            generation = _replace_damaged_generation(
                cache_root, assets_name, damaged, fill_assets
            )
    finally:
        try:
            map_cache._remove_owned_child(cache_root, temporary)
        except (OSError, map_cache.CacheError):
            pass

    return {
        "base": base,
        "folder": generation,
        "terrain": generation / "terrain.json",
        "objects": generation / "objects.json",
        "scenery": generation / "scenery.json",
        "textures": generation / "textures",
        "missing_textures": missing_textures,
    }
