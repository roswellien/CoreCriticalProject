"""Build a schema-3 map pack that adds its own world from prepared base caches.

Original game installations and cached generations stay read-only. Validation,
cache verification, and in-memory scenery checks finish before locking or
writing anything beside the output archive. No settings are read by this module.
"""

from __future__ import annotations

import contextlib
import json
import os
import re
import shutil
import tempfile
from collections.abc import Mapping
from pathlib import Path
from typing import Any

import pack_builder

from . import (
    formats,
    map_briefing,
    map_cache,
    map_enemies,
    map_loadout,
    map_objectives,
    map_records,
    map_scenery,
)
from .exporter import compute_sha256
from .environment import EnvironmentConfig, encode_mw34env1, validate_environment

PACK_ID_PATTERN = re.compile(r"\A[a-z0-9][a-z0-9_-]{0,31}\Z")
VERSION_PATTERN = re.compile(
    r"\A(?:0|[1-9][0-9]{0,4})\.(?:0|[1-9][0-9]{0,4})\.(?:0|[1-9][0-9]{0,4})\Z"
)
MAX_TITLE_LENGTH = 80
MAX_AUTHOR_LENGTH = 80
MAX_DESCRIPTION_LENGTH = 2000
MAX_REPORTED_TERRAIN_ERRORS = 10
MAX_NAV_NAME_LENGTH = 32
TEMP_EXPORT_PREFIX = ".map-export-"


class MapExportError(Exception):
    """A '<context>: <message>' refusal for building a new-world map pack."""


def _has_control_or_line_break(text: str) -> bool:
    """Reject C0/DEL/C1 controls (including U+0085) and Unicode line/paragraph breaks.

    Python and mod.txt readers split lines on these code points, so allowing them
    in single-line values could inject extra mod.txt directives.
    """
    for character in text:
        codepoint = ord(character)
        if codepoint <= 0x1F or 0x7F <= codepoint <= 0x9F or codepoint in (0x2028, 0x2029):
            return True
    return False


def _refuse_links(path: Path, context: str) -> None:
    for candidate in (path, *path.parents):
        if pack_builder._is_link(candidate):
            raise MapExportError(f"{context}: Refusing linked path {candidate}.")


def _format_terrain_list(items: list[str]) -> str:
    shown = ", ".join(repr(item) for item in items[:MAX_REPORTED_TERRAIN_ERRORS])
    if len(items) > MAX_REPORTED_TERRAIN_ERRORS:
        extra = len(items) - MAX_REPORTED_TERRAIN_ERRORS
        return f"{shown} (and {extra} more; {len(items)} total)"
    return f"{shown} ({len(items)} total)"


def _validate_pack_id(raw_pack_id: Any) -> str:
    if not isinstance(raw_pack_id, str) or not PACK_ID_PATTERN.fullmatch(raw_pack_id):
        raise MapExportError(
            "pack_id: Must be 1-32 lowercase ASCII letters, digits, hyphens, or underscores "
            "starting with a letter or digit."
        )
    if raw_pack_id.lower() in pack_builder.STOCK_WORLDS:
        raise MapExportError(
            f"pack_id: {raw_pack_id!r} is a stock world name and cannot be used as a pack ID."
        )
    if pack_builder.check_pack.WINDOWS_DEVICE_NAME.match(raw_pack_id):
        raise MapExportError(
            f"pack_id: {raw_pack_id!r} is a reserved Windows device name."
        )
    if not pack_builder.check_pack.path_is_safe(raw_pack_id):
        raise MapExportError(f"pack_id: {raw_pack_id!r} is not a safe pack path component.")
    return raw_pack_id


def _validate_title(raw_title: Any) -> str:
    if not isinstance(raw_title, str):
        raise MapExportError("title: Pack title must be a string.")
    if _has_control_or_line_break(raw_title):
        raise MapExportError("title: Pack title must be a single line with no control characters.")
    title = raw_title.strip()
    if not title or len(title) > MAX_TITLE_LENGTH:
        raise MapExportError(
            f"title: Pack title must be 1-{MAX_TITLE_LENGTH} characters after trimming."
        )
    if any(character in title for character in "\\/:"):
        raise MapExportError("title: Pack title must not contain '\\', '/' or ':'.")
    if not pack_builder._display_safe_text(title):
        raise MapExportError("title: Pack title contains unsafe or path-like text.")
    return title


def _validate_author(raw_author: Any) -> str:
    if not isinstance(raw_author, str):
        raise MapExportError("author: Pack author must be a string.")
    if _has_control_or_line_break(raw_author):
        raise MapExportError("author: Pack author must be a single line with no control characters.")
    author = raw_author.strip()
    if len(author) > MAX_AUTHOR_LENGTH:
        raise MapExportError(f"author: Pack author must be at most {MAX_AUTHOR_LENGTH} characters.")
    if not pack_builder._display_safe_text(author):
        raise MapExportError("author: Pack author contains unsafe or path-like text.")
    return author


def _validate_version(raw_version: Any) -> str:
    if not isinstance(raw_version, str):
        raise MapExportError("version: Pack version must be a string.")
    if _has_control_or_line_break(raw_version):
        raise MapExportError(
            "version: Pack version must be a single line with no control characters."
        )
    if not VERSION_PATTERN.fullmatch(raw_version):
        raise MapExportError(
            "version: Pack version must be X.Y.Z with 1-5 digits per component and no leading "
            "zeros."
        )
    return raw_version


def _validate_description(raw_description: Any) -> str:
    if raw_description is None:
        return ""
    if not isinstance(raw_description, str):
        raise MapExportError("description: Pack description must be a string.")
    if _has_control_or_line_break(raw_description):
        raise MapExportError(
            "description: Pack description must not contain control or line-break characters."
        )
    description = raw_description.strip()
    if len(description) > MAX_DESCRIPTION_LENGTH:
        raise MapExportError(
            f"description: Pack description must be at most {MAX_DESCRIPTION_LENGTH} characters."
        )
    if not pack_builder._display_safe_text(description):
        raise MapExportError("description: Pack description contains unsafe or path-like text.")
    return description


def _nav_name_fault(name: Any) -> str | None:
    """Why the HUD can't show a nav point's name, or None."""
    if not isinstance(name, str) or not 1 <= len(name.strip()) <= MAX_NAV_NAME_LENGTH:
        return f"a nav point needs a name of 1-{MAX_NAV_NAME_LENGTH} characters"
    if any(not 0x20 <= ord(character) <= 0x7E for character in name.strip()):
        return "a nav point's name can only have plain letters, digits and signs"
    if name.strip().startswith("MSG_"):
        # The game reads such a name as the ID of one of its own texts.
        return "a nav point's name can't start with MSG_"
    return None


def point_problems(assets: list[Any]) -> list[tuple[Any, str]]:
    """Each start or nav point that can't be exported, with the reason. Needs no game files."""
    problems: list[tuple[Any, str]] = []
    starts = nav_points = 0
    for asset in assets:
        kind = getattr(asset, "asset_type", None)
        fault = None
        if kind == "spawn":
            if getattr(asset, "faction", "") != "player":
                fault = "a start position must have the faction player"
            else:
                starts += 1
                if starts > 1:
                    fault = "a map has one start position, and another object is it already"
        elif kind == "nav":
            nav_points += 1
            fault = _nav_name_fault(getattr(asset, "name", None))
            if nav_points > map_records.MAX_NAV_POINTS:
                fault = f"a map has room for {map_records.MAX_NAV_POINTS} nav points"
        if fault is not None:
            problems.append((asset, f"{map_scenery._asset_label(asset)}: {fault}."))
    return problems


def _validate_project_inputs(
    project: Any,
    out_path: Path,
    *,
    game_root: Path,
    cache_dir: Path,
    replace: bool,
) -> tuple[str, str, str, str, str, str, Path, Path]:
    """Run all project and path checks before acquiring any lock or reading caches."""
    pack_id = _validate_pack_id(getattr(project, "pack_id", None))
    title = _validate_title(getattr(project, "pack_title", None))
    author = _validate_author(getattr(project, "author", None))
    version = _validate_version(getattr(project, "version", None))
    description = _validate_description(getattr(project, "description", ""))

    base = getattr(project, "base_operation", None)
    if not isinstance(base, str) or base not in map_cache.BASE_WORLDS:
        allowed = ", ".join(sorted(map_cache.BASE_WORLDS))
        raise MapExportError(
            f"base: Unsupported base operation {base!r}; expected one of {allowed}."
        )

    # Ours (#1019): fail before cache reads or staging, even for fields only saved in the file.
    lighting = getattr(project, "lighting", None)
    if lighting is not None:
        if not isinstance(lighting, EnvironmentConfig):
            raise MapExportError("lighting: Expected an environment object or null.")
        try:
            validate_environment(lighting)
        except ValueError as error:
            # The message names its field as lighting.<name>; this prefix already says lighting.
            message = str(error).removeprefix("lighting.")
            raise MapExportError(f"lighting: {message}.") from error

    drop_config = getattr(project, "drop_config", None)
    if drop_config is not None:
        if not isinstance(drop_config, dict):
            raise MapExportError("drop_config: drop_config must be absent, null, or an object.")
        for problem in map_loadout.shape_problems(drop_config):
            raise MapExportError(problem)

    assets = getattr(project, "assets", None)
    if not isinstance(assets, list):
        raise MapExportError("object: Project assets must be a list.")

    base_templates = map_scenery.OBJECT_TEMPLATES.get(base)
    for asset in assets:
        asset_type = getattr(asset, "asset_type", None)
        label = map_scenery._asset_label(asset)
        if not isinstance(asset_type, str):
            raise MapExportError(f"object: {label}: asset_type must be a string.")
        for field_name in ("x", "y", "z", "yaw_deg"):
            raw_value = getattr(asset, field_name, 0.0 if field_name == "yaw_deg" else None)
            if map_scenery._as_finite_float(raw_value) is None:
                raise MapExportError(
                    f"object: {label}: {field_name} must be a finite number."
                )
        if asset_type.startswith("trig_"):
            continue
        if asset_type in ("spawn", "nav"):
            continue  # Records, not scenery: every base has them. Checked below.
        if asset_type.startswith("mech_"):
            continue  # An enemy mech: an aiv.zrd record, not scenery. Checked with the objectives.
        if not base_templates:
            raise MapExportError(
                f"object: {label}: base {base!r} does not support object placement."
            )
        if asset_type not in base_templates:
            raise MapExportError(
                f"object: {label}: unsupported object type {asset_type!r} for base {base!r}."
            )
    bad_points = point_problems(assets)
    if bad_points:
        raise MapExportError(f"object: {bad_points[0][1]}")

    # Ours (#1020): use the same refusals as the game-free project checker.
    objective_problems = map_objectives.check_objectives(project)
    if objective_problems:
        raise MapExportError("objectives: " + " ".join(objective_problems))

    terrain = getattr(project, "terrain", None)
    if terrain is None:
        raise MapExportError("terrain: Project is missing terrain settings.")
    for field_name in ("width", "depth", "height_scale", "water_level", "roughness"):
        value = getattr(terrain, field_name, None)
        if value is not None and map_scenery._as_finite_float(value) is None:
            raise MapExportError(f"terrain: {field_name} must be a finite number.")
    height_modifications = getattr(terrain, "height_modifications", None)
    if height_modifications is None:
        height_modifications = {}
    if not isinstance(height_modifications, Mapping):
        raise MapExportError("terrain: height_modifications must be a mapping.")
    malformed = [
        str(key)
        for key, value in height_modifications.items()
        if map_scenery._parse_height_request(key, value) is None
    ]
    if malformed:
        raise MapExportError(
            f"terrain: Malformed height modifications: {_format_terrain_list(malformed)}."
        )

    out_path = Path(out_path).absolute()
    cache_root = Path(cache_dir).absolute()
    install_root = Path(game_root).resolve()

    if not out_path.name.endswith(".mw3pack") or len(out_path.name) <= len(".mw3pack"):
        raise MapExportError(
            f"output: Output file name must end with '.mw3pack': {out_path.name}."
        )
    if pack_builder.check_pack.WINDOWS_DEVICE_NAME.match(out_path.name.split(".", 1)[0]):
        raise MapExportError(
            f"output: Output file name uses a reserved Windows device name: {out_path.name}."
        )
    _refuse_links(out_path, "output")
    _refuse_links(cache_root, "cache")

    if cache_root.exists() and not cache_root.is_dir():
        raise MapExportError(f"cache: Cache folder is not a directory: {cache_root}.")
    if cache_root.resolve().is_relative_to(install_root):
        raise MapExportError("cache: Cache folder must be outside the game install.")

    output_parent = out_path.parent
    if output_parent.exists() and not output_parent.is_dir():
        raise MapExportError(f"output: Output parent is not a directory: {output_parent}.")
    if out_path.resolve().is_relative_to(install_root) or output_parent.resolve().is_relative_to(
        install_root
    ):
        raise MapExportError("output: Output path must be outside the game install.")

    if out_path.exists():
        if out_path.is_dir():
            raise MapExportError(f"output: Output path is a directory: {out_path}.")
        if not replace:
            raise MapExportError(f"output: Output already exists: {out_path}.")

    return pack_id, title, author, version, description, base, out_path, cache_root


def generate_world_script(interp_document: Any, base: str, pack_id: str) -> bytes:
    """Rewrite a cached base world script for a new pack world, returning ASCII CRLF bytes.

    Each of `set DB <base>`, `source support\\%DB%.gw`, and `source support\\compile.gw`
    must appear exactly once (compared without case). The inlined compile block omits
    compile.gw's closing Quit so execution reaches GameZReadZBDFile; the base script's
    own closing Quit stays at the end.
    """
    if not isinstance(interp_document, list):
        raise MapExportError("script: Cached interp.json must be a JSON list.")

    target_name = f"{base}.gs".lower()
    matching_entries = [
        entry
        for entry in interp_document
        if isinstance(entry, dict)
        and isinstance(entry.get("name"), str)
        and entry["name"].lower() == target_name
    ]
    if len(matching_entries) != 1:
        raise MapExportError(
            f"script: Expected exactly one {base}.gs entry in interp.json, "
            f"found {len(matching_entries)}."
        )

    lines = matching_entries[0].get("lines")
    if not isinstance(lines, list) or not all(isinstance(line, str) for line in lines):
        raise MapExportError(f"script: {base}.gs entry in interp.json has invalid lines.")

    set_db_target = f"set db {base}".lower()
    gw_target = "source support\\%db%.gw"
    compile_target = "source support\\compile.gw"

    set_db_count = 0
    gw_count = 0
    compile_count = 0
    rewritten: list[str] = []

    for line in lines:
        normalized = line.strip().lower()
        if normalized == set_db_target:
            set_db_count += 1
            rewritten.append(f"set DB {pack_id}")
        elif normalized == gw_target:
            gw_count += 1
            rewritten.append(f"source support\\{base}.gw")
        elif normalized == compile_target:
            compile_count += 1
            # Inline compile.gw without its closing Quit, pointing animations at the
            # base world in the install so the pack does not ship stock anim.zbd.
            rewritten.extend(
                [
                    "ifdef USEZBD || COMPILE",
                    "set RTIME zbd",
                    f"set GAMEZ %RTIME%\\{pack_id}\\gamez.zbd",
                    f"AnimSetZBDFile %RTIME%\\{base}\\anim.zbd",
                    "SetTextureDirectory %RTIME%;%RTIME%\\%DB%",
                    "endif",
                ]
            )
        else:
            rewritten.append(line)

    if set_db_count != 1 or gw_count != 1 or compile_count != 1:
        raise MapExportError(
            f"script: {base}.gs must contain 'set DB {base}', 'source support\\%DB%.gw', and "
            f"'source support\\compile.gw' once each (found {set_db_count}, {gw_count}, "
            f"{compile_count})."
        )

    first_quit_index: int | None = None
    last_gamez_read_index: int | None = None
    for index, line in enumerate(rewritten):
        words = line.strip().split()
        if not words:
            continue
        command = words[0].lower()
        if command == "quit" and first_quit_index is None:
            first_quit_index = index
        if command == "gamezreadzbdfile" or "gamezreadzbdfile" in line.lower():
            last_gamez_read_index = index

    if (
        first_quit_index is not None
        and last_gamez_read_index is not None
        and first_quit_index < last_gamez_read_index
    ):
        raise MapExportError(
            "script: Generated script contains Quit before GameZReadZBDFile."
        )

    script_text = "\r\n".join(rewritten) + "\r\n"
    try:
        return script_text.encode("ascii")
    except UnicodeEncodeError as error:
        raise MapExportError(f"script: Generated script is not valid ASCII: {error}.") from error


def _render_mod_txt(
    *,
    pack_id: str,
    base: str,
    title: str,
    author: str,
    version: str,
    has_instant_action: bool,
) -> str:
    rows = [
        f"name={title}",
        f"version={version}",
        f"author={author}",
        "for=mw3 1.2",
        "kind=assets",
        f"world={pack_id}",
        f"world_base={pack_id} {base}",  # Ours (#1345): inherit without shipping stock banks.
    ]
    if has_instant_action:
        rows.append(f"ia_world={pack_id} {title}")
    return "\n".join(rows) + "\n"


def _copy_and_verify_install_archive(
    relative: str,
    source_hashes: dict[str, tuple[Path, str]],
    destination: Path,
) -> None:
    """Copy an unmodified base archive from the install and confirm its hash did not change."""
    source_path, expected_hash = source_hashes[relative]
    if pack_builder._is_link(source_path) or not source_path.is_file():
        raise MapExportError(
            f"source: Install archive {relative} is missing or linked during export."
        )
    shutil.copyfile(source_path, destination)
    actual_hash = compute_sha256(destination)
    if actual_hash != expected_hash:
        raise MapExportError(
            f"source: Install archive {relative} changed during export; run map-prepare."
        )


# Ours (#1363): animation files stay local until the builder selects a copied object's defs.
def _object_animation_data(
    generations: dict[str, Path], base: str
) -> tuple[list[dict], dict[str, Any], set[str]]:
    documents = {}
    names: set[str] = set()
    try:
        for path in sorted(generations[f"{base}_anim"].glob("*.json")):
            document = json.loads(path.read_text(encoding="utf-8"))
            documents[path.stem] = document
            names.add(path.stem)
            names.update(map_scenery.document_names(document))
        animation_metadata = documents["metadata"]
        definitions = [documents[key] for key in animation_metadata["anim_def_names"]]
        scripts = animation_metadata.get("script_names") or []
        for name, folder in generations.items():
            if "reader" not in name:
                continue
            for path in sorted(folder.rglob("*.json")):
                names.add(path.name.removesuffix(".json").removesuffix(".zrd"))
                names.update(map_scenery.document_names(
                    json.loads(path.read_text(encoding="utf-8")))
                )
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise MapExportError(f"object: Could not read cached animation or record names: {error}.")

    # Standalone defs cannot use indices into the base bank's private script table.
    pending = list(definitions)
    while pending:
        value = pending.pop()
        if isinstance(value, list):
            pending.extend(value)
        elif isinstance(value, dict):
            motion = value.get("ObjectMotionSiScript")
            if isinstance(motion, dict) and "index" in motion:
                index = motion.pop("index")
                if not map_scenery._is_int(index) or not 0 <= index < len(scripts):
                    raise MapExportError("object: Cached animation has an invalid script index.")
                motion["script"] = scripts[index]
            pending.extend(value.values())
    return definitions, documents, names


def _write_object_animations(records: list[dict], documents: dict, folder: Path) -> None:
    definitions = [definition for record in records for definition in record["definitions"]]
    if not definitions:
        return
    output = {map_scenery.animation_key(definition): definition for definition in definitions}
    pending: list[Any] = list(definitions)
    while pending:
        value = pending.pop()
        if isinstance(value, list):
            pending.extend(value)
        elif isinstance(value, dict):
            motion = value.get("ObjectMotionSiScript")
            if isinstance(motion, dict) and "script" in motion:
                name = motion["script"]
                if not isinstance(name, str) or not re.fullmatch(r"si-script-[A-Za-z0-9_-]+", name):
                    raise MapExportError("object: Cached animation has an unsafe script name.")
                if name not in documents:
                    raise MapExportError(f"object: Cached animation script {name!r} is missing.")
                output[name] = documents[name]
            pending.extend(value.values())
    folder.mkdir()
    for name, document in output.items():
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", name):
            raise MapExportError(f"object: Unsafe animation key {name!r}.")
        (folder / f"{name}.json").write_text(
            json.dumps(document, allow_nan=False), encoding="utf-8"
        )


def _load_reader_document(generation: Path, filename: str, context: str) -> Any:
    """Read one cached reader document, refusing unreadable or invalid JSON."""
    try:
        return json.loads((generation / filename).read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise MapExportError(f"{context}: Could not read cached {filename}: {error}.") from error


def _list_added_records(manifest_path: Path, names: list[str], archive: str) -> None:
    """Give each new record an entry in the archive's manifest: a record the manifest
    does not list is not packed."""
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        for name in names:
            map_records.add_manifest_entry(manifest, name)
    except (OSError, ValueError, map_records.RecordError) as error:
        raise MapExportError(
            f"reader: The cached manifest of {archive}.zbd can't be used: {error}."
        ) from error
    manifest_path.write_text(
        json.dumps(manifest, indent=2, allow_nan=False) + "\n", encoding="utf-8"
    )


def build_mw3pack(
    project: Any,
    out_path: Path,
    *,
    game_root: Path,
    mech3ax_dir: Path,
    cache_dir: Path,
    replace: bool = False,
) -> Path:
    """Export a map project as one schema-3 .mw3pack archive that adds its own world.

    Execution order:
    (1) Validate project fields, assets, terrain requests, and paths.
    (2) Acquire the cache folder lock.
    (3) Verify all required caches against the current install and check rezbd.exe.
    (4) Generate the world script and apply object, terrain and reader-record
        edits in memory.
    (5) Acquire the output folder lock (reusing the cache lock when both folders match).
    (6) Stage the pack beside the output, build with pack_builder, and publish atomically.
    """
    (
        pack_id,
        title,
        author,
        version,
        description,
        base,
        resolved_out,
        cache_root,
    ) = _validate_project_inputs(
        project,
        out_path,
        game_root=game_root,
        cache_dir=cache_dir,
        replace=replace,
    )

    definition = map_cache.BASE_WORLDS[base]
    output_folder = resolved_out.parent

    # (2) Take the cache lock before reading or checking cache generations.
    with map_cache.folder_lock(cache_root, "map export"):
        # (3) Verify every cache generation matches the current install and converter.
        generations, source_hashes = map_cache.check_map_caches_with_hashes(
            base,
            game_root=game_root,
            mech3ax_dir=mech3ax_dir,
            cache_dir=cache_root,
        )
        try:
            formats.converter_path("rezbd.exe", mech3ax_dir=mech3ax_dir)
        except OSError as error:
            raise MapExportError(f"converter: {error}.") from error

        # (4) Generate the build script and apply object/terrain edits in memory.
        interp_path = generations["interp"] / "interp.json"
        try:
            interp_document = json.loads(interp_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            raise MapExportError(f"script: Could not read cached interp.json: {error}.") from error
        script_bytes = generate_world_script(interp_document, base, pack_id)

        gamez_generation = generations[f"{base}_gamez"]
        try:
            nodes = json.loads((gamez_generation / "nodes.json").read_text(encoding="utf-8"))
            models = json.loads((gamez_generation / "models.json").read_text(encoding="utf-8"))
            materials = json.loads(
                (gamez_generation / "materials.json").read_text(encoding="utf-8")
            )
            metadata = json.loads((gamez_generation / "metadata.json").read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            raise MapExportError(f"gamez: Could not read cached GameZ JSON: {error}.") from error

        # Spawn and nav assets are records in the reader archives, not
        # scenery, so place_objects never sees them (it refuses them), and it
        # skips triggers itself; a placed enemy mech is an aiv.zrd record too,
        # so it stays out of this call as well.
        placeable_assets = [
            asset
            for asset in project.assets
            if getattr(asset, "asset_type", "") not in ("spawn", "nav")
            and not getattr(asset, "asset_type", "").startswith("mech_")
        ]
        definitions, animation_documents, reserved_names = _object_animation_data(generations, base)
        records = map_scenery.place_objects(
            nodes, placeable_assets, base, metadata=metadata, models=models,
            definitions=definitions, reserved_names=reserved_names,
        )

        height_modifications = getattr(project.terrain, "height_modifications", None) or {}
        terrain_result = map_scenery.apply_terrain_edits(nodes, models, height_modifications)
        if terrain_result.malformed:
            raise MapExportError(
                "terrain: Malformed height modifications: "
                f"{_format_terrain_list(terrain_result.malformed)}."
            )
        if terrain_result.unmatched:
            raise MapExportError(
                "terrain: Unmatched height modifications: "
                f"{_format_terrain_list(terrain_result.unmatched)}."
            )

        # The start and nav points stand on the edited ground. One Ground serves the whole
        # map, built after the edits above.
        water = map_scenery.water_material_indexes(materials)
        ground = map_scenery.Ground(nodes, models, water)
        start_position: list[float] | None = None
        start_yaw = 0.0
        nav_points: list[map_records.NavPoint] = []
        for asset in project.assets:
            if asset.asset_type not in ("spawn", "nav"):
                continue
            x, y, z, yaw = (
                map_scenery._as_finite_float(value)
                for value in (asset.x, asset.y, asset.z, asset.yaw_deg)
            )
            label = map_scenery._asset_label(asset)
            # The game lifts a mech it places onto a surface just above; a nav point stays.
            step = (
                map_scenery.MECH_GROUND_STEP
                if asset.asset_type == "spawn"
                else map_scenery.KEEP_SURFACE
            )
            height = ground.place(x, z, y, label, step)
            position = [x, height, z]
            if asset.asset_type == "spawn":
                start_position, start_yaw = position, yaw
            else:
                nav_points.append(map_records.NavPoint(asset.name.strip(), position))

        def load_record(archive: str, name: str) -> Any:
            # Ours (#1020): landmines are optional; a new field still needs a weapon.
            if name == "landmines.zrd":
                path = generations[f"{base}_{archive}"] / f"{name}.json"
                if not path.exists():
                    return [["weapon", ["LANDMINE"], "radius", [20.0]]]
            return _load_reader_document(generations[f"{base}_{archive}"], f"{name}.json", archive)

        # A free AI net number is one whose net_NN.zrd file the mission archive's
        # cache generation does not already hold.
        mission_generation = generations[f"{base}_readerm{definition.mission_number}"]
        taken_net_numbers = {
            int(match.group(1))
            for path in mission_generation.iterdir()
            if (match := re.fullmatch(r"net_(\d+)\.zrd\.json", path.name))
        }

        try:
            reader_edits = map_records.plan_edits(
                load_record,
                mission_number=definition.mission_number,
                has_instant_action=definition.has_instant_action,
                start=start_position,
                yaw=start_yaw,
                points=nav_points,
            )
            # Ours (#1020): goals and triggers share the copied start/nav documents.
            # Ours (#1020): the map's own enemies go in before the goals, so an
            # any_enemy goal counts the placed enemies, not the base mission's. The
            # ground step is the mech's own for an enemy's place and the nav
            # points' KEEP_SURFACE for a patrol's other nodes.
            reader_edits = map_enemies.plan_edits(
                project,
                load_record,
                mission_number=definition.mission_number,
                edits=reader_edits,
                nav_points=nav_points,
                taken_net_numbers=taken_net_numbers,
                ground=lambda point, label, step: ground.place(
                    point[0], point[2], point[1], label, step
                ),
            )
            reader_edits = map_objectives.plan_edits(
                project,
                load_record,
                mission_number=definition.mission_number,
                has_instant_action=definition.has_instant_action,
                objects=records,
                edits=reader_edits,
                reserved_names=reserved_names,
                ground=lambda point, label: ground.place(
                    point[0], point[2], point[1], label, map_scenery.KEEP_SURFACE
                ),
            )
        except map_records.RecordError as error:
            raise MapExportError(f"records: {error}.") from error

        # Ours (#1019): keep presence distinct from the default preset's numeric values.
        lighting_bytes = None
        if project.lighting is not None:
            cameras = [
                node.get("data", {}).get("Camera", {})
                for node in nodes if node.get("name") == "camera1"
            ]
            world_far = cameras[0].get("clip_far") if len(cameras) == 1 else None
            try:
                world_document = load_record("reader", "world.zrd")
                map_records.write_map_lighting(world_document, project.lighting, world_far)
                reader_edits.setdefault("reader", {})["world.zrd"] = world_document
                # The entry's label is not a lookup key: its folder owns this one profile.
                lighting_bytes = encode_mw34env1("map", project.lighting)
            except (map_records.RecordError, ValueError) as error:
                raise MapExportError(f"lighting: {error}.") from error

        # Ours (#1346): the map's own drop loadout, as a new player_loadout.zrd record
        # in the mission's and Instant Action's own reader archives (never the base
        # reader, and never a dfn: the pilot's own mech stays theirs). A key that is
        # absent keeps the stock value; a refusal stops the export.
        mission_archives = [f"readerm{definition.mission_number}"]
        if definition.has_instant_action:
            mission_archives.append("readeria1")
        drop_config = getattr(project, "drop_config", None) or {}
        try:
            loadout_record = map_loadout.compile_loadout(
                drop_config, generations["global_reader"]
            )
        except map_loadout.LoadoutError as error:
            raise MapExportError(str(error)) from error
        if loadout_record is not None:
            for archive in mission_archives:
                reader_edits.setdefault(archive, {})[map_loadout.RECORD_NAME] = [loadout_record]

        # Ours (#1020): the map's own briefing text, as a new map_briefing.zrd record in
        # the world's own reader archive (the briefing screen is built from that archive,
        # never from a mission archive's). Empty text writes no record, and the cached
        # briefing.zrd is read only when there is text to write (validation already ran).
        objectives = getattr(project, "objectives", None)
        briefing_text = objectives.get("briefing_text") if isinstance(objectives, dict) else None
        if isinstance(briefing_text, str) and briefing_text.strip():
            try:
                briefing_record = map_briefing.compile_briefing(
                    briefing_text,
                    _load_reader_document(
                        generations["global_reader"], "briefing.zrd.json", "global reader"
                    ),
                    base=base,
                    mission_number=definition.mission_number,
                    has_instant_action=definition.has_instant_action,
                )
            except map_briefing.BriefingError as error:
                raise MapExportError(str(error)) from error
            reader_edits.setdefault("reader", {})[map_briefing.RECORD_NAME] = [briefing_record]

        # (5) Lock the output folder, taking the lock only once when it is the cache folder.
        same_lock_folder = cache_root.resolve() == output_folder.resolve()
        output_lock = (
            contextlib.nullcontext()
            if same_lock_folder
            else map_cache.folder_lock(output_folder, "map export")
        )

        with output_lock:
            _refuse_links(resolved_out, "output")
            if resolved_out.exists():
                if resolved_out.is_dir():
                    raise MapExportError(f"output: Output path is a directory: {resolved_out}.")
                if not replace:
                    raise MapExportError(f"output: Output already exists: {resolved_out}.")

            # (6) The archive is written beside the output, so the final move is an atomic
            # same-drive rename. Everything else goes to the system's temporary folder: its deep
            # folders below a long project path would pass Windows' limit of 260 characters.
            with (
                tempfile.TemporaryDirectory(
                    prefix=TEMP_EXPORT_PREFIX, dir=output_folder
                ) as beside_output,
                tempfile.TemporaryDirectory(prefix="mw3map-") as temporary,
            ):
                temp_root = Path(temporary)
                gamez_work = temp_root / "gamez"
                pack_source = temp_root / "source"
                pack_out = Path(beside_output) / "built"
                pack_tmp = temp_root / "pack_tmp"
                pack_out.mkdir()
                pack_tmp.mkdir()

                mod_root = pack_source / "mod"
                world_dir = mod_root / "zbd" / pack_id
                world_dir.mkdir(parents=True)
                if lighting_bytes is not None:
                    (world_dir / "mission-lighting.bin").write_bytes(lighting_bytes)

                # Copy the cached GameZ generation before editing and repacking so the
                # immutable cache folder is never written to.
                shutil.copytree(gamez_generation, gamez_work)
                (gamez_work / "nodes.json").write_text(
                    json.dumps(nodes, allow_nan=False), encoding="utf-8"
                )
                (gamez_work / "models.json").write_text(
                    json.dumps(models, allow_nan=False), encoding="utf-8"
                )
                (gamez_work / "metadata.json").write_text(
                    json.dumps(metadata, allow_nan=False), encoding="utf-8"
                )
                _write_object_animations(records, animation_documents, world_dir / "anim")
                try:
                    formats.pack_gamez_zbd(
                        gamez_work, world_dir / "gamez.zbd", mech3ax_dir=mech3ax_dir
                    )
                except Exception as error:
                    raise MapExportError(f"gamez: Could not pack gamez.zbd: {error}.") from error

                # An archive with a changed record is packed from its cache. Every other one
                # is the install's own file, checked against the hash verified above.
                archives = ["reader", f"readerm{definition.mission_number}"]
                if definition.has_instant_action:
                    archives.append("readeria1")
                for archive in archives:
                    destination = world_dir / f"{archive}.zbd"
                    edits = reader_edits.get(archive)
                    if edits is None:
                        _copy_and_verify_install_archive(
                            f"zbd/{base}/{archive}.zbd", source_hashes, destination
                        )
                        continue
                    edited_reader = temp_root / "edited-readers" / archive
                    shutil.copytree(generations[f"{base}_{archive}"], edited_reader)
                    added = [
                        name for name in edits if not (edited_reader / f"{name}.json").is_file()
                    ]
                    for name, document in edits.items():
                        (edited_reader / f"{name}.json").write_text(
                            json.dumps(document, allow_nan=False), encoding="utf-8"
                        )
                    if added:
                        _list_added_records(edited_reader / "manifest.json", added, archive)
                    try:
                        formats.pack_reader_zbd(
                            edited_reader, destination, mech3ax_dir=mech3ax_dir
                        )
                    except Exception as error:
                        raise MapExportError(
                            f"reader: Could not pack {archive}.zbd: {error}."
                        ) from error

                (mod_root / f"{pack_id}.gs").write_bytes(script_bytes)
                (mod_root / "mod.txt").write_text(
                    _render_mod_txt(
                        pack_id=pack_id,
                        base=base,
                        title=title,
                        author=author,
                        version=version,
                        has_instant_action=definition.has_instant_action,
                    ),
                    encoding="utf-8",
                    newline="\n",
                )

                manifest = {
                    "schema_version": 3,
                    "game_id": "mw3",
                    "id": pack_id,
                    "name": title,
                    "version": version,
                    "author": author,
                    "description": description,
                    "gameplay": {"root": "mod"},
                }
                (pack_source / "pack.json").write_text(
                    json.dumps(manifest, indent=2, allow_nan=False) + "\n",
                    encoding="utf-8",
                    newline="\n",
                )

                try:
                    built_archive = pack_builder.build_pack(
                        pack_source, pack_out, temporary_dir=pack_tmp
                    )
                except (
                    pack_builder.PackBuildError,
                    pack_builder.OutputExistsError,
                    pack_builder.UnsafeSourceError,
                ) as error:
                    raise MapExportError(f"pack: {error}") from error

                _refuse_links(resolved_out, "output")
                if resolved_out.exists() and resolved_out.is_dir():
                    raise MapExportError(f"output: Output path is a directory: {resolved_out}.")

                try:
                    if replace:
                        os.replace(built_archive, resolved_out)
                    else:
                        pack_builder._rename_exclusive(built_archive, resolved_out)
                except FileExistsError as error:
                    raise MapExportError(f"output: Output already exists: {resolved_out}.") from error
                except OSError as error:
                    raise MapExportError(
                        f"output: Could not publish {resolved_out}: {error}."
                    ) from error

    return resolved_out
