"""Ours (#1020): compile authored goals and triggers into the game's reader records.

Validation needs only the project. Compilation edits copies of cached documents, sharing the
start/nav edits so neither feature can overwrite the other one's aiv or objectives changes.
"""

from __future__ import annotations

import copy
import math
import unicodedata
from collections.abc import Callable
from typing import Any

from . import map_records, map_scenery

AUDIO_NAMES = {
    "betty_alarm": "mech_warning",
    "radio_clan_incoming": "Enemy_Male1_Engage1",
    "hq_roger": "affirmative",
    "dropship_inbound": "com_mech",
}
TRIGGER_ACTIONS = {"", "evac_complete", "sound_alarm", "radio_callout", "minefield_detonate"}
MAX_MINES = 120
# The HUD draws a message into a fixed 512-byte buffer whose end is not guaranteed a
# terminator, so authored text stays well inside it.
MAX_TEXT_CHARS = 255
# Scenery with no destruction animation of its own: nothing in a mission can watch it
# break, so a goal on it could never be met.
UNDESTROYABLE_OBJECTS = frozenset({"repair_station"})


def trigger_action(asset: Any) -> str:
    """Old projects left the action empty when the trigger type already described it."""
    return getattr(asset, "trigger_action", "") or {
        "trig_evac": "evac_complete",
        "trig_minefield": "minefield_detonate",
        "trig_ambush": "spawn_ambush",
    }.get(asset.asset_type, "")


def _text_fault(value: Any, *, empty: bool = False) -> str | None:
    if not isinstance(value, str) or (not empty and not value.strip()):
        return "needs text"
    # The stock HUD fonts and reader strings have no Unicode contract.
    if any(not 0x20 <= ord(character) <= 0x7E for character in value):
        return "needs one line of plain ASCII text"
    # The text is plain ASCII here, so its character count is its length in bytes.
    if len(value) > MAX_TEXT_CHARS:
        return f"needs at most {MAX_TEXT_CHARS} characters"
    return None


def _stored_text(text: str) -> str:
    """An authored line as the records hold it.

    The game finds a field by searching every string of a record, the texts included: a
    goal described as just "salvage" would be taken for that field. No field's name has a
    space, so an invisible one at the end keeps a one-word text apart.
    """
    return text if " " in text else text + " "


def _resolve_target(project: Any, target: Any) -> Any | None:
    if target == "any_enemy":
        return None
    if not isinstance(target, str) or not target:
        raise ValueError("needs a target")
    matches = [asset for asset in project.assets if asset.asset_id == target]
    if not matches and target.startswith("trig_"):
        matches = [asset for asset in project.assets if asset.asset_type == target]
    if len(matches) != 1:
        raise ValueError(f"target {target!r} must identify exactly one placed asset or trigger")
    asset = matches[0]
    kind = asset.asset_type
    if kind == "nav":
        points = [item for item in project.assets if item.asset_type == "nav"]
        number = next(index for index, point in enumerate(points) if point is asset)
        if number >= map_records.MAX_NAV_POINTS:
            raise ValueError(f"target {target!r} exceeds the ten nav points the game supports")
        return asset
    if kind.startswith("trig_"):
        return asset
    templates = map_scenery.OBJECT_TEMPLATES.get(project.base_operation, {})
    if kind not in templates:
        raise ValueError(
            f"target {target!r} is not a supported placed object, trigger or nav point"
        )
    if kind in UNDESTROYABLE_OBJECTS:
        raise ValueError(f"target {target!r} can't be destroyed, so it can't be a goal")
    return asset


def _goals(project: Any) -> tuple[list[tuple[str, dict]], list[str]]:
    """Include object goals only when a listed goal does not already target that object."""
    goals: list[tuple[str, dict]] = []
    problems: list[str] = []
    objectives = getattr(project, "objectives", {})
    if not isinstance(objectives, dict):
        return [], ["Objectives must be an object."]
    listed_targets: set[str] = set()
    for group in ("primary", "secondary"):
        entries = objectives.get(group, [])
        if not isinstance(entries, list):
            problems.append(f"Objectives {group} must be a list.")
            continue
        for number, goal in enumerate(entries, start=1):
            if not isinstance(goal, dict):
                problems.append(f"Objective {group} {number}: must be an object.")
                continue
            goals.append((f"{group} {number}", goal))
            if isinstance(goal.get("target"), str):
                listed_targets.add(goal["target"])
    for asset in project.assets:
        if (
            getattr(asset, "is_objective", False)
            and not asset.asset_type.startswith("trig_")
            and asset.asset_type not in ("nav", "spawn")
            and asset.asset_id not in listed_targets
        ):
            goals.append(("primary object", {
                "id": asset.asset_id,
                "desc": getattr(asset, "objective_desc", ""),
                "target": asset.asset_id,
            }))
    return goals, problems


def check_objectives(project: Any) -> list[str]:
    """Return one message per invalid goal, plus trigger errors; read no game files."""
    goals, problems = _goals(project)
    for group, goal in goals:
        label = goal.get("id") or goal.get("desc") or group
        try:
            fault = _text_fault(goal.get("desc"))
            if fault:
                raise ValueError(f"description {fault}")
            _resolve_target(project, goal.get("target"))
        except ValueError as error:
            problems.append(f"Objective {label!r}: {error}.")
    # The game counts a mission as won only through its primary goals.
    if goals and all(group.startswith("secondary") for group, _ in goals):
        problems.append("Objectives: a map needs a primary goal, or its mission can't be won.")
    objectives = getattr(project, "objectives", {})
    if isinstance(objectives, dict):
        if not isinstance(objectives.get("protect_field_bases", False), bool):
            problems.append("Objectives protect_field_bases: must be true or false.")
        if objectives.get("final"):
            problems.append("Objectives final: isn't read. List these goals as primary ones.")
        if objectives.get("fail"):
            problems.append(
                "Objectives fail: isn't read. The mission keeps its own failure conditions."
            )
    for asset in project.assets:
        if not getattr(asset, "is_objective", False):
            continue
        kind = asset.asset_type
        if kind.startswith("trig_") or kind in ("nav", "spawn"):
            described = {"spawn": "start position", "nav": "nav point"}.get(kind, "trigger")
            problems.append(
                f"{map_scenery._asset_label(asset)}: a {described} can't be a goal; "
                "only placed objects can."
            )
    for asset in project.assets:
        if not asset.asset_type.startswith("trig_"):
            continue
        faults = []
        matching_ids = sum(item.asset_id == asset.asset_id for item in project.assets)
        if not asset.asset_id or matching_ids != 1:
            faults.append("needs a unique, non-empty asset_id")
        radius = map_scenery._as_finite_float(getattr(asset, "trigger_radius", None))
        if radius is None or not 5.0 <= radius <= 500.0:
            faults.append("trigger_radius must be between 5 and 500 metres")
        for field in ("x", "y", "z"):
            if map_scenery._as_finite_float(getattr(asset, field, None)) is None:
                faults.append(f"{field} must be a finite number")
        action = trigger_action(asset)
        if action == "spawn_ambush":
            faults.append("spawn_ambush needs placed enemies, which are not supported yet")
        elif not isinstance(action, str) or action not in TRIGGER_ACTIONS:
            faults.append(f"unsupported trigger action {action!r}")
        audio = getattr(asset, "trigger_audio", "betty_alarm")
        if audio == "custom_file":
            faults.append("custom_file has no field holding an audio file")
        elif not isinstance(audio, str) or audio not in AUDIO_NAMES:
            # Only the alarm and callout actions emit a sound, but a value they would
            # silently drop is refused on every action, not just those two.
            faults.append(f"unsupported trigger_audio {audio!r}")
        fault = _text_fault(getattr(asset, "trigger_message", ""), empty=True)
        if fault:
            faults.append(f"trigger_message {fault}")
        if faults:
            problems.append(f"Trigger {map_scenery._asset_label(asset)}: {'; '.join(faults)}.")
    return problems


def _value(record: list, name: str, default: Any = None) -> Any:
    place = map_records._value_place(record, name)
    return default if place is None else record[place]


def _put(record: list, name: str, value: Any) -> None:
    place = map_records._value_place(record, name)
    if place is None:
        record.extend([name, value])
    else:
        record[place] = value


def _list_value(record: list, name: str) -> Any:
    """A record value, with null read as the empty list a converted archive writes for ()."""
    value = _value(record, name, [])
    return [] if value is None else value


def _region(asset: Any, name: str) -> list:
    centre = [float(asset.x), float(asset.y), float(asset.z)]
    corners = map_records._hull([
        [centre[0] + asset.trigger_radius * math.cos(number * math.tau / 16),
         centre[1], centre[2] + asset.trigger_radius * math.sin(number * math.tau / 16)]
        for number in range(16)
    ])
    document = [["version", [108], "name", [name]]]
    map_records._set_corners(document, corners)
    if len(corners) != 16 or not map_records._contains(corners, centre):
        raise map_records.RecordError(f"trigger {asset.asset_id!r} has a degenerate region")
    return document


def _refuse_start_inside_goal(
    project: Any,
    goals: list[tuple[str, dict]],
    aiv: Any,
    ground: Callable[[list[float], str], float],
) -> None:
    """Refuse a goal the player's start already meets: entering a trigger counts at once."""
    player = _value(map_records._record(aiv), "player")
    start = player[1] if isinstance(player, list) and len(player) > 1 else None
    if not isinstance(start, list) or len(start) < 3:
        return
    for _, goal in goals:
        asset = _resolve_target(project, goal["target"])
        if asset is None:
            continue
        if asset.asset_type.startswith("trig_"):
            if math.hypot(start[0] - asset.x, start[2] - asset.z) <= asset.trigger_radius:
                raise map_records.RecordError(
                    f"trigger {map_scenery._asset_label(asset)}: the player starts inside it, so its "
                    "goal is met at once. Move it away from the start or make it smaller"
                )
        elif asset.asset_type == "nav":
            # A nav goal counts as met within 50 m of the player in 3D, so a start that
            # close wins it at once. The nav point stands on the ground, not at its
            # authored height.
            point = [float(asset.x), float(asset.y), float(asset.z)]
            position = [point[0], float(ground(point, map_scenery._asset_label(asset))), point[2]]
            if math.dist(start[:3], position) < 50.0:
                raise map_records.RecordError(
                    f"nav point {map_scenery._asset_label(asset)}: the player starts within "
                    "50 metres of it, so its goal is met at once. Move it away from the start"
                )


def _mine_points(asset: Any) -> list[list[float]]:
    """Use 15 m rings, thinning large fields evenly to keep the original mine loop bounded."""
    points = [[float(asset.x), float(asset.y), float(asset.z)]]
    radius = 15.0
    while radius <= asset.trigger_radius:
        count = max(1, int(math.tau * radius / 15.0))
        for number in range(count):
            angle = number * math.tau / count
            points.append([asset.x + radius * math.cos(angle), float(asset.y),
                           asset.z + radius * math.sin(angle)])
        radius += 15.0
    if len(points) > MAX_MINES:
        points = [points[number * len(points) // MAX_MINES] for number in range(MAX_MINES)]
    return points


def _enemy_names(aiv: Any) -> list[str]:
    record = map_records._record(aiv)
    enemies = []
    for name, value in zip(record[::2], record[1::2], strict=True):
        if name in ("player", "stealth"):
            continue
        if not isinstance(value, list) or len(value) < 3:
            raise map_records.RecordError(f"aiv record {name!r} has no placement")
        # AivRecord::parse uses item 4 when present; otherwise team_for_name defaults to 2.
        team = value[3] if len(value) >= 4 else 2
        if team == 2:
            enemies.append(name)
    return enemies


def _condition(project: Any, goal: dict, aiv: Any, objects: dict, triggers: dict) -> list:
    description = ["desc", [_stored_text(goal["desc"])]]
    asset = _resolve_target(project, goal["target"])
    if asset is None:
        enemies = _enemy_names(aiv)
        if not enemies:
            raise map_records.RecordError(
                f"Objective {goal.get('id') or goal['desc']!r}: any_enemy has no team 2 records"
            )
        # destroy_entity counts metadata, then reads all remaining positional names.
        return ["destroy_entity", description + enemies]
    if asset.asset_type.startswith("trig_"):
        return ["valve_change", description + ["valve", [triggers[asset.asset_id]], "value", [1]]]
    if asset.asset_type == "nav":
        points = [item for item in project.assets if item.asset_type == "nav"]
        number = next(index for index, point in enumerate(points) if point is asset)
        return ["reach_area", description + [
            "nav", [map_records.NAV_AUXNAMES[number]], "radius", [50.0],
        ]]
    placed = objects.get(asset.asset_id)
    if placed is None:
        raise map_records.RecordError(f"Objective target {asset.asset_id!r} was not placed")
    if asset.asset_type.startswith("turret_"):
        return ["destroy_entity", description + [placed["name"]]]
    # The root stays active when its destruction animation hides the healthy subtree.
    # Without a copied destruction animation, or a healthy part for it to hide, nothing
    # in the mission could ever meet this goal.
    if not placed.get("definitions") or not placed.get("has_healthy_subnode"):
        raise map_records.RecordError(
            f"Objective target {asset.asset_id!r} can't be destroyed, so its goal can never be met"
        )
    return ["node_change", description + [
        "node", [placed["name"], "healthy"], "state", ["inactive"],
    ]]


def _valve_fail(group: Any, valves: set[str]) -> bool:
    """Keep a base failure group only when every condition watches a surviving valve."""
    if not isinstance(group, list) or not group or len(group) % 2:
        return False
    conditions = 0
    for kind, args in zip(group[::2], group[1::2], strict=True):
        if kind in ("desc", "sound", "visible", "silent"):
            continue
        if not isinstance(args, list) or len(args) % 2:
            return False
        if kind == "valve_change":
            watched = _value(args, "valve")
            if not isinstance(watched, list) or len(watched) != 1 or watched[0] not in valves:
                return False
        elif kind == "obj_list":
            if not _valve_fail(_value(args, "list"), valves):
                return False
        else:
            return False
        conditions += 1
    return conditions > 0


def _surviving_failures(group: Any, valves: set[str]) -> list:
    """The base's failure conditions that still work on the map.

    Any one of them loses the mission (read_objectives sets the group's goal_count to 1),
    so each is kept or dropped on its own, as the mission boundary next to a lost building.
    """
    if not isinstance(group, list) or len(group) % 2:
        return []
    kept: list = []
    has_condition = False
    for kind, args in zip(group[::2], group[1::2], strict=True):
        is_condition = kind not in ("desc", "sound", "visible", "silent")
        if is_condition and not _valve_fail([kind, args], valves):
            continue
        has_condition = has_condition or is_condition
        kept += [kind, args]
    return kept if has_condition else []


def _surviving_valves(aiv: Any, valves: Any) -> set[str]:
    """Player boundary watches can create valves that have no action record of their own."""
    records = map_records._record(valves)
    names = set(records[::2])
    for actions in records[1::2]:
        if not isinstance(actions, list):
            continue
        for tag in ("namelist", "update", "delayupdate"):
            value = _value(actions, tag, [])
            if isinstance(value, list):
                selected = value if tag == "namelist" else value[:1]
                names.update(name for name in selected if isinstance(name, str))
    for placement in map_records._record(aiv)[1::2]:
        if not isinstance(placement, list):
            continue
        watches = _value(placement[4:], "vlist", [])
        if not isinstance(watches, list):
            continue
        for watch in watches:
            if isinstance(watch, list) and len(watch) >= 16 and isinstance(watch[15], str):
                names.add(watch[15])
    return names


def plan_edits(
    project: Any,
    load: Callable[[str, str], Any],
    *,
    mission_number: int,
    has_instant_action: bool,
    objects: list[dict],
    edits: dict[str, dict[str, Any]],
    reserved_names: set[str],
    ground: Callable[[list[float], str], float],
) -> dict[str, dict[str, Any]]:
    """Return reader edits, preserving the input documents and any existing start/nav edits.

    The caller supplies a default landmines document when that optional base file is absent.
    Ground lookup uses the caller's edited terrain, never the game installation.
    """
    problems = check_objectives(project)
    if problems:
        raise map_records.RecordError(" ".join(problems))
    goals, _ = _goals(project)
    trigger_assets = [asset for asset in project.assets if asset.asset_type.startswith("trig_")]
    if not goals and not trigger_assets:
        return edits
    result = copy.deepcopy(edits)

    def document(archive: str, name: str) -> Any:
        changed = result.setdefault(archive, {})
        if name not in changed:
            changed[name] = copy.deepcopy(load(archive, name))
        return changed[name]

    # Archive entry lookup and Windows file names ignore case, so a reserved name that
    # differs only in case still collides with a generated one.
    names = {name.lower() for name in reserved_names}
    triggers: dict[str, str] = {}
    regions: dict[str, str] = {}
    for asset in trigger_assets:
        number = 1
        while f"map_trigger_{number}" in names or f"reg_map_trigger_{number}" in names:
            number += 1
        valve, region = f"map_trigger_{number}", f"reg_map_trigger_{number}"
        names.update((valve, region))
        triggers[asset.asset_id], regions[asset.asset_id] = valve, region

    archives = [f"readerm{mission_number}"]
    if has_instant_action:
        archives.append("readeria1")
    trigger_archives = archives if trigger_assets else []
    for archive in trigger_archives:
        aiv = map_records._record(document(archive, "aiv.zrd"))
        player = _value(aiv, "player")
        if not isinstance(player, list) or len(player) < 4:
            raise map_records.RecordError(f"{archive}.zbd: player has no placement")
        # The first four items are positional, followed by the tagged values.
        tags = player[4:]
        watches = _list_value(tags, "vlist")
        if not isinstance(watches, list):
            raise map_records.RecordError(f"{archive}.zbd: player's vlist is not a list")
        valves = map_records._record(document(archive, "valves.zrd"))
        for asset in trigger_assets:
            valve, region = triggers[asset.asset_id], regions[asset.asset_id]
            result[archive][f"{region}.zrd"] = _region(asset, region)
            # Item 1 holds 1; item 9 means inside, item 17 leaves outside disabled.
            watches.append([1, 0, 0.0, 0, 0, 0.0, 0, 0.0, 1, region,
                            0, 0.0, 0, 0.0, 1, valve, 0])
            actions: list = ["value", [0]]
            action = trigger_action(asset)
            if action in ("sound_alarm", "radio_callout"):
                actions += ["sound_once", [AUDIO_NAMES[asset.trigger_audio], 1]]
            if asset.trigger_message:
                actions += ["message", [_stored_text(asset.trigger_message), 1]]
            valves.extend([valve, actions])
        _put(tags, "vlist", watches)
        player[4:] = tags

    mine_assets = [asset for asset in trigger_assets
                   if asset.asset_type == "trig_minefield"
                   or trigger_action(asset) == "minefield_detonate"]
    if mine_assets:
        mines = map_records._record(document("reader", "landmines.zrd"))
        points = []
        for asset in mine_assets:
            for point in _mine_points(asset):
                point[1] = float(ground(point, map_scenery._asset_label(asset)))
                points.append(point)
        # Missions::setup always loads m<number>, including Instant Action's m1.
        block = f"m{mission_number}"
        existing = _list_value(mines, block)
        if not isinstance(existing, list):
            raise map_records.RecordError(f"landmines.zrd: {block} is not a list")
        _put(mines, block, existing + points)

    if goals:
        archive = f"readerm{mission_number}"
        aiv = result.get(archive, {}).get("aiv.zrd")
        if aiv is None:
            aiv = load(archive, "aiv.zrd")
        valves = result.get(archive, {}).get("valves.zrd")
        if valves is None:
            valves = load(archive, "valves.zrd")
        _refuse_start_inside_goal(project, goals, aiv, ground)
        available = _surviving_valves(aiv, valves)
        record = map_records._record(document("reader", "objectives.zrd"))
        block = f"m{mission_number}"
        previous = _list_value(record, block)
        if not isinstance(previous, list) or len(previous) % 2 != 0:
            raise map_records.RecordError(
                f"objectives.zrd: {block} is not a list of names and values"
            )
        primary: list = []
        secondary: list = []
        final: list = []
        objects_by_id = {placed["asset_id"]: placed for placed in objects}
        for group, goal in goals:
            asset = _resolve_target(project, goal["target"])
            if group.startswith("secondary"):
                destination = secondary
            elif asset is not None and trigger_action(asset) == "evac_complete":
                destination = final
            else:
                destination = primary
            destination.extend(_condition(project, goal, aiv, objects_by_id, triggers))
        if not primary:
            primary, final = final, []
        failure = _value(previous, "fail", [])
        replacement = ["primary", primary, "secondary", secondary, "final", final,
                       "fail", _surviving_failures(failure, available)]
        # The game itself adds a failure: every mobile field base in the world destroyed. They
        # come with the base world, so they count only on a map that asks for it.
        if not project.objectives.get("protect_field_bases", False):
            replacement += ["field_bases", ["off"]]
        # Preserve mission metadata outside the four groups, including any briefing references.
        for key, value in zip(previous[::2], previous[1::2], strict=True):
            if key not in ("primary", "secondary", "final", "fail"):
                replacement.extend([key, value])
        _put(record, block, replacement)
    return result


def _shown_title(title: str) -> str:
    """The title in the characters of the game's own fonts, or nothing if none are left."""
    plain = unicodedata.normalize("NFKD", title).encode("ascii", "ignore").decode("ascii")
    return " ".join(plain.split())


def put_title(
    title: str,
    load: Callable[[str, str], Any],
    *,
    mission_number: int,
    edits: dict[str, dict[str, Any]],
) -> dict[str, dict[str, Any]]:
    """Return the edits with the map's title heading its mission's objectives.

    Without a text of its own the objectives screen names the base's place in the campaign,
    such as "Operation 4, Mission 1", which would be wrong on any added map.
    """
    shown = _shown_title(title)
    if not shown:
        return edits
    result = copy.deepcopy(edits)
    changed = result.setdefault("reader", {})
    if "objectives.zrd" not in changed:
        changed["objectives.zrd"] = copy.deepcopy(load("reader", "objectives.zrd"))
    record = map_records._record(changed["objectives.zrd"])
    block = f"m{mission_number}"
    previous = _list_value(record, block)
    if not isinstance(previous, list) or len(previous) % 2 != 0:
        raise map_records.RecordError(
            f"objectives.zrd: {block} is not a list of names and values"
        )
    replacement: list = ["desc", [_stored_text(shown)]]
    for key, value in zip(previous[::2], previous[1::2], strict=True):
        if key != "desc":
            replacement.extend([key, value])
    _put(record, block, replacement)
    return result
