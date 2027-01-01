"""A map's own enemy mechs: new records in the mission archive's aiv.zrd, with their nets.

An asset `mech_<name>` with faction `enemy` becomes one new aiv.zrd record of the
map's mission archive (readerm<n>; never readeria1, where Instant Action makes its
own waves). The record's shape is the game's own: "name" (kind (x y z) yaw team
tags...), where kind is the mech's AI net number and the mech itself comes from
the `p12` tag (runtime/mw3-re/src/mech3/zrdraiv.cpp, AivRecord::parse: p12's
first item goes through mech_index into AiParams +0xc4; mission-start.md
section 3 builds an AI mech from that index).

Validation needs only the project; compilation edits copies of cached documents.
"""

from __future__ import annotations

import copy
import math
from collections.abc import Callable, Collection
from typing import Any

from . import map_loadout, map_records, map_scenery

AI_STANCES = ("guard", "patrol", "ambush", "free_fire")
AI_RANGES = ("short", "medium", "long")
ENEMY_FACTION = "enemy"

# The game compiles AI nets 1..99 only (mission-start.md section 2, player.cpp
# 0x402170), and an AI mech whose net number has no compiled net is not made at
# all (mission-start.md section 4: "no mech net %d found ... the mech is not
# made"). Each placed enemy therefore needs its own free net number.
MAX_NET_NUMBER = 99

# Our limit, near the most vehicles a stock mission holds (22 in c4's first):
# at most this many placed enemies.
MAX_ENEMIES = 24

# Net files the game reads as version 106 compiled nets (docs/ai.md section 3
# and 9; zrdrainet.cpp NetHeader::parse accepts 105..108, and the mission start
# compiles a 106 file). A positioned node is `node_XX (12 (x y z) (links...))`.
NET_VERSION = 106
NET_NODE_KIND = 12

# The aiv `params` tag: item 1 is the sight range (AiParams +0x1c), item 2
# canleave (+0x3c), item 3 the attack range (+0x20) and item 4 the leash
# (+0x24), all used squared in Brain::frame and may_engage (zai_brain.cpp;
# docs/ai.md 17.1 and 17.3). The stock enemies see 500 to 2000 m and attack from
# 100 to 1000 m, so the engine's own defaults of 500/100 (zai_params.cpp
# kDefaults at +0x1c/+0x20) are too small for a map's enemies: short, medium
# and long below.
RANGE_PARAMS = {
    "short": (500.0, 300.0),
    "medium": (1000.0, 500.0),
    "long": (2000.0, 1000.0),
}
# params item 2 (canleave, +0x3c) says whether the pilot may break off its net
# to attack; at 0 it still fires, but never moves to fight (may_engage and
# must_break_off, docs/ai.md 17.3). Every stance gets 1.
CANLEAVE = 1
# The leash in metres (params item 4, +0x24), used only when p2's second item
# (+0xcc bit 0) is 1. The distances are our choice within the stock spread.
LEASH = {"guard": 150.0, "patrol": 250.0, "ambush": 0.0, "free_fire": 0.0}


def _label(asset: Any) -> str:
    return map_scenery._asset_label(asset)


def enemy_assets(project: Any) -> list[Any]:
    """The placed assets that want to be enemy mechs."""
    return [
        asset for asset in project.assets
        if getattr(asset, "asset_type", "").startswith("mech_")
    ]


def _trigger_action(asset: Any) -> str:
    # Kept beside map_objectives.trigger_action's mapping without importing it:
    # map_objectives calls this module's checks, so the import would circle.
    return getattr(asset, "trigger_action", "") or {
        "trig_evac": "evac_complete",
        "trig_minefield": "minefield_detonate",
        "trig_ambush": "spawn_ambush",
    }.get(asset.asset_type, "")


def record_names(aiv: Any, assets: list[Any]) -> list[str]:
    """The aiv.zrd record name of each asset in `assets`, in order.

    The names are `mapfoe_01`, `mapfoe_02`, ..., skipping the ones the archive
    already holds. The game splits a record name at its first "_" and a suffix
    starting with "mech" makes a vehicle AI-driven (mission-start.md section 9),
    so they start with "mapfoe" instead. They are generated, not taken from an
    asset_id: the Studio makes asset ids, and duplicate or empty ones must not
    mix two enemies up.
    """
    taken = set(_record_names(aiv))
    names: list[str] = []
    number = 0
    for _asset in assets:
        number += 1
        while f"mapfoe_{number:02d}" in taken:
            number += 1
        name = f"mapfoe_{number:02d}"
        taken.add(name)
        names.append(name)
    return names


def woken_by(trigger: Any, ambush: list[Any]) -> list[Any]:
    """The ambush mechs one spawn_ambush trigger wakes: those inside its radius,
    else the nearest one."""
    inside = [
        item for item in ambush
        if math.hypot(item.x - trigger.x, item.z - trigger.z) <= trigger.trigger_radius
    ]
    if inside:
        return inside
    return [min(ambush, key=lambda item: math.hypot(item.x - trigger.x, item.z - trigger.z))]


def check_enemies(project: Any) -> list[str]:
    """Why each placed enemy or spawn_ambush trigger is refused; reads no game files."""
    problems: list[str] = []
    enemies = enemy_assets(project)
    for asset in enemies:
        label = _label(asset)
        mech = asset.asset_type[len("mech_"):].strip().lower()
        if mech not in map_loadout.GAME_MECHS:
            problems.append(
                f"{label}: mech {asset.asset_type!r} is not one of the game's mechs "
                f"({', '.join(map_loadout.GAME_MECHS)})."
            )
            continue
        if getattr(asset, "faction", "") != ENEMY_FACTION:
            problems.append(
                f"{label}: faction {getattr(asset, 'faction', '')!r} is not supported; "
                "only enemy mechs can be placed."
            )
        for field_name, allowed in (
            ("ai_stance", AI_STANCES),
            ("ai_range", AI_RANGES),
        ):
            if getattr(asset, field_name, "") not in allowed:
                problems.append(
                    f"{label}: {field_name} {getattr(asset, field_name, '')!r} is not one of "
                    f"{', '.join(allowed)}."
                )
        # ai_skill and ai_retreat_health stay saved in the project only: no field
        # in the record is proven to hold them, so their values are not refused.
        for field_name in ("x", "y", "z", "yaw_deg"):
            if map_scenery._as_finite_float(getattr(asset, field_name, None)) is None:
                problems.append(f"{label}: {field_name} must be a finite number.")
        if getattr(asset, "ai_stance", "") == "patrol" and not any(
            item.asset_type == "nav" for item in project.assets
        ):
            problems.append(f"{label}: a patrol enemy needs nav points to walk.")
    if len(enemies) > MAX_ENEMIES:
        problems.append(
            f"enemies: at most {MAX_ENEMIES} enemy mechs can be placed; "
            f"this map has {len(enemies)}."
        )
    ambush = [asset for asset in enemies if getattr(asset, "ai_stance", "") == "ambush"]
    spawn_triggers = [
        asset for asset in project.assets
        if getattr(asset, "asset_type", "").startswith("trig_")
        and _trigger_action(asset) == "spawn_ambush"
    ]
    for asset in ambush:
        woken = any(
            any(item is asset for item in woken_by(trigger, ambush))
            for trigger in spawn_triggers
        )
        if not woken:
            problems.append(
                f"{_label(asset)}: an ambush enemy is woken by a spawn_ambush trigger, "
                "and no trigger wakes this one."
            )
    for asset in spawn_triggers:
        if not ambush:
            problems.append(
                f"{_label(asset)}: a spawn_ambush trigger wakes placed enemies, but the "
                "map places no ambush enemy (ai_stance ambush)."
            )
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


def _team_of(value: Any) -> int:
    # AivRecord::parse (zrdraiv.cpp): the team is item 4 when present, else
    # team_for_name: player 1, stealth 0, every other name 2.
    return value[3] if isinstance(value, list) and len(value) >= 4 else 2


def _record_names(aiv: Any) -> list[str]:
    record = map_records._record(aiv)
    return [name for name in record[::2] if isinstance(name, str)]


def _has_items(value: list, tag: str, count: int) -> bool:
    """Whether the record has the tag with at least `count` values."""
    items = _value(value[4:], tag)
    return isinstance(items, list) and len(items) >= count


def _team_two_mech_template(aiv: Any, mech: str) -> list:
    """A team 2 mech record of the base mission whose tags the new record copies.

    A mech is a record with a `p12` tag that is not the elemental (p12 names the
    mech, zrdraiv.cpp AivRecord::parse); a vehicle has none. Of those, one of the
    same mech is preferred, else the first.
    """
    record = map_records._record(aiv)
    first: list | None = None
    for name, value in zip(record[::2], record[1::2], strict=True):
        if name in ("player", "stealth") or not isinstance(value, list) or len(value) < 3:
            continue
        if _team_of(value) != 2:
            continue
        p12 = _value(value[4:], "p12")
        if not isinstance(p12, list) or not p12 or not isinstance(p12[0], str):
            continue
        if p12[0].strip().lower() == map_loadout.ELEMENTAL:
            continue
        # A few stock records leave out p2. The new record sets values in both lists, so it
        # needs the stock values around them.
        if not _has_items(value, "params", 9) or not _has_items(value, "p2", 8):
            continue
        if first is None:
            first = value
        if p12[0].strip().lower() == mech:
            return value
    if first is not None:
        return first
    raise map_records.RecordError(
        "the base mission has no team 2 mech record to copy its tags from"
    )


def _tags_without_vlist(value: list) -> list:
    """The record's tagged values as a name/value list, without the vlist pair.

    `value[4:]` is flat, so the pair leaves together: dropping only the name would
    leave every later tag read one place off. The vlist held the base mission's
    story orders.
    """
    tags: list[Any] = []
    for place in range(4, len(value) - 1, 2):
        if value[place] != "vlist":
            tags += [value[place], value[place + 1]]
    return tags


def _standing_net(net_number: int, position: list[float]) -> list:
    """A version-106 net of one positioned node with no links, as a standing
    mech's net in the stock files is: `["node_00", [12, [x, y, z], null]]`."""
    record: list[Any] = [
        "version", [NET_VERSION],
        "name", [f"net_{net_number:02d}"],
        "node_00", [NET_NODE_KIND, list(position), None],
    ]
    return [record]


def _patrol_net(net_number: int, places: list[list[float]]) -> list:
    """A version-106 net through the places and back, as one loop: with places
    A B C the nodes are A B C B, each linking to the next and the last to the
    first; with two places, A B."""
    nodes = places if len(places) == 2 else places + places[-2:0:-1]
    record: list[Any] = ["version", [NET_VERSION], "name", [f"net_{net_number:02d}"]]
    for number, position in enumerate(nodes):
        following = (number + 1) % len(nodes)
        record += [f"node_{number:02d}", [NET_NODE_KIND, list(position), [following]]]
    return [record]


def plan_edits(
    project: Any,
    load: Any,
    *,
    mission_number: int,
    ground: Callable[[list[float], str, float], float],
    edits: dict[str, dict[str, Any]],
    nav_points: list,
    taken_net_numbers: Collection[int],
) -> dict[str, dict[str, Any]]:
    """Add the placed enemies to the mission archive's aiv.zrd, with their nets.

    `ground(point, label, step)` is the ground height for a point, with the
    step to use (map_scenery.MECH_GROUND_STEP for a mech's own place,
    KEEP_SURFACE for a patrol's other nodes). `taken_net_numbers` are the net
    numbers whose net_NN.zrd file the mission archive already holds.

    Once a map places at least one enemy, the base mission's own enemy records
    (team 2) leave the aiv.zrd. With no enemy placed, nothing here runs and
    every archive stays the base's own file, byte for byte.
    """
    enemies = enemy_assets(project)
    if not enemies:
        return edits
    problems = check_enemies(project)
    if problems:
        raise map_records.RecordError(" ".join(problems))
    archive = f"readerm{mission_number}"
    result = copy.deepcopy(edits)
    changed = result.setdefault(archive, {})
    aiv = changed.get("aiv.zrd")
    if aiv is None:
        aiv = copy.deepcopy(load(archive, "aiv.zrd"))
        changed["aiv.zrd"] = aiv
    record = map_records._record(aiv)

    names = record_names(aiv, enemies)
    templates = [
        _team_two_mech_template(aiv, asset.asset_type[len("mech_"):].strip().lower())
        for asset in enemies
    ]
    kept: list[Any] = []
    for name, value in zip(record[::2], record[1::2], strict=True):
        if name not in ("player", "stealth") and isinstance(value, list) and _team_of(value) == 2:
            continue  # the base mission's own enemies leave the map's aiv.zrd
        kept += [name, value]
    record[:] = kept

    # A free net number is one whose net_NN.zrd file the archive does not hold.
    free_nets = [
        number for number in range(1, MAX_NET_NUMBER + 1) if number not in taken_net_numbers
    ]
    if len(enemies) > len(free_nets):
        raise map_records.RecordError(
            f"the mission archive has {len(free_nets)} free AI net numbers and the map places "
            f"{len(enemies)} enemies; each enemy mech needs its own net."
        )
    # The highest free numbers, far from the base mission's own.
    net_numbers = free_nets[::-1][: len(enemies)]
    for asset, name, template, net_number in zip(
        enemies, names, templates, net_numbers, strict=True
    ):
        mech = asset.asset_type[len("mech_"):].strip().lower()
        label = _label(asset)
        stance = asset.ai_stance
        # The game puts an AI mech on the ground with the same step as the
        # player's start.
        height = float(
            ground([float(asset.x), float(asset.y), float(asset.z)], label,
                   map_scenery.MECH_GROUND_STEP)
        )
        place = [float(asset.x), height, float(asset.z)]
        if stance == "patrol":
            if not nav_points:
                raise map_records.RecordError(f"{name}: a patrol enemy needs nav points")
            places = [place]
            for point in nav_points:
                nav_height = float(
                    ground(list(point.position), label, map_scenery.KEEP_SURFACE)
                )
                places.append([point.position[0], nav_height, point.position[2]])
            changed[f"net_{net_number:02d}.zrd"] = _patrol_net(net_number, places)
        else:
            changed[f"net_{net_number:02d}.zrd"] = _standing_net(net_number, place)

        # Copy the stock mech record's tags, then set what the game reads: the
        # net number, the place, the yaw, team 2 and the mech of p12.
        value = copy.deepcopy(template)
        value[0] = net_number
        value[1] = place
        value[2] = float(asset.yaw_deg)
        value[3] = 2
        tags = _tags_without_vlist(value)
        # The pilot name stays (a stock one, so it exists in the game's message
        # list), but its can_configure goes: the player must not refit this mech.
        pilot = _value(tags, "pilot")
        if isinstance(pilot, list) and pilot:
            pilot[:] = [pilot[0]]
        _put(tags, "p12", [mech, 0, 1 if stance == "ambush" else 0])
        p10 = _value(tags, "p10")
        if isinstance(p10, list) and len(p10) >= 2:
            # +0xbc picks one of this mech's own configurations; the template's
            # number would be another mech's.
            p10[1] = 0
        params = _value(tags, "params")
        # The list's first item is the count in the game's binary form, so the
        # reader's w(f, 1) is this list's item 0: item 1 sight, 2 canleave,
        # 3 attack, 4 the leash.
        sight, attack = RANGE_PARAMS[asset.ai_range]
        params[0] = sight  # +0x1c, the sight range
        params[1] = CANLEAVE  # +0x3c, canleave
        params[2] = attack  # +0x20, the attack range
        params[3] = LEASH[stance]  # +0x24, the leash in metres
        # p2's second item is +0xcc bit 0: the leash is used only when it is 1
        # (zrdraiv.cpp AivRecord::parse: set_bit(0xcc, 0, nz(f, 2)), ...).
        p2 = _value(tags, "p2")
        p2[1] = 1 if LEASH[stance] > 0.0 else 0
        value[4:] = tags
        record += [name, value]
    return result
