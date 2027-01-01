"""Which of a base operation's parts the game shows when a mission starts, and their meshes.

The Studio's map view draws only the parts flagged "terrain", but the game's original
buildings and the floors under them (towns, base yards) are other parts, so the preview
has holes and authors place objects inside buildings. This module replays the load
order the game itself uses — Missions::setup in runtime/mw3-re/src/mech3/mission.cpp
and anim_load (0x50ae60, runtime/mw3-re/docs/anim-postload.md) — far enough to know
which nodes are shown at mission start, then extracts those parts' meshes so the
preview can draw them too.

Everything here reads parsed GameZ/anim documents only and never touches the game
install. Damaged or missing fields are skipped, never a crash.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any

from . import extract_assets_3d, map_scenery

# A Lod part whose range starts above this many metres is a far-only detail level:
# the map preview draws the near level instead, so its subtree is left out.
LOD_MIN_RANGE = 5.0

# Preview coordinates are rounded to centimetres, like the welded terrain document.
COORDINATE_DECIMALS = 2

# Node name of the sky dome, which follows the camera and is not ground scenery.
HORIZON_NAME = "horizon"

# Node name of a wreck part, which the game hides at mission start.
DESTROYED_NAME = "destroyed"

# The runtime's INPUT_NODE event operand: the definition's own root node.
INPUT_NODE_NAME = "INPUT_NODE"


@dataclass(frozen=True)
class StartingStates:
    """Node indices the mission start leaves out, and the ones it cannot settle.

    `hidden` are the nodes not shown when the single-player mission starts.
    `uncertain` are the nodes whose state the start does not settle, or that
    Instant Action shows differently.
    """

    hidden: frozenset[int]
    uncertain: frozenset[int]


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _node_flags(node: dict[str, Any]) -> dict[str, Any]:
    flags = node.get("flags")
    return flags if isinstance(flags, dict) else {}


class _NodeNames:
    """Finds nodes by name. There are thousands of events, so the nodes are read once."""

    def __init__(self, nodes: list[Any]) -> None:
        self.nodes = nodes
        self.children = map_scenery._node_children(nodes)
        self.by_name: dict[str, list[int]] = {}
        for index, node in enumerate(nodes):
            if isinstance(node, dict) and isinstance(node.get("name"), str):
                self.by_name.setdefault(node["name"], []).append(index)

    def below(self, root: int, name: str) -> list[int]:
        """The nodes with a name among a root and everything below it."""
        return [
            index
            for index in _subtree_indices(self.nodes, self.children, root)
            if self.nodes[index].get("name") == name
        ]


def _subtree_indices(
    nodes: list[Any], children: dict[int, list[int]], root: int
) -> list[int]:
    """A root and every node below it, each visited once, in walk order."""
    indices: list[int] = []
    visited: set[int] = set()
    pending = [root]
    while pending:
        index = pending.pop()
        if not _is_int(index) or not 0 <= index < len(nodes) or index in visited:
            continue
        visited.add(index)
        node = nodes[index]
        if not isinstance(node, dict):
            continue
        indices.append(index)
        pending.extend(children.get(index, []))
    return indices


def _event_payload(event: dict[str, Any]) -> tuple[str | None, Any]:
    """One event's (type, data), or (None, None) when damaged.

    unzbd writes an event as {"start": ..., "data": {"<Type>": {...}}}; def files
    in the cache also appear with the type as the event's only key beside "start".
    """
    data = event.get("data")
    if isinstance(data, dict) and len(data) == 1:
        event_type, payload = next(iter(data.items()))
        return event_type, payload
    for key, value in event.items():
        if key in ("start", "data"):
            continue
        return key, value
    return None, None


def _resolve_event_node(
    names: _NodeNames, definition: dict[str, Any], event_node: Any
) -> tuple[list[int], list[int]]:
    """Resolve an event's node name to node indices.

    The game looks the name up below each node that carries the definition's own
    name (there can be several roots, and the event applies to each). Only when
    nothing is found there does it fall back to the whole world, and then only
    when exactly one node has the name. Returns (targets, uncertain): uncertain
    holds the world-wide candidates when that fallback does not apply.
    """
    if not isinstance(event_node, str) or not event_node:
        return [], []
    root_name = definition.get("name")
    roots = names.by_name.get(root_name, []) if isinstance(root_name, str) else []
    if event_node == INPUT_NODE_NAME:
        # INPUT_NODE names the definition's own root node, not a child of it.
        return list(roots), []
    targets = [index for root in roots for index in names.below(root, event_node)]
    if targets:
        return list(dict.fromkeys(targets)), []
    world_candidates = names.by_name.get(event_node, [])
    if len(world_candidates) == 1:
        return list(world_candidates), []
    # Found nowhere, or found several times outside the definition's roots: the
    # event is ignored and its candidates are marked uncertain.
    return [], list(world_candidates)


def _run_events(
    names: _NodeNames,
    by_anim_name: dict[str, list[dict[str, Any]]],
    definition: dict[str, Any],
    events: list[Any],
    active: dict[int, bool],
    uncertain: set[int],
    visited: set[str],
) -> None:
    """Run one event list the way the game runs it at load: the at-once events.

    An event happens at once when its "start" is null and no earlier event of the
    same sequence has a start time. A later ObjectActiveState does not change the
    start state, but its node is added to `uncertain`.
    """
    seen_start = False
    for event in events:
        if not isinstance(event, dict):
            continue
        payload_type, payload = _event_payload(event)
        start = event.get("start")
        at_once = start is None and not seen_start
        if start is not None:
            seen_start = True
        if payload_type == "ObjectActiveState" and isinstance(payload, dict):
            targets, candidates = _resolve_event_node(names, definition, payload.get("node"))
            uncertain.update(candidates)
            if not at_once:
                uncertain.update(targets)
                continue
            state = payload.get("state")
            if isinstance(state, bool):
                for target in targets:
                    active[target] = state
        elif payload_type == "CallAnimation" and at_once and isinstance(payload, dict):
            # Follow the called animation by anim_name; each definition runs at
            # most once per start, so a loop ends.
            name = payload.get("name")
            if isinstance(name, str) and name not in visited:
                for called in by_anim_name.get(name, ()):
                    _run_start(names, by_anim_name, called, active, uncertain, visited)


def _run_start(
    names: _NodeNames,
    by_anim_name: dict[str, list[dict[str, Any]]],
    definition: dict[str, Any],
    active: dict[int, bool],
    uncertain: set[int],
    visited: set[str],
) -> None:
    """Run the at-once events of one definition's Initial sequences (one start)."""
    if not isinstance(definition, dict):
        return
    anim_name = definition.get("anim_name")
    if isinstance(anim_name, str):
        visited.add(anim_name)
    sequences = definition.get("sequences")
    if not isinstance(sequences, list):
        return
    for sequence in sequences:
        if not isinstance(sequence, dict) or sequence.get("seq_state") != "Initial":
            continue
        events = sequence.get("events")
        if isinstance(events, list):
            _run_events(names, by_anim_name, definition, events, active, uncertain, visited)


def _reset_events(definition: dict[str, Any]) -> list[Any] | None:
    """A definition's reset_state event list, or None when it has none."""
    reset = definition.get("reset_state")
    events = reset.get("events") if isinstance(reset, dict) else reset
    return events if isinstance(events, list) else None


def _find_definition(
    definitions: list[dict[str, Any]], *wanted_names: str
) -> dict[str, Any] | None:
    """The definition anim_start names, matched by anim_name, then by name."""
    for wanted in wanted_names:
        for definition in definitions:
            if definition.get("anim_name") == wanted:
                return definition
    for wanted in wanted_names:
        for definition in definitions:
            if definition.get("name") == wanted:
                return definition
    return None


def starting_states(
    nodes: list[Any], definitions: list[Any], mission_number: int
) -> StartingStates:
    """Which nodes the game shows when the single-player mission starts.

    The order is the game's load order (Missions::setup and anim_load):
    each node's own flags.active, then the reset_state events of every
    definition with a reset time, then the OnStartup definitions' at-once
    events, then "destroyed" parts, then the mission's start animation.
    """
    if not isinstance(nodes, list):
        nodes = []
    if not isinstance(definitions, list):
        definitions = []
    definitions = [item for item in definitions if isinstance(item, dict)]
    by_anim_name: dict[str, list[dict[str, Any]]] = {}
    for definition in definitions:
        anim_name = definition.get("anim_name")
        if isinstance(anim_name, str):
            by_anim_name.setdefault(anim_name, []).append(definition)

    # a. Each node's own active flag is its state before any animation runs.
    active: dict[int, bool] = {}
    for index, node in enumerate(nodes):
        if not isinstance(node, dict):
            continue
        flags = _node_flags(node)
        active[index] = bool(flags["active"]) if "active" in flags else True
    uncertain: set[int] = set()
    names = _NodeNames(nodes)

    # b. reset_state events of every definition whose reset_time is set (a
    #    negative time counts as set), in definition order.
    for definition in definitions:
        if definition.get("reset_time") is None:
            continue
        events = _reset_events(definition)
        if events:
            _run_events(names, by_anim_name, definition, events, active, uncertain, set())

    # c. Events of every OnStartup definition, only those that happen at once.
    for definition in definitions:
        if definition.get("activation") == "OnStartup":
            _run_start(names, by_anim_name, definition, active, uncertain, set())

    # d. The game hides the parts named "destroyed". The mission's start animation runs
    #    after this, so it can still show one.
    for index in names.by_name.get(DESTROYED_NAME, []):
        active[index] = False
    after_step_d = dict(active)

    # e. The events that happen at once of the mission's start animation.
    start_definition = _find_definition(
        definitions, f"start_single_player_m{mission_number}", "start_single_player"
    )
    if start_definition is not None:
        _run_start(names, by_anim_name, start_definition, active, uncertain, set())

    # Instant Action runs its own switch on a copy of the state after step d;
    # the nodes it shows differently are uncertain.
    ia_definition = _find_definition(
        definitions, f"switch_ia_m{mission_number}", "switch_ia"
    )
    if ia_definition is not None:
        ia_active = dict(after_step_d)
        _run_start(names, by_anim_name, ia_definition, ia_active, set(), set())
        for index, value in ia_active.items():
            if value != active.get(index):
                uncertain.add(index)

    hidden = {index for index, value in active.items() if not value}
    return StartingStates(frozenset(hidden), frozenset(uncertain))


def _node_model(node: dict[str, Any], models: list[Any]) -> dict[str, Any] | None:
    model_index = node.get("model_index")
    if not _is_int(model_index) or not 0 <= model_index < len(models):
        return None
    model = models[model_index]
    return model if isinstance(model, dict) else None


def _add_part(
    name: str,
    model: dict[str, Any],
    rows: list[list[float]],
    translation: list[float],
    water_materials: frozenset[int],
    uncertain: bool,
    floor: bool,
    vertices: list[list[float]],
    faces: list[list[int]],
    parts: list[dict[str, Any]],
) -> None:
    """Append one node's model as a part: its triangles, welded within the part only."""
    polygons = model.get("polygons")
    if not isinstance(polygons, list) or not polygons:
        return
    model_vertices = model.get("vertices")
    if not isinstance(model_vertices, list):
        model_vertices = []
    first_face = len(faces)
    face_count = 0
    # Vertices are welded only within a part, so two parts never share a corner.
    weld: dict[tuple[float, float, float], int] = {}
    part_points: list[list[float]] = []
    for polygon in polygons:
        if not isinstance(polygon, dict):
            continue
        if map_scenery._first_material(polygon) in water_materials:
            continue
        corners = polygon.get("vertex_indices")
        if not isinstance(corners, list) or not corners:
            continue
        if any(not _is_int(corner) or not 0 <= corner < len(model_vertices) for corner in corners):
            continue
        # The polygon's corners in world space; a damaged vertex empties the list.
        world_corners: list[tuple[float, float, float]] = []
        for corner in corners:
            point = map_scenery._vec3_values(model_vertices[corner])
            if point is None:
                world_corners = []
                break
            world_corners.append(map_scenery._apply_transform(rows, translation, point))
        if not world_corners:
            continue
        polygon_flags = polygon.get("flags")
        is_strip = (
            bool(polygon_flags.get("tri_strip")) if isinstance(polygon_flags, dict) else False
        )
        # Triangles of corner positions, as map_assets does, because a vertex can
        # carry different data in each polygon.
        for triangle in extract_assets_3d.polygon_triangles(range(len(corners)), is_strip):
            face: list[int] = []
            for position in triangle:
                world = world_corners[position]
                key = tuple(round(value, COORDINATE_DECIMALS) for value in world)
                if key not in weld:
                    weld[key] = len(vertices)
                    vertices.append([key[0], key[1], key[2]])
                    part_points.append([key[0], key[1], key[2]])
                face.append(weld[key])
            if len(face) == 3:
                faces.append(face)
                face_count += 1
    if not part_points:
        return  # Only water or damaged polygons: there is nothing to show.
    bounds = [
        [min(point[axis] for point in part_points) for axis in range(3)],
        [max(point[axis] for point in part_points) for axis in range(3)],
    ]
    parts.append(
        {
            "name": name,
            "first_face": first_face,
            "face_count": face_count,
            "uncertain": uncertain,
            "floor": floor,
            "bounds": bounds,
        }
    )


def original_parts(
    nodes: list[Any],
    models: list[Any],
    materials: list[Any],
    states: StartingStates,
) -> dict[str, Any]:
    """The parts of a base world the mission start shows, as one document.

    The walk from node 0 follows the child links and composes each node's Object3d
    placement onto its parent's, visiting each node once. A hidden node is left out
    with its children unless it is uncertain; terrain-flagged nodes are not drawn
    themselves (terrain.json already has them) but their children are walked; a
    "horizon" subtree is left out; polygons with a water material are left out. A
    part is "floor" when the node and all its parents have altitude_surface.
    """
    vertices: list[list[float]] = []
    faces: list[list[int]] = []
    parts: list[dict[str, Any]] = []
    if not isinstance(nodes, list):
        nodes = []
    if not isinstance(models, list):
        models = []
    if not isinstance(materials, list):
        materials = []
    if not isinstance(states, StartingStates):
        states = StartingStates(frozenset(), frozenset())
    water_materials = map_scenery.water_material_indexes(materials)
    children = map_scenery._node_children(nodes)
    visited: set[int] = set()
    identity = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]
    # Each entry: node index, its parent's world rotation and translation, whether an
    # ancestor is uncertain, and whether all its parents so far have altitude_surface.
    stack: list[tuple[int, list[list[float]], list[float], bool, bool]] = [
        (0, identity, [0.0, 0.0, 0.0], False, True)
    ]
    while stack:
        index, rows, translation, ancestor_uncertain, ancestor_floor = stack.pop()
        if not 0 <= index < len(nodes) or index in visited:
            continue
        visited.add(index)
        node = nodes[index]
        if not isinstance(node, dict):
            continue
        name = node.get("name")
        name = name if isinstance(name, str) else ""
        if name == HORIZON_NAME:
            continue
        lod_minimum = map_scenery._lod_range_min(node)
        if lod_minimum is not None and lod_minimum > LOD_MIN_RANGE:
            continue
        uncertain = ancestor_uncertain or index in states.uncertain
        if index in states.hidden and not uncertain:
            # Hidden at mission start: left out with its whole subtree.
            continue
        transform = map_scenery._extract_node_transform(node)
        if transform is None:
            continue  # As in the builder's ground: a damaged transform leaves it out.
        rows, translation = map_scenery._compose(
            rows, translation, *map_scenery._object3d_local_matrix(transform)
        )
        flags = _node_flags(node)
        if index == 0:
            # The world root is not itself a part, so its own flags do not gate
            # the floor of the parts below it.
            floor = ancestor_floor
        else:
            floor = ancestor_floor and bool(flags.get("altitude_surface"))
        model = _node_model(node, models)
        if model is not None and not flags.get("terrain"):
            _add_part(
                name,
                model,
                rows,
                translation,
                water_materials,
                uncertain,
                floor,
                vertices,
                faces,
                parts,
            )
        for child in reversed(children.get(index, [])):
            stack.append((child, rows, translation, uncertain, floor))
    return {"vertices": vertices, "faces": faces, "parts": parts}
