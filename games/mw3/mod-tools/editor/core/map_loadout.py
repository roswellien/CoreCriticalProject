"""A map's own drop loadout: the `player_loadout.zrd` record of its mission archives.

The record is one flat record of names and values, as a dfn_<mech>.zrd holds its
loadouts, and its body starts as the mech's primary loadout of the cached
dfn_<mech>.zrd: an absent drop_config key keeps that stock value. The Studio gets
what it may offer from loadout_options, so it offers nothing the builder refuses.
The tables are copied from the runtime, so the builder's mass is Config::weight.
"""

from __future__ import annotations

import copy
import json
import math
from pathlib import Path
from typing import Any, Mapping

from .map_pack import PART_TO_GAME_PART

# Ours (#1346): the record's name in a mission's reader archive; the original never
# asks for it.
RECORD_NAME = "player_loadout.zrd"
RECORD_VERSION = 1

# The game's 19 mechs, roster order (mech_names.cpp 0x005e6078): name and tech at +0x30
# (1 Clan, 2 Inner Sphere). The Elemental (index 7) is not one a player can have.
MECH_ROSTER = tuple(
    (w.split(":")[0], int(w.split(":")[1])) for w in (
        "annihilator:2 avatar:2 blackhawk:1 bushwacker:2 cauldron:1 champion:2 daishi:1"
        " elemental:1 firefly:2 madcat:1 orion:2 owens:2 puma:1 shadowcat:1 strider:2"
        " sunder:2 supernova:1 thor:1 vulture:1"
    ).split()
)
ELEMENTAL = "elemental"
GAME_MECHS = tuple(name for name, _ in MECH_ROSTER if name != ELEMENTAL)
MECH_TECH = dict(MECH_ROSTER)
MECH_ROSTER_INDEX = {name: i for i, (name, _) in enumerate(MECH_ROSTER)}
CLAN, SPHERE, ANY_TECH = 1, 2, 3
MADCAT_ROSTER = 9  # the Mad Cat weighs half a ton less (Config::weight, 0x00425300)

# The game's 38 weapons, index order (mech_names.cpp 0x005e64f0); names match any case.
# TAG is equipment, not a weapon a mech mounts.
WEAPON_NAMES = (
    "AC2 AC5 AC10 AC20 ERLaser_Small ERLaser_Medium ERLaser_Large ERPPC Flamer GaussRifle"
    " Laser_Small Laser_Medium Laser_Large LB2XAC LB5XAC LB10XAC LB20XAC LRM5 LRM10 LRM15"
    " LRM20 MGUN NARC PulseLaser_Small PulseLaser_Medium PulseLaser_Large SRM2 SRM4 SRM6"
    " StreakSRM2 StreakSRM4 StreakSRM6 TAG UltraAC2 UltraAC5 UltraAC10 UltraAC20 PPC"
).split()
WEAPON_ID_OF_UPPER = {name.upper(): name for name in WEAPON_NAMES}
NON_MOUNTABLE_WEAPONS = frozenset({"TAG"})
# The plain PPC (index 37) is a live weapon only when the game's small-fixes option
# is on (live_weapon in mech_names.cpp), so a map is not offered it and cannot mount
# it; a stock loadout that already has one is still read.
OPTION_ONLY_WEAPONS = frozenset({"PPC"})
MAX_WEAPONS = 16  # the MechLab's limit, and the room of WeaponManager
WEAPON_GROUPS = 5
SINK_IN_ENGINE = 10  # the engine always has 10 heat sinks

# The techs each weapon comes in, as weapon_has_tech reads them (mech_names.cpp
# 0x00484940): 1 Clan, 2 Inner Sphere, 3 both, 0 none. A weapon whose row does not
# have the mech's tech is refused when the loadout is checked.
WEAPON_TECH = {
    name: tech
    for name, tech in zip(WEAPON_NAMES, (
        2, 2, 2, 2, 1, 1, 3, 3, 3, 3, 2, 2, 2, 1, 1, 3, 1, 3, 3,
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 1, 1, 0, 1, 3, 1, 1, 2,
    ))
}

# The name the Studio shows for each weapon, one per weapon, so that no name stands
# for two different weapons.
WEAPON_DISPLAY_NAMES = {
    "AC2": "AC/2", "AC5": "AC/5", "AC10": "AC/10", "AC20": "AC/20",
    "ERLaser_Small": "ER Small Laser", "ERLaser_Medium": "ER Medium Laser",
    "ERLaser_Large": "ER Large Laser", "ERPPC": "ER PPC",
    "Flamer": "Flamer", "GaussRifle": "Gauss Rifle",
    "Laser_Small": "Small Laser", "Laser_Medium": "Medium Laser",
    "Laser_Large": "Large Laser",
    "LB2XAC": "LB 2-X AC", "LB5XAC": "LB 5-X AC", "LB10XAC": "LB 10-X AC",
    "LB20XAC": "LB 20-X AC",
    "LRM5": "LRM-5", "LRM10": "LRM-10", "LRM15": "LRM-15", "LRM20": "LRM-20",
    "MGUN": "Machine Gun", "NARC": "NARC",
    "PulseLaser_Small": "Small Pulse Laser", "PulseLaser_Medium": "Medium Pulse Laser",
    "PulseLaser_Large": "Large Pulse Laser",
    "SRM2": "SRM-2", "SRM4": "SRM-4", "SRM6": "SRM-6",
    "StreakSRM2": "Streak SRM-2", "StreakSRM4": "Streak SRM-4",
    "StreakSRM6": "Streak SRM-6",
    "TAG": "TAG",
    "UltraAC2": "Ultra AC/2", "UltraAC5": "Ultra AC/5", "UltraAC10": "Ultra AC/10",
    "UltraAC20": "Ultra AC/20", "PPC": "PPC",
}

# Lowercase names a saved map may already use for a weapon. Where an old name meant
# the other tech's weapon, the old one comes first and the mech's tech picks the
# first it can carry: "large laser" is the ER laser on a Clan mech and the plain one
# on an Inner Sphere mech.
_LEGACY_WEAPON_ALIASES: dict[str, tuple[str, ...]] = {
    "ppc": ("ERPPC", "PPC"),
    "er ppc": ("ERPPC",), "clan er ppc": ("ERPPC",), "erppc": ("ERPPC",),
    "large laser": ("ERLaser_Large", "Laser_Large"),
    "medium laser": ("ERLaser_Medium", "Laser_Medium"),
    "small laser": ("ERLaser_Small", "Laser_Small"),
    "er large laser": ("ERLaser_Large",), "er medium laser": ("ERLaser_Medium",),
    "er small laser": ("ERLaser_Small",),
    "srm-6": ("StreakSRM6", "SRM6"), "srm6": ("StreakSRM6", "SRM6"),
    "streak srm-6": ("StreakSRM6",),
    "srm-4": ("SRM4",), "srm4": ("SRM4",), "streak srm-4": ("StreakSRM4",),
    "srm-2": ("SRM2",), "srm2": ("SRM2",), "streak srm-2": ("StreakSRM2",),
    "clan lrm-20": ("LRM20",), "lrm-20": ("LRM20",), "lrm 20": ("LRM20",), "lrm20": ("LRM20",),
    "clan lrm-15": ("LRM15",), "lrm-15": ("LRM15",), "lrm 15": ("LRM15",), "lrm15": ("LRM15",),
    "clan lrm-10": ("LRM10",), "lrm-10": ("LRM10",), "lrm 10": ("LRM10",), "lrm10": ("LRM10",),
    "clan lrm-5": ("LRM5",), "lrm-5": ("LRM5",), "lrm 5": ("LRM5",), "lrm5": ("LRM5",),
    "medium pulse laser": ("PulseLaser_Medium",),
    "large pulse laser": ("PulseLaser_Large",),
    "small pulse laser": ("PulseLaser_Small",),
    "gauss rifle": ("GaussRifle",),
    "ultra ac/5": ("UltraAC5",), "ultraac5": ("UltraAC5",),
    "autocannon/10": ("AC10",), "ac/10": ("AC10",), "ac10": ("AC10",),
    "machine gun": ("MGUN",),
}


def _alias_table() -> dict[str, tuple[str, ...]]:
    """Every display name names its own weapon too, unless a saved name claims it."""
    table = dict(_LEGACY_WEAPON_ALIASES)
    for game_id, display in WEAPON_DISPLAY_NAMES.items():
        table.setdefault(display.lower(), (game_id,))
    return table


WEAPON_ALIASES = _alias_table()

# What an editor and the messages call the weapons that a mech can have.
WEAPON_TITLES = {
    game_id: title for game_id, title in WEAPON_DISPLAY_NAMES.items()
    if game_id not in NON_MOUNTABLE_WEAPONS
}

# The drop_config part keys a weapon may go on, including the head, which some mechs
# have mounts on. Part ids are mech_names.cpp's part_id; lleg and rleg are the thighs.
DROP_PARTS = {**PART_TO_GAME_PART, "head": "head"}
PART_KEY_OF_GAME_PART = {part: key for key, part in DROP_PARTS.items()}
PART_IDS = {
    "torso": 1, "larm": 2, "rarm": 3, "lleg": 4, "rleg": 5,
    "head": 6, "ltorso": 7, "rtorso": 8,
}
PART_NAME_OF_ID = {part_id: name for name, part_id in PART_IDS.items()}
# Config::recount's slots per part: 12 in the arms, legs and side torsos, 6 in the head
# and centre torso, 78 in all; the fixed equipment takes the rest off each part.
PART_SLOTS = {1: 12, 2: 12, 3: 12, 4: 6, 5: 6, 6: 6, 7: 12, 8: 12}
ALL_SLOTS = 0x4E
FIXED_PART_SLOTS = {1: 10, 2: 2, 3: 2, 4: 4, 5: 4, 6: 5}
FIXED_ALL_SLOTS = 0x15
# Where ammunition, heat sinks and jump jets sit when their own part has no room.
AMMO_PART_ORDER = ("ltorso", "rtorso", "torso", "larm", "rarm", "lleg", "rleg", "head")
HEATSINK_PART_ORDER = ("ltorso", "rtorso", "larm", "rarm", "lleg", "rleg", "torso", "head")
JUMPJET_PART_ORDER = ("rleg", "lleg", "torso", "ltorso", "rtorso")

SINK_KINDS = frozenset({"sink", "dsink"})
# Tons (equip_weight, 0x00484aa0) and critical slots (equip_slots, 0x00484a20) of each
# equipment kind, Clan first.
EQUIPMENT_WEIGHT = {
    w.split(":")[0]: (float(w.split(":")[1]), float(w.split(":")[2])) for w in (
        "ams:0.5:0.5 armor:0.5:0.5 armorff:0.5:0.5 fcs:1:1 bap:1:1.5 case:0:0.5 c3:0:5"
        " c3slave:0:1 ecm:1:1.5 sink:1:1 dsink:1:1 jjets:0.5:0.5 masc:2:3 tag:1:1 tc:1:1"
    ).split()
}
EQUIPMENT_SLOTS = {
    w.split(":")[0]: (int(w.split(":")[1]), int(w.split(":")[2])) for w in (
        "ams:1:1 fcs:1:1 sink:1:1 jjets:1:1 tag:1:1 tc:1:1 bap:1:2 ecm:1:2 case:0:1"
        " c3slave:0:1 c3:0:5 dsink:2:3 masc:3:3"
    ).split()
}
# The tons of each engine, ratings 10..400 in steps of 5 (kEngineTons, 0x005e2f50+8).
ENGINE_TONS = tuple(float(w) for w in (
    "0.5 0.5 0.5 0.5 1 1 1 1 1.5 1.5 1.5 2 2 2 2.5 2.5 3 3 3 3.5 3.5 4 4 4 4.5 4.5 5 5 5.5"
    " 5.5 6 6 6 7 7 7.5 7.5 8 8.5 8.5 9 9.5 10 10 10.5 11 11.5 12 12.5 13 13.5 14 14.5 15.5"
    " 16 16.5 17.5 18 19 19.5 20.5 21.5 22.5 23.5 24.5 25.5 27 28.5 29.5 31.5 33 34.5 36.5"
    " 38.5 41 43.5 46 49 52.5"
).split())
# The most tons of each of the 19 mechs (kMaxMass, 0x005e60a0 + 0x3c * mech).
MAX_MASS = tuple(
    float(w) for w in "100 70 50 55 65 60 100 10 30 75 75 35 35 45 40 90 90 70 60".split()
)
# The internal structure, a row per 5 t from 10 t (0x00485400): tonnage, centre torso,
# side torso, arm, leg.
INTERNAL_POINTS = tuple(
    tuple(int(v) for v in w.split(":")) for w in (
        "10:4:3:1:2 15:5:4:2:3 20:6:5:3:4 25:8:6:4:6 30:10:7:5:7 35:11:8:6:8 40:12:10:6:10"
        " 45:14:11:7:11 50:16:12:8:12 55:18:13:9:13 60:20:14:10:14 65:21:15:10:15"
        " 70:22:15:11:15 75:23:16:12:16 80:25:17:13:17 85:27:18:14:18 90:29:19:15:19"
        " 95:30:20:16:20 100:31:21:17:21"
    ).split()
)
# Armour points per ton (0x00424760): 16 a ton, ferro-fibrous 1.2x Clan or 1.12x else,
# with the 0.0001 that keeps exact products from flooring down.
ARMOR_POINTS_PER_TON = 16.000099182128906
FERRO_FACTOR = {CLAN: 1.2000000476837158, SPHERE: 1.12}

# The drop_config keys that reach the game, and the ones the builder accepts but
# ignores (project values the map doesn't use).
GAME_KEYS = ("player_mech", "weapons", "armor_tons", "heatsinks", "jump_jets")
IGNORED_KEYS = ("lancemates", "drop_type", "tonnage")
KNOWN_KEYS = frozenset(GAME_KEYS + IGNORED_KEYS)


class LoadoutError(Exception):
    """A 'drop_config.<key>: <plain sentence>' refusal for a map's drop loadout."""


def _record(document: Any) -> list[Any]:
    """The one record of a document."""
    if not isinstance(document, list) or len(document) != 1 or not isinstance(document[0], list):
        raise LoadoutError("records: the file doesn't hold one record of names and values")
    return document[0]


def _named(record: list[Any]) -> dict[str, Any]:
    """A name/value list as a dict, scanning slots as the game's zrdr find does (a file
    may hold comment text among its names)."""
    result: dict[str, Any] = {}
    for place in range(len(record) - 1):
        if isinstance(record[place], str) and record[place] not in result:
            result[record[place]] = record[place + 1]
    return result


def _list_value(record: list[Any], name: str) -> list[Any] | None:
    value = _named(record).get(name)
    return value if isinstance(value, list) else None


def _scalar(record: list[Any], name: str) -> Any:
    value = _named(record).get(name)
    return value[0] if isinstance(value, list) and len(value) == 1 else None


def _int_value(record: list[Any], name: str, default: int) -> int:
    value = _scalar(record, name)
    return value if isinstance(value, int) and not isinstance(value, bool) else default


def _float_value(record: list[Any], name: str, default: float) -> float:
    value = _scalar(record, name)
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        return float(value)
    return default


def _bool_value(record: list[Any], name: str, default: bool = False) -> bool:
    value = _scalar(record, name)
    if isinstance(value, str):
        return value.strip().lower() in ("true", "1", "on", "yes")
    if isinstance(value, int) and not isinstance(value, bool):
        return value != 0
    return default


def _set_value(record: list[Any], name: str, value: Any) -> None:
    for place in range(len(record) - 1):
        if record[place] == name:
            record[place + 1] = value
            return
    raise LoadoutError(f"records: {name!r} is missing")


def _weapon_mass(weapons_record: list[Any], game_id: str) -> dict[str, Any] | None:
    """One weapon's MASS entry: the techs it comes in ("clan"/"sphere" -> (tons, slots))
    and, when it has one, its "ammo" rounds per ton."""
    entry = _named(_list_value(weapons_record, "BALLISTICS") or {}).get(game_id)
    if not isinstance(entry, list):
        return None
    mass = _list_value(entry, "MASS")
    if mass is None:
        return None
    result: dict[str, Any] = {}
    for key, value in _named(mass).items():
        if key in ("clan", "sphere") and isinstance(value, list) and len(value) == 2:
            result[key] = (float(value[0]), int(value[1]))
        elif key == "ammo" and isinstance(value, list) and value and isinstance(value[0], int):
            result["ammo"] = int(value[0])
    # A salvo weapon's rounds per ton counts its true count (weapon.cpp multiplies
    # MASS's "ammo" by SALVO's truecount when the salvo has a count).
    salvo = _list_value(entry, "SALVO")
    if salvo is not None and "ammo" in result:
        count = _int_value(salvo, "count", 1)
        if count != 0:
            result["ammo"] *= _int_value(salvo, "truecount", count)
    return result


def _weapon_pair(mass: Mapping[str, Any] | None, tech: int) -> tuple[float, int] | None:
    """The weapon's (tons, slots) for a tech, None when it comes in the other only."""
    if not mass:
        return None
    return mass.get("clan" if tech == CLAN else "sphere")


def _weapon_fits_tech(game_id: str, tech: int) -> bool:
    """weapon_has_tech: the weapon's row of the game's tech table has the mech's tech."""
    return bool(WEAPON_TECH.get(game_id, 0) & tech)


def _weapon_id_of(name: Any, tech: int, rec: list[Any]) -> str | None:
    """The game's weapon id a name means: the id in any case, else a saved name. A
    name that could mean either tech's weapon gives the one this tech can carry."""
    if not isinstance(name, str):
        return None
    text = name.strip()
    if text.upper() in WEAPON_ID_OF_UPPER:
        return WEAPON_ID_OF_UPPER[text.upper()]
    candidates = WEAPON_ALIASES.get(text.lower())
    if not candidates:
        return None
    for game_id in candidates:
        if _weapon_fits_tech(game_id, tech) and _weapon_pair(_weapon_mass(rec, game_id), tech):
            return game_id
    return candidates[0]  # none fits: name the saved one so the refusal says why


def _weapon_aliases(weapons: list[dict[str, str]]) -> dict[str, list[str]]:
    """Each other name that a saved map may have, with the weapons it can mean. A mech gets the
    first of them that it can carry, as _weapon_id_of does, so the Studio copies no list."""
    offered = {weapon["id"] for weapon in weapons}
    aliases = {}
    for name, game_ids in WEAPON_ALIASES.items():
        # A name that is itself a weapon's own id means that weapon only. An alias that would
        # also mean another weapon is left out, so a saved name like "PPC" (the option-only
        # weapon's id) reads as that weapon and the Studio shows it as not known, instead of
        # offering the other weapon under its name.
        own_id = WEAPON_ID_OF_UPPER.get(name.upper())
        if own_id is not None and game_ids != (own_id,):
            continue
        offered_ids = [game_id for game_id in game_ids if game_id in offered]
        if offered_ids:
            aliases[name] = offered_ids
    return aliases


def _mountable_weapons(weapons_record: list[Any]) -> list[dict[str, str]]:
    """The weapons a mech may mount, each with the name the Studio shows for it."""
    defined = set(_named(_list_value(weapons_record, "BALLISTICS") or {}))
    not_offered = NON_MOUNTABLE_WEAPONS | OPTION_ONLY_WEAPONS
    return [
        {"id": id, "name": WEAPON_TITLES[id]}
        for id in WEAPON_NAMES if id not in not_offered and id in defined
    ]


def _equipment_items(equipment: Any, mech_tech: int):
    """Each entry as (kind, part, tech). A tech given once sticks for later items; an
    item without one gets the mech's tech, as read_equipment does."""
    tech = mech_tech
    for item in equipment or []:
        if not isinstance(item, list) or not item or not isinstance(item[0], str):
            continue
        if len(item) > 2 and isinstance(item[2], str):
            tech = {"clan": CLAN, "sphere": SPHERE}.get(item[2].strip().lower(), ANY_TECH)
        part = item[1] if len(item) > 1 and isinstance(item[1], str) else None
        yield item[0], part, tech


def _equip_slots(kind: str, tech: int) -> int:
    pair = EQUIPMENT_SLOTS.get(kind, (0, 0))
    return pair[0] if tech == CLAN else pair[1]


def _count_equipment(body: list[Any], kinds: frozenset[str]) -> int:
    items = _equipment_items(_list_value(body, "equipment"), 0)
    return sum(1 for kind, _p, _t in items if kind in kinds)


def _remove_last_equipment(body: list[Any], kinds: frozenset[str], count: int) -> None:
    """Take the last `count` items of the kinds off the body's equipment list."""
    equipment = _list_value(body, "equipment") or []
    places = [p for p, item in enumerate(equipment)
              if isinstance(item, list) and item and item[0] in kinds]
    gone = set(places[-count:])
    _set_value(body, "equipment", [i for p, i in enumerate(equipment) if p not in gone])


def _armor_points(tech: int, ferro: bool, tons: float) -> int:
    factor = FERRO_FACTOR[tech] * ARMOR_POINTS_PER_TON if ferro else ARMOR_POINTS_PER_TON
    return math.floor(factor * tons)


def _is_endo(body: list[Any]) -> bool:
    internal = _list_value(body, "internal") or []
    return bool(internal) and isinstance(internal[0], str) and internal[0].lower() == "endosteel"


def body_mass(mech: str, body: list[Any], weapons_document: Any) -> float:
    """The mass of one loadout body, counted as Config::weight(-1) counts it."""
    roster, tech = MECH_ROSTER_INDEX[mech], MECH_TECH[mech]
    weapons_record = _record(weapons_document) if weapons_document is not None else []
    engine = _list_value(body, "engine") or []
    armor_block = _list_value(body, "armor") or []
    rating = _int_value(engine, "rating", 200)
    xl = _bool_value(engine, "xl")
    index = 0 if rating < 10 else min(78, (rating - 10) // 5)  # engine_index, 0x00432e30
    engine_tons = ENGINE_TONS[index]
    if xl:
        engine_tons = math.ceil(engine_tons) * 0.5
    shielding = math.ceil(rating * 0.009999)  # the engine's own shielding, 0x00425300
    structure = MAX_MASS[roster] * 0.1
    if _is_endo(body):
        structure = math.floor(structure + 0.5) * 0.5

    sinks, double_sinks, sink_tech, jets, other = 0, False, tech, 0, 0.0
    for kind, _part, item_tech in _equipment_items(_list_value(body, "equipment"), tech):
        if kind in SINK_KINDS:
            sinks += 1
            double_sinks = double_sinks or kind == "dsink"
            sink_tech = item_tech  # the last sink item gives the sinks their tech
        elif kind == "jjets":
            jets += 1
        elif kind not in ("armor", "armorff"):  # the armour's weight is its tons already
            pair = EQUIPMENT_WEIGHT.get(kind)
            if pair:
                other += pair[0] if item_tech == CLAN else pair[1]

    weapon_weight = 0.0
    ammo_weight = 0.0
    for entry in _list_value(body, "weapons") or []:
        if not isinstance(entry, list) or len(entry) < 2 or not isinstance(entry[0], str):
            continue
        mass = _weapon_mass(weapons_record, entry[0])
        pair = _weapon_pair(mass, tech)
        if pair:
            weapon_weight += pair[0]
        ammo = _list_value(entry, "ammo")
        if ammo and isinstance(ammo[0], int) and ammo[0] > 0:
            per_ton = int(mass.get("ammo", 0)) if mass else 0
            if per_ton > 0:
                # read_weapons makes an ammunition item of the round count and of
                # each of the first three "extra" entries, and Config::weight weighs
                # every one of them
                counts = [ammo[0]] + list(_list_value(ammo, "extra") or [])[:3]
                rounds = sum(r for r in counts if isinstance(r, int) and r > 0)
                ammo_weight += rounds / per_ton

    # the engine's own 10 heat sinks are not equipment items, so the listed sink
    # items are the extra ones Config::weight weighs
    sinks_weight = 0.0
    if sinks > 0:
        pair = EQUIPMENT_WEIGHT["dsink" if double_sinks else "sink"]
        sinks_weight = (pair[0] if sink_tech == CLAN else pair[1]) * sinks

    total = (
        engine_tons + sinks_weight + EQUIPMENT_WEIGHT["jjets"][0] * jets + structure
        + _float_value(armor_block, "mass", 0.0) + weapon_weight + ammo_weight + other
        + 3.0 + shielding
    )
    return total - 0.5 if roster == MADCAT_ROSTER else total


def _free_slots(
    mech: str, body: list[Any], weapons_record: list[Any], firepoint_parts: Mapping[str, str],
) -> tuple[dict[str, int], int]:
    """The free slots of each part and of the whole mech, as Config::recount and
    slots_left count them: an item with no place takes no room, and the armour's,
    structure's and engine's own slots come off the whole mech only."""
    tech = MECH_TECH[mech]
    xl = _bool_value(_list_value(body, "engine") or [], "xl")
    ferro = _bool_value(_list_value(body, "armor") or [], "ferro-fibrous")
    free = {name: PART_SLOTS[part_id] for name, part_id in PART_IDS.items()}
    all_free = ALL_SLOTS

    def take(part_name: str | None, slots: int) -> None:
        nonlocal all_free
        if part_name is None:
            return  # recount skips an item with no place entirely
        if part_name in free:
            free[part_name] -= slots
        all_free -= slots

    for entry in _list_value(body, "weapons") or []:
        if not isinstance(entry, list) or len(entry) < 2 or not isinstance(entry[0], str):
            continue
        firepoint = entry[1] if isinstance(entry[1], str) else None
        pair = _weapon_pair(_weapon_mass(weapons_record, entry[0]), tech)
        take(firepoint_parts.get(firepoint) if firepoint else None, pair[1] if pair else 0)
        ammo = _list_value(entry, "ammo")
        if ammo:
            rounds = ammo[0] if isinstance(ammo[0], int) else 0
            # each round count, the "extra" ones too, is one ammunition item of one slot
            counts = [rounds] + list(_list_value(ammo, "extra") or [])
            part = _list_value(ammo, "part")
            take(part[0] if part and isinstance(part[0], str) else None,
                 sum(1 for r in counts if isinstance(r, int) and r > 0))

    for kind, part, item_tech in _equipment_items(_list_value(body, "equipment"), tech):
        take(part, _equip_slots(kind, item_tech))
    for part_id, slots in FIXED_PART_SLOTS.items():
        free[PART_NAME_OF_ID[part_id]] -= slots
    all_free -= FIXED_ALL_SLOTS
    if xl:
        extra = 3 if tech != CLAN else 2  # an XL engine takes 2 or 3 more per side torso
        free["ltorso"] -= extra
        free["rtorso"] -= extra
    ferro_slots = (7 if tech == CLAN else 14) if ferro else 0
    endo_slots = (7 if tech == CLAN else 14) if _is_endo(body) else 0
    engine_slots = (10 if tech == CLAN else 12) if xl else 6
    return free, all_free - ferro_slots - endo_slots - engine_slots


# The record's armour fields; the side torsos, arms and legs are one number for a pair
# of sections, so a step of those costs 2 armour points.
ARMOR_FIELDS = ("head", "ct_front", "ct_rear", "st_front", "st_rear", "arms", "legs")
ARMOR_COST = {
    "head": 1, "ct_front": 1, "ct_rear": 1,
    "st_front": 2, "st_rear": 2, "arms": 2, "legs": 2,
}
PAIR_FIELDS = ("st_front", "st_rear", "arms", "legs")


def _armor_fields(block: list[Any]) -> dict[str, int]:
    torso = list(_list_value(block, "torso") or [0, 0]) + [0, 0]
    torsolr = list(_list_value(block, "torsolr") or [0, 0]) + [0, 0]
    return {
        "head": _int_value(block, "head", 0),
        "ct_front": int(torso[0]), "ct_rear": int(torso[1]),
        "st_front": int(torsolr[0]), "st_rear": int(torsolr[1]),
        "arms": _int_value(block, "arms", 0), "legs": _int_value(block, "legs", 0),
    }


def _armor_caps(roster: int) -> dict[str, int]:
    """The most each field may hold: 9 in the head; a torso's front and rear share one
    section's most (section_most, mech_config.cpp)."""
    row = INTERNAL_POINTS[int(MAX_MASS[roster]) // 5 - 2]
    centre, side, arm, leg = row[1], row[2], row[3], row[4]
    return {
        "head": 9, "ct_front": 2 * centre, "ct_rear": 2 * centre,
        "st_front": 2 * side, "st_rear": 2 * side, "arms": 2 * arm, "legs": 2 * leg,
    }


def _spread_armor(
    roster: int, tech: int, ferro: bool, tons: float, block: list[Any],
) -> dict[str, int]:
    """The tons' armour points over the record's fields: the stock points scaled, each
    section capped, the rest handed out one step at a time, adding up to exactly the
    tons' points as read_armor demands."""
    points = _armor_points(tech, ferro, tons)
    caps = _armor_caps(roster)
    stock = _armor_fields(block)
    total = sum(ARMOR_COST[n] * stock[n] for n in ARMOR_FIELDS)
    if total and points != total:
        fields = {n: math.floor(stock[n] * points / total) for n in ARMOR_FIELDS}
    else:
        fields = dict(stock)

    def room(name: str) -> bool:
        if name == "head":
            return fields["head"] < caps["head"]
        if name in ("ct_front", "ct_rear"):
            return fields["ct_front"] + fields["ct_rear"] < caps["ct_front"]
        if name in ("st_front", "st_rear"):
            return fields["st_front"] + fields["st_rear"] < caps["st_front"]
        return fields[name] < caps[name]

    # cap each section; the rear torso shares its front's most
    for name in ARMOR_FIELDS:
        pair = None
        if name in ("ct_front", "ct_rear"):
            pair = "ct"
        elif name in ("st_front", "st_rear"):
            pair = "st"
        if pair:
            front, rear = pair + "_front", pair + "_rear"
            if fields[front] + fields[rear] > caps[front]:
                fields[rear] = max(0, caps[front] - fields[front])
                fields[front] = min(fields[front], caps[front])
        else:
            fields[name] = min(fields[name], caps[name])

    left = points - sum(ARMOR_COST[n] * fields[n] for n in ARMOR_FIELDS)
    singles = ("head", "ct_front", "ct_rear")
    guard = 0
    while left != 0 and guard < 1000:
        guard += 1
        if left > 0:
            step = next((n for n in singles if room(n)), None)
            if step is None and left >= 2:
                step = next((n for n in PAIR_FIELDS if ARMOR_COST[n] <= left and room(n)), None)
            if step is not None:
                fields[step] += 1
                left -= ARMOR_COST[step]
                continue
            if left == 1:
                # one single point left and only pairs have room: move one off the
                # front centre torso to make a pair
                borrow = next((n for n in singles if fields[n] > 0), None)
                pair = next((n for n in PAIR_FIELDS if room(n)), None)
                if borrow is not None and pair is not None:
                    fields[borrow] -= 1
                    fields[pair] += 1
                    left = 0
                    continue
            break
        step = next((n for n in reversed(ARMOR_FIELDS)
                     if ARMOR_COST[n] <= -left and fields[n] > 0), None)
        if step is not None:
            fields[step] -= 1
            left += ARMOR_COST[step]
            continue
        if -left == 1:
            pair = next((n for n in PAIR_FIELDS if fields[n] > 0), None)
            if pair is not None:
                fields[pair] -= 1  # one point over now; a single section takes it back
                left += 2
                continue
        break
    return fields


def _write_armor(block: list[Any], tons: float, fields: Mapping[str, int]) -> None:
    tons_value: float | int = int(tons) if tons == int(tons) else tons
    _set_value(block, "mass", [tons_value])
    _set_value(block, "head", [fields["head"]])
    _set_value(block, "torso", [fields["ct_front"], fields["ct_rear"]])
    _set_value(block, "torsolr", [fields["st_front"], fields["st_rear"]])
    _set_value(block, "arms", [fields["arms"]])
    _set_value(block, "legs", [fields["legs"]])


def _stock_values(body: list[Any], firepoints: Mapping[str, list[str]]) -> dict[str, Any]:
    """The first loadout as drop_config would write it, for the Studio's fields, and its body."""
    part_of_mount = {name: part for part, names in firepoints.items() for name in names}
    weapons: dict[str, list[str]] = {}
    for entry in _list_value(body, "weapons") or []:
        part_key = PART_KEY_OF_GAME_PART.get(part_of_mount.get(entry[1], ""))
        if part_key:
            weapons.setdefault(part_key, []).append(entry[0])
    return {
        "armor_tons": _float_value(_list_value(body, "armor") or [], "mass", 0.0),
        "heatsinks": SINK_IN_ENGINE + _count_equipment(body, SINK_KINDS),
        "jump_jets": _count_equipment(body, frozenset({"jjets"})),
        "weapons": weapons,
        "body": copy.deepcopy(body),
    }


def _mech_entry(
    mech: str, document: Any, rec: list[Any], weapons: list[dict[str, str]],
) -> dict[str, Any]:
    """One mech's options: its firepoints by part, the weapons it can carry, its most
    tons, and the values and body of its first stock loadout."""
    record = _record(document)
    firepoints: dict[str, list[str]] = {}
    for name, body in _named(_list_value(record, "firepoints") or {}).items():
        part = _list_value(body, "part") if isinstance(body, list) else None
        if part and isinstance(part[0], str):
            firepoints.setdefault(part[0], []).append(name)
    configurations = _list_value(record, "configurations") or []
    body = next((v for v in _named(configurations).values() if isinstance(v, list)), None)
    if body is None:
        raise LoadoutError("records: the mech's definition has no loadouts")
    tech = MECH_TECH[mech]
    return {
        "player_mech": f"mech_{mech}",
        "max_tons": MAX_MASS[MECH_ROSTER_INDEX[mech]],
        "tech": "clan" if tech == CLAN else "sphere",
        "weapons": [
            w["id"] for w in weapons
            if _weapon_fits_tech(w["id"], tech)
            and _weapon_pair(_weapon_mass(rec, w["id"]), tech) is not None
        ],
        "parts": {
            key: [{"firepoint": name, "part": part} for name in firepoints.get(part, [])]
            for key, part in DROP_PARTS.items()
        },
        "stock": _stock_values(body, firepoints),
    }


def loadout_options(global_reader_folder: Path) -> dict[str, Any]:
    """What a map may set: the weapon names, and each mech's own weapons, parts with
    mounts, tonnage and stock body, from the cached reader generation."""
    folder = Path(global_reader_folder)
    try:
        weapons_document = json.loads((folder / "weapons.zrd.json").read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        message = f"weapons.zrd: the cached weapons document could not be read: {error}"
        raise LoadoutError(message) from error
    rec = _record(weapons_document)
    all_weapons = _mountable_weapons(rec)
    mechs: dict[str, Any] = {}
    for mech in GAME_MECHS:
        path = folder / f"dfn_{mech}.zrd.json"
        if not path.is_file():
            continue  # a mech without a cached definition simply is not offered
        try:
            document = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            message = f"dfn_{mech}.zrd: the cached definition could not be read: {error}"
            raise LoadoutError(message) from error
        mechs[mech] = _mech_entry(mech, document, rec, all_weapons)
    return {
        "weapons": all_weapons,
        "weapon_aliases": _weapon_aliases(all_weapons),
        "mechs": mechs,
        # kept beside the options, so a caller can compile with the options alone
        "_weapons_document": weapons_document,
    }


def _mech_of(drop_config: Mapping[str, Any]) -> str | None:
    """The mech a player_mech value names, or None."""
    raw = drop_config.get("player_mech")
    if not isinstance(raw, str) or not raw.startswith("mech_"):
        return None
    return raw[len("mech_"):].strip().lower()


def _resolve(source: Any) -> dict[str, Any]:
    """The options with the weapons document beside them, from a cache folder or the
    options themselves."""
    if isinstance(source, (str, Path)):
        return loadout_options(Path(source))
    if isinstance(source, Mapping) and "mechs" in source:
        options = dict(source)
        if "_weapons_document" not in options:
            # without the weapons' weights every weapon would count as weightless
            raise LoadoutError(
                "loadout: the weapons' data is missing, so their weight cannot be counted."
            )
        return options
    raise LoadoutError("loadout: expected the options or a cache folder")


def _no_weapon(value: Any) -> bool:
    return value is None or (isinstance(value, str) and value.strip().lower() in ("", "none"))


def _is_number(value: Any) -> bool:
    # a float must also be finite: an infinite value would break the armour sums
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return False
    return not isinstance(value, float) or math.isfinite(value)


def _is_whole(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def shape_problems(drop_config: Any) -> list[str]:
    """Why the drop_config's shape is refused, naming the key. In "weapons", an
    explicit null, "", "none" or [] for a part means that part has no weapon, while
    "weapons": {} and a missing "weapons" both keep the stock weapons (the Studio
    writes an empty object by default)."""
    if not isinstance(drop_config, dict):
        return ["drop_config: the drop loadout must be an object."]
    problems: list[str] = []
    for key in drop_config:
        if key not in KNOWN_KEYS:
            problems.append(f"drop_config.{key}: the drop loadout has no such key.")
    mech = _mech_of(drop_config)
    if "player_mech" in drop_config and (mech is None or mech not in GAME_MECHS):
        value = drop_config["player_mech"]
        problems.append(f"drop_config.player_mech: {value!r} is not one of the game's mechs.")
    weapons = drop_config.get("weapons")
    if "weapons" in drop_config:
        if not isinstance(weapons, dict):
            problems.append(
                "drop_config.weapons: the weapons must be an object of part names to weapon names."
            )
        else:
            all_cleared = True
            for key, value in weapons.items():
                if key not in DROP_PARTS:
                    problems.append(f"drop_config.weapons: {key!r} is not a part a weapon goes on.")
                names = value if isinstance(value, list) else [value]
                if any(name is not None and not isinstance(name, str) for name in names):
                    problems.append(
                        f"drop_config.weapons: the value of {key} must be a name, a list, or null."
                    )
                if any(not _no_weapon(name) for name in names):
                    all_cleared = False
            if weapons and all_cleared:
                problems.append(
                    "drop_config.weapons: every part has no weapon, and the mech needs at "
                    "least one."
                )
    for key in ("armor_tons", "tonnage"):
        if key in drop_config and not _is_number(drop_config[key]):
            problems.append(f"drop_config.{key}: it must be a number.")
    for key in ("heatsinks", "jump_jets"):
        if key in drop_config and not _is_whole(drop_config[key]):
            problems.append(f"drop_config.{key}: it must be a whole number.")
    if "lancemates" in drop_config and not isinstance(drop_config["lancemates"], list):
        problems.append("drop_config.lancemates: it must be a list.")
    if "drop_type" in drop_config and not isinstance(drop_config["drop_type"], str):
        problems.append("drop_config.drop_type: it must be text.")
    if any(key in drop_config for key in GAME_KEYS if key != "player_mech") and mech is None:
        problems.append("drop_config.player_mech: the drop loadout needs a mech.")
    return problems


def _drop_case_without_ammo(body: list[Any], ammo_parts: set[str]) -> None:
    """CASE in a part that keeps no ammunition goes, as the game's own rules say."""
    equipment = _list_value(body, "equipment")
    if equipment is None:
        return
    kept = [
        item for item in equipment
        if not (
            isinstance(item, list) and len(item) > 1 and item[0] == "case"
            and isinstance(item[1], str) and item[1] not in ammo_parts
        )
    ]
    _set_value(body, "equipment", kept)


def _place_weapons(
    mech: str, body: list[Any], wanted: list[tuple[str, str]], rec: list[Any],
    mounts_of_part: Mapping[str, list[str]],
) -> tuple[list[tuple[list[Any], str, dict[str, Any]]], list[str]]:
    """Replace the body's weapons as a whole: each part's weapons go to its firepoints
    in the file's order, starting again at the first when there are more weapons than
    mounts. The ammunition is placed later, once the removed equipment has freed its
    slots (see _place_ammunition)."""
    tech = MECH_TECH[mech]
    problems: list[str] = []
    # the game counts TAG as one of the 16 weapons (find_fault_in_numbers)
    count = len(wanted) + _count_equipment(body, frozenset({"tag"}))
    if count > MAX_WEAPONS:
        problems.append(
            f"drop_config.weapons: the game allows at most {MAX_WEAPONS} weapons; this has {count}."
        )
    placed: list[tuple[list[Any], str, dict[str, Any]]] = []
    per_part: dict[str, int] = {}
    for part_key, name in wanted:
        part = DROP_PARTS[part_key]
        game_id = _weapon_id_of(name, tech, rec)
        if game_id is None or game_id in NON_MOUNTABLE_WEAPONS:
            problems.append(f"drop_config.weapons: {name!r} is not a weapon of the game.")
            continue
        if game_id in OPTION_ONLY_WEAPONS:
            problems.append(
                f"drop_config.weapons: {WEAPON_TITLES[game_id]} isn't in every version of the "
                "game. Choose another weapon."
            )
            continue
        mass = _weapon_mass(rec, game_id)
        if not _weapon_fits_tech(game_id, tech) or _weapon_pair(mass, tech) is None:
            other = "Clan" if tech == SPHERE else "Inner Sphere"
            article = "a" if other == "Clan" else "an"
            problems.append(
                f"drop_config.weapons: the {mech} can't carry {WEAPON_TITLES[game_id]}: "
                f"it is {article} {other} weapon."
            )
            continue
        mounts = mounts_of_part.get(part, [])
        if not mounts:
            problems.append(f"drop_config.weapons: the {mech} has no mount on its {part_key}.")
            continue
        firepoint = mounts[per_part.get(part_key, 0) % len(mounts)]
        per_part[part_key] = per_part.get(part_key, 0) + 1
        entry = [game_id, firepoint, "group", [len(placed) % WEAPON_GROUPS + 1]]
        placed.append((entry, part, mass))
    if problems:
        return placed, problems
    _set_value(body, "weapons", [entry for entry, _part, _mass in placed])
    return placed, []


def _place_ammunition(
    mech: str, body: list[Any], rec: list[Any], firepoint_parts: Mapping[str, str],
    placed: list[tuple[list[Any], str, dict[str, Any]]],
) -> list[str]:
    """One ton of ammunition per weapon that needs it, in its own part or the first
    part with a free slot, counted after the equipment removals."""
    problems: list[str] = []
    free, _slots_left = _free_slots(mech, body, rec, firepoint_parts)
    for entry, part, mass in placed:
        rounds = int(mass.get("ammo", 0))
        if rounds <= 0:
            continue
        ammo_part = part
        if free.get(ammo_part, 0) < 1:
            ammo_part = next((n for n in AMMO_PART_ORDER if free.get(n, 0) >= 1), "")
        if not ammo_part:
            problems.append(
                "drop_config.weapons: no part has a free slot for the ammunition of "
                f"{WEAPON_TITLES[entry[0]]}."
            )
            break
        free[ammo_part] -= 1
        entry += ["ammo", [rounds, "part", [ammo_part]]]
    return problems


def _equipment_difference(
    stock_body: list[Any], wanted: int, key: str, kinds: frozenset[str],
) -> int:
    """How many more items of the kind the wanted count has than the stock body has;
    negative when items have to go."""
    base = SINK_IN_ENGINE if key == "heatsinks" else 0
    return wanted - base - _count_equipment(stock_body, kinds)


def _remove_equipment(body: list[Any], difference: int, kinds: frozenset[str]) -> None:
    """When the wanted count is below the stock one, the last items of the kind go."""
    if difference < 0:
        _remove_last_equipment(body, kinds, -difference)


def _add_equipment(
    mech: str, body: list[Any], difference: int, key: str, new_kind: str,
    order: tuple[str, ...], rec: list[Any], firepoint_parts: Mapping[str, str],
    slots_needed: int,
) -> list[str]:
    """Add `difference` items of the kind to the first parts in `order` with enough
    free slots."""
    equipment = _list_value(body, "equipment")
    if equipment is None:
        if "equipment" not in _named(body):
            return [f"drop_config.{key}: the body has no equipment list to add them to."]
        equipment = []
        _set_value(body, "equipment", equipment)
    free, _slots_left = _free_slots(mech, body, rec, firepoint_parts)
    for _ in range(difference):
        part = next((n for n in order if free.get(n, 0) >= slots_needed), "")
        if not part:
            return [f"drop_config.{key}: no part has {slots_needed} free slots for another one."]
        equipment.append([new_kind, part])
        free[part] -= slots_needed
    return []


def _place_armor(mech: str, body: list[Any], tons: float, tech: int, roster: int) -> list[str]:
    """Set the armour tons, spread symmetrically over the record's fields."""
    if not tons > 0 or tons * 2 != math.floor(tons * 2):
        return [f"drop_config.armor_tons: {tons:g} tons is not above 0 in steps of 0.5."]
    block = _list_value(body, "armor")
    if block is None:
        return ["drop_config.armor_tons: the body has no armour to set."]
    ferro = _bool_value(block, "ferro-fibrous")
    points = _armor_points(tech, ferro, tons)
    caps = _armor_caps(roster)
    capacity = (
        caps["head"] + caps["ct_front"] + 2 * caps["st_front"]
        + 2 * caps["arms"] + 2 * caps["legs"]
    )
    if points > capacity:
        return [f"drop_config.armor_tons: {tons:g} tons is more than the {mech} can carry."]
    if tons == _float_value(block, "mass", 0.0):
        return []  # unchanged tons keep the stock points
    _write_armor(block, tons, _spread_armor(roster, tech, ferro, tons, block))
    return []


def _build_body(
    mech: str, drop_config: Mapping[str, Any], options: Mapping[str, Any], rec: list[Any],
) -> tuple[list[Any], list[str], dict[str, str]]:
    """The loadout body, with its refusals, in the game's own order: weapons with their
    ammunition, CASE, heat sinks, jump jets, armour. Equipment removals come before
    the slots are given to ammunition, added heat sinks and added jump jets, so the
    freed slots are counted."""
    entry = options["mechs"][mech]
    tech, roster = MECH_TECH[mech], MECH_ROSTER_INDEX[mech]
    stock_body = entry["stock"]["body"]
    body = copy.deepcopy(stock_body)
    problems: list[str] = []
    mounts_of_part: dict[str, list[str]] = {}
    firepoint_parts: dict[str, str] = {}
    for key, part in DROP_PARTS.items():
        mounts = [mount["firepoint"] for mount in entry["parts"].get(key, [])]
        mounts_of_part[part] = mounts
        for name in mounts:
            firepoint_parts[name] = part

    placed: list[tuple[list[Any], str, dict[str, Any]]] = []
    weapons_value = drop_config.get("weapons")
    if isinstance(weapons_value, dict) and weapons_value:
        # an empty "weapons" object keeps the stock weapons, like a missing one
        wanted: list[tuple[str, str]] = []
        for part_key, value in weapons_value.items():
            names = value if isinstance(value, list) else [value]
            wanted += [(part_key, n) for n in names if not _no_weapon(n)]
        wanted_by_part: dict[str, list[str | None]] = {}
        for part_key, name in wanted:
            wanted_by_part.setdefault(part_key, []).append(_weapon_id_of(name, tech, rec))
        # The stock weapons, typed in unchanged, keep their own ammunition: on some
        # mechs two machine guns share one ton, and a ton for each would make the mech
        # too heavy.
        if wanted_by_part != entry["stock"]["weapons"]:
            placed, problems = _place_weapons(mech, body, wanted, rec, mounts_of_part)

    sink_wanted: int | None = None
    if "heatsinks" in drop_config and not problems:
        sink_wanted = int(drop_config["heatsinks"])
        if sink_wanted < SINK_IN_ENGINE:
            problems.append(
                f"drop_config.heatsinks: {sink_wanted} is fewer than the {SINK_IN_ENGINE} "
                "heat sinks the engine always has."
            )
    jet_wanted: int | None = None
    if "jump_jets" in drop_config and not problems:
        jet_wanted = int(drop_config["jump_jets"])
        max_mass = MAX_MASS[roster]
        limit = 2 if max_mass <= 40 else (4 if max_mass > 65 else 3)
        if jet_wanted < 0:
            problems.append(f"drop_config.jump_jets: {jet_wanted} jump jets is a negative count.")
        elif jet_wanted > limit:
            problems.append(
                f"drop_config.jump_jets: the {mech} can have at most {limit} jump jets."
            )

    if not problems:
        # removals first: the slots they free are what the ammunition and the added
        # equipment below need
        if sink_wanted is not None:
            difference = _equipment_difference(stock_body, sink_wanted, "heatsinks", SINK_KINDS)
            _remove_equipment(body, difference, SINK_KINDS)
        if jet_wanted is not None:
            jets = frozenset({"jjets"})
            difference = _equipment_difference(stock_body, jet_wanted, "jump_jets", jets)
            _remove_equipment(body, difference, jets)
        if placed:
            _drop_case_without_ammo(
                body, {part for _entry, part, mass in placed if mass.get("ammo")}
            )
            problems += _place_ammunition(mech, body, rec, firepoint_parts, placed)

    if not problems and sink_wanted is not None:
        stock_kinds = [
            item[0] for item in _list_value(stock_body, "equipment") or []
            if isinstance(item, list) and item
        ]
        kind = "dsink" if "dsink" in stock_kinds else (
            "sink" if "sink" in stock_kinds else ("dsink" if tech == CLAN else "sink")
        )
        equipment = _list_value(body, "equipment") or []
        tech_of_new = tech
        for _kind, _part, item_tech in _equipment_items(equipment, tech):
            tech_of_new = item_tech
        problems += _add_equipment(
            mech, body, _equipment_difference(stock_body, sink_wanted, "heatsinks", SINK_KINDS),
            "heatsinks", kind, HEATSINK_PART_ORDER, rec, firepoint_parts,
            _equip_slots(kind, tech_of_new),
        )

    if not problems and jet_wanted is not None:
        jets = frozenset({"jjets"})
        problems += _add_equipment(
            mech, body, _equipment_difference(stock_body, jet_wanted, "jump_jets", jets),
            "jump_jets", "jjets", JUMPJET_PART_ORDER, rec, firepoint_parts, 1,
        )

    if "armor_tons" in drop_config and not problems:
        problems += _place_armor(mech, body, float(drop_config["armor_tons"]), tech, roster)

    return body, problems, firepoint_parts


def _things_in(
    body: list[Any], part: str, rec: list[Any], firepoint_parts: Mapping[str, str], tech: int,
) -> list[tuple[str, str, int]]:
    """The things in one part as sorted (kind, name, count) rows, the way the game's
    things_in sorts a part's items, so a part can be compared with the stock body's."""
    rows: list[tuple[str, str, int]] = []
    for entry in _list_value(body, "weapons") or []:
        if not isinstance(entry, list) or len(entry) < 2 or not isinstance(entry[0], str):
            continue
        firepoint = entry[1] if isinstance(entry[1], str) else None
        if firepoint_parts.get(firepoint) != part:
            continue
        rows.append(("weapon", entry[0], 1))
        ammo = _list_value(entry, "ammo")
        ammo_part = _list_value(ammo, "part") if ammo else None
        if ammo and ammo_part and ammo_part[0] == part:
            rounds = ammo[0] if isinstance(ammo[0], int) else 0
            rows.append(("ammo", entry[0], rounds))
    for kind, item_part, _item_tech in _equipment_items(_list_value(body, "equipment"), tech):
        if item_part == part:
            rows.append(("equipment", kind, 1))
    return sorted(rows)


def _part_as_full_in_stock(
    mech: str, body: list[Any], stock_body: list[Any], part: str, rec: list[Any],
    firepoint_parts: Mapping[str, str],
) -> bool:
    """The part is as full as in the stock body, the way is_as_full_in_stock checks it:
    the same free slots and the same things in it."""
    free, _slots_left = _free_slots(mech, body, rec, firepoint_parts)
    stock_free, _stock_slots = _free_slots(mech, stock_body, rec, firepoint_parts)
    if free.get(part) != stock_free.get(part):
        return False
    tech = MECH_TECH[mech]
    return _things_in(body, part, rec, firepoint_parts, tech) == _things_in(
        stock_body, part, rec, firepoint_parts, tech
    )


def _whole_problems(
    mech: str, body: list[Any], drop_config: Mapping[str, Any], options: Mapping[str, Any],
    rec: list[Any], firepoint_parts: Mapping[str, str],
) -> list[str]:
    """The checks of slots and tons over the whole body. A body equal to the stock one
    is never refused: one stock mech is overfull in a part by itself. A part that is
    only as full as in the stock body is left alone too, as the game leaves it."""
    problems: list[str] = []
    stock_body = options["mechs"][mech]["stock"]["body"]
    if body != stock_body:
        free, slots_left = _free_slots(mech, body, rec, firepoint_parts)
        if slots_left < 0:
            problems.append(
                f"drop_config: the {mech} has too much on it ({-slots_left} slots over)."
            )
        for part, part_free in free.items():
            if part_free >= 0:
                continue
            if _part_as_full_in_stock(mech, body, stock_body, part, rec, firepoint_parts):
                continue
            key = "weapons"
            if "weapons" not in drop_config:
                key = next((k for k in ("heatsinks", "jump_jets") if k in drop_config), key)
            part_key = PART_KEY_OF_GAME_PART.get(part, part)
            problems.append(
                f"drop_config.{key}: the {part_key} has no room left for what is on it "
                f"({-part_free} over)."
            )
    mass = body_mass(mech, body, options["_weapons_document"])
    max_tons = MAX_MASS[MECH_ROSTER_INDEX[mech]]
    if mass - 0.24 > max_tons:  # Config::validate's own test
        problems.append(
            f"drop_config: the loadout is heavier than the {mech}'s {max_tons:g} tons "
            f"({mass:.2f} tons)."
        )
    return problems


def _checked(
    drop_config: Any, options: Mapping[str, Any]
) -> tuple[list[Any] | None, list[str], list[Any] | None]:
    """The compiled record, every refusal, and the body the refusals were weighed on.

    The body is None when the shape is refused or the loadout itself couldn't be built,
    because then there is no loadout whose mass could be weighed; a loadout that is only
    too heavy still has its body, so its real mass can be reported.
    """
    problems = shape_problems(drop_config)
    body: list[Any] | None = None
    if not problems and any(key in drop_config for key in GAME_KEYS):
        mech = _mech_of(drop_config)
        if mech is None or mech not in options.get("mechs", {}):
            value = drop_config.get("player_mech")
            problems = [f"drop_config.player_mech: {value!r} is not one of the game's mechs."]
        else:
            rec = _record(options["_weapons_document"])
            built, build_problems, firepoint_parts = _build_body(mech, drop_config, options, rec)
            problems += build_problems
            if not build_problems:
                body = built
                problems += _whole_problems(mech, body, drop_config, options, rec, firepoint_parts)
    if problems:
        return None, problems, body
    if body is None:
        return None, [], None  # no key reaches the game: no record is written
    mech = _mech_of(drop_config)
    record = ["version", [RECORD_VERSION], "mech", [mech]]
    # A body tells the heat sinks' type only by the ones outside the engine. When the last of
    # them goes, the record says it, or the engine's ten double sinks would become single ones.
    stock_body = options["mechs"][mech]["stock"]["body"]
    has_outside_sinks = _count_equipment(body, SINK_KINDS) > 0
    if _count_equipment(stock_body, frozenset({"dsink"})) > 0 and not has_outside_sinks:
        record += ["double_sinks", ["true"]]
    return record + ["configuration", [body]], [], body


def _compile(drop_config: Any, options: Mapping[str, Any]) -> tuple[list[Any] | None, list[str]]:
    """The player_loadout.zrd record (or None when no key reaches the game) and every
    refusal, each a 'drop_config.<key>: ...' sentence."""
    record, problems, _body = _checked(drop_config, options)
    return record, problems


def loadout_problems(drop_config: Any, options_or_documents: Any) -> list[str]:
    """Why the drop loadout is refused, each a plain sentence naming the key."""
    _record, problems = _compile(drop_config, _resolve(options_or_documents))
    return problems


def check_loadout(drop_config: Any, options_or_documents: Any) -> dict[str, Any]:
    """The Studio's check of one drop_config: every refusal, and the mass the rules weighed.

    `tons` is the loadout's real mass (body_mass), also when it is too heavy, and null when
    no body could be built; `max_tons` is the mech's own limit, or null without a known mech.
    """
    options = _resolve(options_or_documents)
    _record_value, problems, body = _checked(drop_config, options)
    tons: float | None = None
    max_tons: float | None = None
    mech = _mech_of(drop_config) if isinstance(drop_config, dict) else None
    if mech is not None and mech in options.get("mechs", {}):
        max_tons = MAX_MASS[MECH_ROSTER_INDEX[mech]]
        if body is not None:
            tons = body_mass(mech, body, options.get("_weapons_document"))
    return {"problems": problems, "tons": tons, "max_tons": max_tons}


def compile_loadout(drop_config: Any, options_or_documents: Any) -> list[Any] | None:
    """The player_loadout.zrd record for the drop_config, or None when it has no key
    that reaches the game. Raises LoadoutError naming the key when refused."""
    problems = shape_problems(drop_config)
    if problems:
        raise LoadoutError(problems[0])
    # Most maps set no loadout; they don't need the game's weapons and mechs read.
    if not any(key in drop_config for key in GAME_KEYS):
        return None
    record, problems = _compile(drop_config, _resolve(options_or_documents))
    if problems:
        raise LoadoutError(problems[0])
    return record
