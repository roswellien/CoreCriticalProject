"""A map's own start and nav points, written into the base world's reader records.

Everything here works on JSON that mech3ax exported from a reader archive; no function
reads or writes a file. Such a document is a list with one record in it, and a record is a
flat list of names and values: [["player", [...], "stealth", [...]]].
"""

from __future__ import annotations

import copy
import re
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from typing import Any

from .environment import EnvironmentConfig, validate_environment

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
NODE_KIND = 12  # The first value of every nav point and region corner in the original files.

# The region around the base's start. Standing in it sets off the mission's opening events.
START_REGION = "reg_p1"
# The player is warned outside the first region and loses the mission outside the second. A
# widened one leaves this much room around the map's points, in metres, so the warning is first.
# On c4b it's the other way round: there the player must not go into either region.
BOUNDARY_MARGINS = {"reg_inside_": 200.0, "reg_outside_": 600.0}

# Places in one entry of the player's `vlist`. Such an entry gives a valve a new value when the
# player is inside, or outside, a region.
NEW_VALUE = 0
WHEN_INSIDE = 8
REGION_NAME = 9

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

    The yaw is the project's own, in degrees: a mech turns the same way as scenery does,
    and both face -z at 0 and -x at 90. Everything else of both records stays, such as the
    player's valve regions.
    """
    record = _record(document)
    for name in ("player", "stealth"):
        place = _value_place(record, name)
        start = record[place] if place is not None else None
        if not isinstance(start, list) or len(start) < 3 or not isinstance(start[1], list):
            raise RecordError(f"{name!r} has no start position")
        start[1] = list(position)
        start[2] = yaw


def stored_text(text: str) -> str:
    """An authored line as the records hold it.

    The game finds a field by searching every string of a record, the texts included: a
    goal described as just "salvage" would be taken for that field. No field's name has a
    space, so an invisible one at the end keeps a one-word text apart.
    """
    return text if " " in text else text + " "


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
                NODE_KIND,
                list(point.position),
                next_point,
                "name",
                [stored_text(point.name)],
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


def _corners(region: Any) -> list[Position]:
    record = _record(region)
    return [
        value[1]
        for name, value in zip(record[::2], record[1::2], strict=True)
        if str(name).startswith("node_")
    ]


def _set_corners(region: Any, corners: list[Position]) -> None:
    record = _record(region)
    header: list[Any] = []
    for name, value in zip(record[::2], record[1::2], strict=True):
        if not str(name).startswith("node_"):
            header += [name, value]
    nodes: list[Any] = []
    for number, corner in enumerate(corners):
        # Each corner names the next one, and the last names the first.
        following = (number + 1) % len(corners)
        nodes += [f"node_{number:02d}", [NODE_KIND, list(corner), [following]]]
    record[:] = header + nodes


def _side(first: Position, second: Position, point: Position) -> float:
    """Above 0 on the inner side of a region's edge, below 0 outside, seen from above."""
    return (point[0] - first[0]) * (second[2] - first[2]) - (point[2] - first[2]) * (
        second[0] - first[0]
    )


def _contains(corners: list[Position], point: Position) -> bool:
    """Whether a region holds a point, by the game's own test: inside every edge.

    So a region can't have dents, and its corners must go round in the order `_hull` returns.
    Evidence: RegionEdge::outside and EdgeNet::inside in the runtime's zainet_region.cpp.
    """
    following = corners[1:] + corners[:1]
    return all(
        _side(first, second, point) >= 0
        for first, second in zip(corners, following, strict=True)
    )


def _hull(points: list[Position]) -> list[Position]:
    """The smallest region that holds every point."""

    def half(ordered: list[Position]) -> list[Position]:
        kept: list[Position] = []
        for point in ordered:
            while len(kept) >= 2 and _side(kept[-2], kept[-1], point) <= 0:
                kept.pop()
            kept.append(point)
        return kept[:-1]

    ordered = sorted(points, key=lambda point: (point[0], point[2]))
    return half(ordered) + half(ordered[::-1])


def _widen_region(region: Any, points: Sequence[Position], margin: float) -> None:
    """Widen a region that lacks the margin around one of the points.

    The margin counts for a point just inside the edge too. Otherwise the warning region could
    grow past the edge of the one that loses the mission.
    """
    corners = _corners(region)
    around = [
        [x + side_x * margin, y, z + side_z * margin]
        for x, y, z in points
        for side_x in (-1, 1)
        for side_z in (-1, 1)
    ]
    if all(_contains(corners, corner) for corner in around):
        return
    _set_corners(region, _hull(corners + around))


def _move_region(region: Any, old: Position, new: Position) -> None:
    """Move a region by as much as the start moves."""
    moved = [
        [corner[axis] + new[axis] - old[axis] for axis in range(3)] for corner in _corners(region)
    ]
    _set_corners(region, moved)


def _refuse_points_inside(region: Any, points: Sequence[Position]) -> None:
    corners = _corners(region)
    for point in points:
        if _contains(corners, point):
            raise RecordError(
                f"the start or nav point at x {point[0]:.0f}, z {point[2]:.0f} lies where the "
                "base mission warns the player or is lost; move it away from there"
            )


def _player_watches(aiv: Any) -> tuple[list[str], set[str]]:
    """The regions the player's record watches, and those that set their valve on entering."""
    record = _record(aiv)
    place = _value_place(record, "player")
    player = record[place] if place is not None else []
    watches = player[player.index("vlist") + 1] if "vlist" in player else None
    regions: list[str] = []
    entered: set[str] = set()
    for watch in watches or []:
        name = watch[REGION_NAME]
        if not isinstance(name, str):
            continue  # This entry watches something else, not a region.
        if name not in regions:
            regions.append(name)
        if watch[NEW_VALUE] == 1 and watch[WHEN_INSIDE] == 1:
            entered.add(name)
    return regions, entered


def _fit_region(
    region: Any,
    name: str,
    sets_on_entering: bool,
    base_start: Position,
    start: Position | None,
    points: list[Position],
) -> None:
    """Make one region of the base mission suit the map's own start and points."""
    if name == START_REGION:
        if start is not None and _contains(_corners(region), base_start):
            _move_region(region, base_start, start)
        return
    for prefix, margin in BOUNDARY_MARGINS.items():
        if not name.startswith(prefix):
            continue
        if sets_on_entering:
            # The other way round, as on c4b: the player must stay out of this region.
            _refuse_points_inside(region, points)
        else:
            _widen_region(region, points, margin)


# Ours (#1019): world.zrd is also read by Original lighting and older runtimes.
def write_map_lighting(document: Any, lighting: EnvironmentConfig, world_far: float) -> None:
    """Change only sun orientation and fog in each mission and Instant Action block."""
    validate_environment(lighting)
    if type(world_far) not in (int, float) or not 0.0 < world_far <= 1000000.0:
        raise RecordError("the world's camera has no finite positive far range")
    distance = min(lighting.fog_distance, world_far)

    def set_value(record: list[Any], name: str, value: Any) -> None:
        place = _value_place(record, name)
        if place is None:
            record.extend([name, value])
        else:
            record[place] = value

    record = _record(document)
    changed = False
    for name, block in zip(record[::2], record[1::2], strict=True):
        if not isinstance(name, str) or re.fullmatch(r"(?:m|ia)\d+", name) is None:
            continue
        _record([block])
        for field_name in ("sun", "fog"):
            place = _value_place(block, field_name)
            if place is None:
                block.extend([field_name, []])
            else:
                _record([block[place]])
        sun = block[_value_place(block, "sun")]
        # Light.c transforms -Z into the outgoing ray; sun_lighting uses its opposite.
        set_value(sun, "orientation", [-lighting.elevation, 90.0 - lighting.azimuth, 0.0])
        fog = block[_value_place(block, "fog")]
        set_value(fog, "color", list(lighting.haze_color))
        for range_name in ("range", "hwrange"):
            set_value(fog, range_name, [distance * 0.5, distance])
        # A missing node must still be a string for the original's sky lookup.
        if _value_place(fog, "node") is None:
            set_value(fog, "node", [""])
        if _value_place(fog, "altitude") is None:
            set_value(fog, "altitude", [0.0, 100.0])
        if _value_place(fog, "state") is None:
            set_value(fog, "state", [1])
        changed = True
    if not changed:
        raise RecordError("world.zrd has no mission or Instant Action blocks")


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

    authored = ([start] if start is not None else []) + [point.position for point in points]
    for archive, waynet, block in missions:
        aiv = load(archive, "aiv.zrd")
        record = _record(aiv)
        place = _value_place(record, "player")
        if place is None:
            raise RecordError(f"{archive}.zbd, aiv.zrd: 'player' is missing")
        try:
            base_start = record[place][1]
            regions, entered = _player_watches(aiv)
        except (IndexError, TypeError, ValueError) as error:
            raise RecordError(
                f"{archive}.zbd, aiv.zrd: the player's record isn't as expected"
            ) from error
        for region in regions:
            if region != START_REGION and not region.startswith(tuple(BOUNDARY_MARGINS)):
                continue
            change(
                archive,
                f"{region}.zrd",
                lambda document, name=region, old=base_start, entered=entered: _fit_region(
                    document, name, name in entered, old, start, authored
                ),
            )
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
