"""A map's own start and nav points, written into the base world's reader records.

Everything here works on JSON that mech3ax exported from a reader archive; no function
reads or writes a file. Such a document is a list with one record in it, and a record is a
flat list of names and values: [["player", [...], "stealth", [...]]].
"""

from __future__ import annotations

import copy
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from typing import Any

# The game finds a nav point's spoken line by its auxname: "nav" plus the name. It has lines
# for the first five; the others are silent.
NAV_AUXNAMES = (
    "Able",
    "Baker",
    "Charlie",
    "Dog",
    "Echo",
    "Foxtrot",
    "Golf",
    "Hotel",
    "India",
    "Juliet",
)
MAX_NAV_POINTS = len(NAV_AUXNAMES)
NAV_NODE_KIND = 12  # The first value of every nav point in the original files.

# A record the pack adds to an archive's manifest: the same flags as the archive's
# own records, our comment, and a fixed datetime so a build repeats byte for byte.
MADE_BY_MOD_STUDIO = "Made by Mod Studio"
MADE_DATETIME = "2000-01-01T00:00:00.00Z"

Position = list[float]


class RecordError(Exception):
    """A base record that doesn't have the form the game's own files have."""


@dataclass(frozen=True)
class NavPoint:
    """One authored nav point; the HUD shows its name."""

    name: str
    position: Position


def _record(document: Any) -> list[Any]:
    """The one record of a document, for changing in place."""
    if (
        not isinstance(document, list)
        or len(document) != 1
        or not isinstance(document[0], list)
        or len(document[0]) % 2 != 0
    ):
        raise RecordError("the file doesn't hold one record of names and values")
    return document[0]


def _value_place(record: list[Any], name: str) -> int | None:
    """Where the value of a name lies in a record."""
    for place in range(0, len(record) - 1, 2):
        if record[place] == name:
            return place + 1
    return None


def move_player_start(document: Any, position: Position, yaw: float) -> None:
    """Put the player and the free camera, `stealth`, of an aiv.zrd at a position.

    The yaw is the project's own: a mech turns the same way as scenery does. Everything
    else of both records stays, such as the player's valve regions.
    """
    record = _record(document)
    for name in ("player", "stealth"):
        place = _value_place(record, name)
        start = record[place] if place is not None else None
        if not isinstance(start, list) or len(start) < 3 or not isinstance(start[1], list):
            raise RecordError(f"{name!r} has no start position")
        start[1] = list(position)
        start[2] = yaw


def write_nav_points(
    document: Any, start: Position | None, points: Sequence[NavPoint]
) -> set[str]:
    """Replace the nav points of a waynet, and return the auxnames that are gone.

    The first point of a waynet, node_00, is the mission's start. Without points, the base
    world's own stay.
    """
    if len(points) > MAX_NAV_POINTS:
        raise RecordError(f"there is room for {MAX_NAV_POINTS} nav points")
    record = _record(document)
    place = _value_place(record, "node_00")
    first = record[place] if place is not None else None
    if not isinstance(first, list) or len(first) < 3:
        raise RecordError("'node_00', the start, is missing")
    if start is not None:
        first[1] = list(start)
    if not points:
        return set()

    first[2] = [1]  # A point names the next one; the last has none.
    header: list[Any] = []
    old_names: set[str] = set()
    for index in range(0, len(record), 2):
        name, value = record[index], record[index + 1]
        if not str(name).startswith("node_"):
            header += [name, value]
        elif name != "node_00" and "auxname" in value:
            old_names.add(value[value.index("auxname") + 1][0])
    nodes: list[Any] = ["node_00", first]
    for number, point in enumerate(points, start=1):
        next_point = [number + 1] if number < len(points) else None
        nodes += [
            f"node_{number:02d}",
            [
                NAV_NODE_KIND,
                list(point.position),
                next_point,
                "name",
                [point.name],
                "auxname",
                [NAV_AUXNAMES[number - 1]],
            ],
        ]
    record[:] = header + nodes
    return old_names - set(NAV_AUXNAMES[: len(points)])


def drop_nav_names(document: Any, block: str, gone: set[str]) -> None:
    """Take nav points that no longer exist out of one mission's objectives.

    An objective's `nav` only marks it on the nav display, so the objective itself stays.
    """
    record = _record(document)
    place = _value_place(record, block)
    if place is not None:
        _drop_nav_names_inside(record[place], gone)


def _drop_nav_names_inside(value: Any, gone: set[str]) -> None:
    if not isinstance(value, list):
        return
    place = 0
    while place < len(value):
        following = value[place + 1] if place + 1 < len(value) else None
        if value[place] == "nav" and isinstance(following, list) and following[:1]:
            if following[0] in gone:
                del value[place : place + 2]
                continue
        _drop_nav_names_inside(value[place], gone)
        place += 1


def add_manifest_entry(manifest: Any, name: str) -> bool:
    """List a new record in an archive's manifest, once, last. False when it was listed.

    A record the manifest does not list is not packed, so a record the pack adds
    (player_loadout.zrd) needs an entry: the same flags as the archive's own
    records, the comment "Made by Mod Studio", and a fixed datetime, so that a
    build repeats byte for byte.
    """
    if not isinstance(manifest, list):
        raise RecordError("the manifest is not a list")
    for entry in manifest:
        if isinstance(entry, dict) and entry.get("name") == name:
            return False
    flags = 0
    for entry in manifest:
        if isinstance(entry, dict) and isinstance(entry.get("flags"), int):
            flags = entry["flags"]
            break
    manifest.append(
        {
            "name": name,
            "flags": flags,
            "info": {"Valid": {"comment": MADE_BY_MOD_STUDIO, "datetime": MADE_DATETIME}},
        }
    )
    return True


def plan_edits(
    load: Callable[[str, str], Any],
    *,
    mission_number: int,
    has_instant_action: bool,
    start: Position | None,
    yaw: float,
    points: Sequence[NavPoint],
) -> dict[str, dict[str, Any]]:
    """The changed documents of each reader archive: archive -> document name -> document.

    `load(archive, document)` returns one base document, such as ("reader", "objectives.zrd").
    Archives without a change are left out, so that they can stay the base's own files.
    """
    missions = [(f"readerm{mission_number}", f"waynet_{mission_number}.zrd", f"m{mission_number}")]
    if has_instant_action:
        missions.append(("readeria1", "waynet_ia1.zrd", "ia1"))

    edits: dict[str, dict[str, Any]] = {}
    if start is None and not points:
        return edits

    def change(archive: str, name: str, edit: Callable[[Any], Any]) -> Any:
        """Edit a copy of a document, and keep it when it became different."""
        base = edits.get(archive, {}).get(name)
        if base is None:
            base = load(archive, name)
        edited = copy.deepcopy(base)
        try:
            result = edit(edited)
        except RecordError as error:
            raise RecordError(f"{archive}.zbd, {name}: {error}") from error
        if edited != base:
            edits.setdefault(archive, {})[name] = edited
        return result

    for archive, waynet, block in missions:
        if start is not None:
            change(archive, "aiv.zrd", lambda document: move_player_start(document, start, yaw))
        gone = change("reader", waynet, lambda document: write_nav_points(document, start, points))
        if gone:
            change(
                "reader",
                "objectives.zrd",
                lambda document, block=block, gone=gone: drop_nav_names(document, block, gone),
            )
    return edits
