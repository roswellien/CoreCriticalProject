"""Check and export a saved map project.

`map_support.json` beside this file says which parts of a project reach the game. Mod Studio
shows its labels from the same file, so the list of problems here and the labels there agree.
The builder in map_world.py still makes the final decision on everything it is given.
"""

from __future__ import annotations

import copy
import json
import math
import os
import stat
from pathlib import Path
from typing import Any

from . import map_cache, map_loadout, map_objectives, map_scenery, map_world
from .environment import EnvironmentConfig
from .exporter import compute_sha256
from .map_pack import MapAsset, MapPackProject

SUPPORT_PATH = Path(__file__).resolve().with_name("map_support.json")
SUPPORT_SCHEMA = "mw3-map-support-v1"
MAP_FORMAT = "MW3_MAP_PACK_V1"
MAX_PROJECT_BYTES = 16 * 1024 * 1024
MAX_LISTED_PROBLEMS = 5

# What an object has when nobody set its combat fields. Only a changed value is worth a note.
COMBAT_DEFAULTS = {
    "health": 100,
    "ai_skill": "regular",
    "ai_stance": "guard",
    "ai_range": "medium",
    "ai_retreat_health": 15,
}

# What an editor calls an action that the game may not do yet.
TRIGGER_ACTION_TITLES = {"spawn_ambush": "starting an ambush"}

# The lighting fields behind each "lighting." row of the support table. Mod Studio groups its
# Atmosphere editor the same way.
LIGHTING_GROUPS = {
    "time_of_day": ("time_of_day", "preset_name"),
    "sun": (
        "azimuth",
        "elevation",
        "sun_color",
        "sun_strength",
        "ambient_color",
        "ambient_strength",
        "night_world_gain",
    ),
    "sky": (
        "sky_tint",
        "sky_brightness",
        "sky_glow_color",
        "sky_glow_strength",
        "sky_glow_focus",
        "sky_grade",
        "horizon_low",
        "horizon_high",
    ),
    "haze": ("haze_color",),
    "fog": ("fog_distance",),
    "rain": ("rain_intensity",),
    "weather": (
        # Ours (#1019): these profile fields have no renderer consumer.
        "shadows",
        "shadow_range",
        "shadow_bias",
        "shadow_darkness",
        "haze_scale",
        "wet_reflection",
        "has_lightning",
        "valley_fog_altitude",
        "valley_fog_density",
        "dust_intensity",
        "smog_intensity",
        "heat_shimmer",
        "volcanic_ash",
        "lava_glow",
    ),
}

TERRAIN_NUMBERS = ("width", "depth", "height_scale", "water_level", "roughness")


def load_support() -> dict[str, Any]:
    """Read the support table and check its states, because it is edited by hand."""
    table = json.loads(SUPPORT_PATH.read_text(encoding="utf-8"))
    if table.get("schema") != SUPPORT_SCHEMA:
        raise ValueError(f"support: {SUPPORT_PATH.name} has an unknown schema.")
    for name, field in table["fields"].items():
        if field.get("state") not in table["states"]:
            raise ValueError(f"support: {name} has an unknown state {field.get('state')!r}.")
    return table


def _reaches_game(table: dict[str, Any], field: str) -> bool:
    # Without a row, nothing has shown that the game uses the field.
    return table["fields"].get(field, {}).get("state") == "game"


def _unique_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"project: project.json has the field {key!r} twice.")
        result[key] = value
    return result


def _refuse_constant(text: str) -> float:
    raise ValueError(f"project: project.json has the value {text}, which is not a number.")


def _finite_float(text: str) -> float:
    number = float(text)
    if not math.isfinite(number):
        raise ValueError(f"project: project.json has the number {text}, which is too large.")
    return number


def _whole_number(text: str) -> int:
    # Python refuses to read very long integers, and no field can hold one as a float.
    try:
        number = int(text)
        float(number)
    except (ValueError, OverflowError) as error:
        raise ValueError(
            f"project: project.json has the number {text[:20]}..., which is too large."
        ) from error
    return number


def _read_regular_file(path: Path) -> bytes:
    """Read a bounded file through one handle, so it can't be swapped between two checks."""
    flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_BINARY", 0)
    try:
        # A device or pipe would block in open(), so the kind is also checked before it.
        if not path.is_file():
            raise ValueError(f"project: {path} was not found.")
        with os.fdopen(os.open(path, flags), "rb") as stream:
            if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
                raise ValueError(f"project: {path} is not a file.")
            raw = stream.read(MAX_PROJECT_BYTES + 1)
    except OSError as error:
        reason = error.strerror or error
        raise ValueError(f"project: project.json could not be read. {reason}") from error
    if len(raw) > MAX_PROJECT_BYTES:
        raise ValueError("project: project.json is larger than 16 MiB.")
    return raw


def _require_finite_fields(owner: dict[str, Any], names: tuple[str, ...], label: str) -> None:
    """Refuse a number the builder refuses. It reads text as a number too, such as "NaN"."""
    for name in names:
        if name in owner and map_scenery._as_finite_float(owner[name]) is None:
            raise ValueError(f"{label}: {name} must be a finite number.")


def read_project_document(project_folder: Path) -> dict[str, Any]:
    """Read project.json with the checks the pack checker uses for a manifest."""
    path = Path(project_folder).absolute() / "project.json"
    map_world._refuse_links(path, "project")
    raw = _read_regular_file(path)
    try:
        document = json.loads(
            raw.decode("utf-8-sig"),
            object_pairs_hook=_unique_keys,
            parse_constant=_refuse_constant,
            parse_float=_finite_float,
            parse_int=_whole_number,
        )
    except (json.JSONDecodeError, UnicodeDecodeError, RecursionError) as error:
        raise ValueError(f"project: project.json is not valid JSON: {error}") from error
    if not isinstance(document, dict) or document.get("format") != MAP_FORMAT:
        raise ValueError(f"project: project.json is not a map project ({MAP_FORMAT}).")
    for name, expected, described in (
        ("assets", list, "a list"),
        ("terrain", dict, "an object"),
        ("lighting", dict, "an object"),
        ("objectives", dict, "an object"),
    ):
        if name == "lighting" and document.get(name) is None:
            continue  # Ours (#1019): null keeps the base's own lighting.
        if name in document and not isinstance(document[name], expected):
            raise ValueError(f"project: {name} must be {described}.")
    drop_config = document.get("drop_config")
    if drop_config is not None and not isinstance(drop_config, dict):
        raise ValueError("project: drop_config must be an object or null.")
    if not isinstance(document.get("base_operation", ""), str):
        raise ValueError("project: base_operation must be text.")
    terrain = document.get("terrain", {})
    _require_finite_fields(terrain, TERRAIN_NUMBERS, "terrain")
    heights = terrain.get("height_modifications")
    if heights is not None and not isinstance(heights, dict):
        raise ValueError("terrain: height_modifications must be an object.")
    for key, height in (heights or {}).items():
        if map_scenery._parse_height_request(key, height) is None:
            raise ValueError(f"terrain: The height change {key!r} is not usable.")
    for number, asset in enumerate(document.get("assets", []), start=1):
        if not isinstance(asset, dict):
            raise ValueError(f"object: Object {number} must be an object.")
        for name in ("asset_id", "asset_type", "name"):
            if not isinstance(asset.get(name, ""), str):
                raise ValueError(f"object: Object {number}: {name} must be text.")
        _require_finite_fields(asset, ("x", "y", "z", "yaw_deg"), f"object: Object {number}")
    return document


def _load_project(document: dict[str, Any]) -> MapPackProject:
    try:
        return MapPackProject.from_dict(document)
    except (TypeError, ValueError, AttributeError, OverflowError) as error:
        message = f"project: project.json has a value that can't be used: {error}"
        raise ValueError(message) from error


def _problem(
    code: str, message: str, *, field: str, asset_id: str | None = None, skippable: bool = False
) -> dict[str, Any]:
    return {
        "code": code,
        "message": message,
        "field": field,
        "asset_id": asset_id,
        "skippable": skippable,
    }


def _details_problems(project: MapPackProject) -> list[dict[str, Any]]:
    problems = []
    for field, validate in (
        ("pack_id", map_world._validate_pack_id),
        ("pack_title", map_world._validate_title),
        ("author", map_world._validate_author),
        ("version", map_world._validate_version),
        ("description", map_world._validate_description),
    ):
        try:
            validate(getattr(project, field))
        except map_world.MapExportError as error:
            message = str(error).split(": ", 1)[1]
            problems.append(_problem("details", message, field=field))
    if project.base_operation not in map_cache.BASE_WORLDS:
        allowed = ", ".join(sorted(map_cache.BASE_WORLDS))
        problems.append(
            _problem(
                "base",
                f"A map can't use {project.base_operation!r} as its base yet. Choose {allowed}.",
                field="base_operation",
            )
        )
    return problems


def _split_objects(
    project: MapPackProject, table: dict[str, Any]
) -> tuple[list[MapAsset], list[dict[str, Any]]]:
    """The objects that can be exported, and one problem for each that can't."""
    kept: list[MapAsset] = []
    problems = []
    counts = table["objects"].get(project.base_operation, {})
    object_limit = table["object_limit"]
    placed: dict[str, int] = {}
    # By identity, because two objects can hold equal values.
    point_faults = {
        id(asset): message for asset, message in map_world.point_problems(project.assets)
    }
    for asset in project.assets:
        kind = asset.asset_type
        label = map_scenery._asset_label(asset)
        code = message = None
        if kind.startswith("trig_"):
            # Ours (#1020): triggers are reader records, not scenery templates. A known action
            # that the game can't do yet may be left out, like an object that it can't place.
            action = map_objectives.trigger_action(asset)
            row = table["fields"].get(f"triggers.{action}")
            if row is not None and row.get("state") != "game":
                code = "trigger_action"
                named = TRIGGER_ACTION_TITLES.get(action, f"the action {action!r}")
                message = f"{label}: {named} isn't used in game yet."
        elif kind.startswith("mech_") and _reaches_game(table, "enemies"):
            pass  # Ours (#1020): enemies are reader records too; check_enemies judges them.
        elif kind in ("spawn", "nav"):
            if not _reaches_game(table, kind):
                described = "start position" if kind == "spawn" else "nav point"
                code = kind
                message = f"{label}: a {described} isn't used in game yet."
            elif id(asset) in point_faults:
                code = kind
                message = point_faults[id(asset)]
        elif kind not in counts:
            code = "object_type"
            message = f"{label}: the game can't place {kind!r} on {project.base_operation} yet."
        else:
            limit = counts[kind]
            if limit is not None and placed.get(kind, 0) >= limit:
                code = "object_count"
                message = (
                    f"{label}: {project.base_operation} has room for {limit} {kind!r}, "
                    "and earlier objects use them all."
                )
            elif object_limit is not None and sum(placed.values()) >= object_limit:
                code = "object_count"
                message = f"{label}: a map has room for {object_limit} objects."
            else:
                # Only a kept object takes a place. One that is left out must not stop the next.
                placed[kind] = placed.get(kind, 0) + 1
        if code is None:
            kept.append(asset)
        else:
            problems.append(
                _problem(code, message, field="assets", asset_id=asset.asset_id, skippable=True)
            )
    return kept, problems


def _not_in_game(
    document: dict[str, Any], project: MapPackProject, table: dict[str, Any]
) -> list[dict[str, Any]]:
    """Name the parts this project uses that are saved but don't reach the game."""
    enemies = [item for item in project.assets if item.asset_type.startswith("mech_")]
    objects = [
        item for item in project.assets if not item.asset_type.startswith(("trig_", "mech_"))
    ]
    objectives = document.get("objectives", {})
    # Compared with the defaults, because 0 and false are choices too: midnight, or no shadows.
    default_lighting = EnvironmentConfig()
    lighting = project.lighting if document.get("lighting") else default_lighting
    drop_config = project.drop_config if isinstance(project.drop_config, dict) else {}
    used = {
        "objects.combat": any(
            getattr(item, name) != value
            for item in objects
            for name, value in COMBAT_DEFAULTS.items()
        ),
        # A placed mech has its chassis's own armour; the record holds no health.
        "enemies.health": any(item.health != COMBAT_DEFAULTS["health"] for item in enemies),
        "enemies.skill": any(item.ai_skill != COMBAT_DEFAULTS["ai_skill"] for item in enemies),
        "enemies.retreat": any(
            item.ai_retreat_health != COMBAT_DEFAULTS["ai_retreat_health"] for item in enemies
        ),
        "objects.objective": any(item.is_objective for item in objects + enemies),
        "triggers": any(item.asset_type.startswith("trig_") for item in project.assets),
        "objectives": bool(objectives.get("primary") or objectives.get("secondary")),
        "briefing": bool(objectives.get("briefing_text")),
        "music": bool(objectives.get("audio_track")),
        "drop_config.lance": bool(drop_config.get("lancemates")),
        "drop_config.drop_type": bool(drop_config.get("drop_type")),
        "drop_config.tonnage": drop_config.get("tonnage") is not None,
        **{
            f"lighting.{group}": any(
                getattr(lighting, name) != getattr(default_lighting, name) for name in names
            )
            for group, names in LIGHTING_GROUPS.items()
        },
        "textures": True,  # Every map has ground, so this always applies.
    }
    # Ours (#1020): an unknown action remains saved even when other triggers work.
    for asset in project.assets:
        if asset.asset_type.startswith("trig_"):
            action = map_objectives.trigger_action(asset)
            if isinstance(action, str) and action:
                used[f"triggers.{action}"] = True
    return [
        {"field": field, "issue": table["fields"].get(field, {}).get("issue")}
        for field, is_used in used.items()
        if is_used and not _reaches_game(table, field)
    ]


def _named_asset_id(message: str, project: MapPackProject) -> str | None:
    """The object that a problem starts with, when exactly one object has that name."""
    named = [
        asset.asset_id
        for asset in project.assets
        if message.removeprefix("Trigger ").startswith(f"{map_scenery._asset_label(asset)}: ")
    ]
    return named[0] if len(named) == 1 else None


def _left_out_goal_problems(
    project: MapPackProject, kept: list[MapAsset]
) -> list[dict[str, Any]]:
    """One problem per goal that depends on an object the export leaves out."""
    kept_assets = {id(asset) for asset in kept}
    left_out = [asset for asset in project.assets if id(asset) not in kept_assets]
    if not left_out:
        return []
    left_out_ids = {asset.asset_id for asset in left_out}
    goals: list[dict[str, Any]] = []
    objectives = getattr(project, "objectives", {})
    if isinstance(objectives, dict):
        for group in ("primary", "secondary"):
            entries = objectives.get(group, [])
            if isinstance(entries, list):
                goals.extend(entry for entry in entries if isinstance(entry, dict))
    problems = []
    for goal in goals:
        target = goal.get("target")
        if isinstance(target, str) and target in left_out_ids:
            label = goal.get("desc") or goal.get("id") or "goal"
            problems.append(_problem(
                "objectives",
                f"Goal {label!r}: its target is one of the objects left out of the map.",
                field="objectives",
            ))
    for asset in left_out:
        if getattr(asset, "is_objective", False):
            problems.append(_problem(
                "objectives",
                f"{map_scenery._asset_label(asset)}: its goal is left out with the object.",
                field="objectives",
            ))
    return problems


def _check(
    document: dict[str, Any], project: MapPackProject, *, for_export: bool = False
) -> tuple[dict[str, Any], list]:
    """The public summary, and the objects that can be exported."""
    table = load_support()
    kept, object_problems = _split_objects(project, table)
    problems = _details_problems(project) + object_problems
    if for_export:
        # With parts left out, a goal on a dropped object could never be met in game.
        problems.extend(_left_out_goal_problems(project, kept))
    # Ours (#1020): studio_bridge's map-check-project and the builder share these messages.
    # A trigger that can only be left out is already listed, and so is a nav point: a patrol
    # enemy without any usable nav point must fail here too, not in the middle of an export.
    with_usable_points = copy.copy(project)
    with_usable_points.assets = [
        asset for asset in project.assets
        if (not asset.asset_type.startswith("trig_") and asset.asset_type != "nav")
        or any(asset is item for item in kept)
    ]
    problems.extend(
        _problem(
            "objectives",
            message,
            field="objectives",
            asset_id=_named_asset_id(message, project),
        )
        for message in map_objectives.check_objectives(with_usable_points)
    )
    if project.drop_config:
        if not _reaches_game(table, "drop_config.player"):
            problems.append(
                _problem(
                    "drop_config",
                    "The drop loadout isn't used in game yet.",
                    field="drop_config",
                    skippable=True,
                )
            )
        for message in map_loadout.shape_problems(project.drop_config):
            problems.append(_problem("drop_config", message, field="drop_config"))
    definition = map_cache.BASE_WORLDS.get(project.base_operation)
    missions = (
        [{"world": project.pack_id, "number": definition.mission_number}] if definition else []
    )
    summary = {
        "pack_id": project.pack_id,
        "title": project.pack_title,
        "version": project.version,
        "world": project.pack_id,
        "missions": missions,
        "instant_action": bool(definition and definition.has_instant_action),
        "problems": problems,
        "not_in_game": _not_in_game(document, project, table),
    }
    return summary, kept


def check_project(project_folder: Path) -> dict[str, Any]:
    """List everything known to stop an export, without the game or any cache."""
    document = read_project_document(project_folder)
    return _check(document, _load_project(document))[0]


def build_project(
    project_folder: Path,
    output_folder: Path,
    *,
    game_root: Path,
    mech3ax_dir: Path,
    cache_dir: Path,
    replace: bool = False,
    skip_unsupported: bool = False,
) -> dict[str, Any]:
    """Export a project folder as <pack id>-<version>.mw3pack inside an existing folder."""
    document = read_project_document(project_folder)
    project = _load_project(document)
    summary, kept = _check(document, project, for_export=True)
    problems = summary.pop("problems")
    left_out = [item for item in problems if item["skippable"]]
    stopping = [item for item in problems if not item["skippable"] or not skip_unsupported]
    if stopping:
        listed = " ".join(item["message"] for item in stopping[:MAX_LISTED_PROBLEMS])
        more = len(stopping) - MAX_LISTED_PROBLEMS
        ending = f" And {more} more." if more > 0 else ""
        raise map_world.MapExportError(f"project: The map can't be exported. {listed}{ending}")
    output_folder = Path(output_folder).absolute()
    if not output_folder.is_dir():
        raise map_world.MapExportError(f"output: {output_folder} is not a folder.")

    # Build from a copy, so nothing the modder saved is changed by leaving parts out.
    exported = copy.copy(project)
    exported.assets = kept
    if any(item["code"] == "drop_config" for item in left_out):
        exported.drop_config = {}
    archive = map_world.build_mw3pack(
        exported,
        output_folder / f"{project.pack_id}-{project.version}.mw3pack",
        game_root=game_root,
        mech3ax_dir=mech3ax_dir,
        cache_dir=cache_dir,
        replace=replace,
    )
    return {
        **summary,
        "archive": str(archive),
        "sha256": compute_sha256(archive),
        "left_out": left_out,
    }
