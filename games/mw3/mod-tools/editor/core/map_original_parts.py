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

# The events that last for their run_time. The next event of the sequence waits for them
# (the handlers in runtime/mw3-re/src/gamez/zeffect/zeff_anim_events.cpp that return 1).
TIMED_EVENTS = frozenset(
    {
        "LightAnimation",
        "ObjectMotion",
        "ObjectMotionFromTo",
        "ObjectMotionSiScript",
        "ObjectOpacityFromTo",
        "ObjectConnector",
        "CameraFromTo",
        "FbfxColorFromTo",
        "FbfxCsinwaveFromTo",
    }
)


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


def _in_file_order(node: Any, children: list[int]) -> list[int]:
    """A node's children once each, the ones it lists itself first and in that order.

    The game searches a tree in this order, and only the first hit counts.
    """
    own = node.get("child_indices") if isinstance(node, dict) else None
    listed = [child for child in own if child in children] if isinstance(own, list) else []
    return list(dict.fromkeys(listed + children))


class _NodeTree:
    """Finds nodes the way the game's animations do.

    Evidence: fix_def, anim_find_node and anim_bind in
    runtime/mw3-re/src/gamez/zeffect/zeff_anim_init.cpp.
    """

    def __init__(self, nodes: list[Any]) -> None:
        self.nodes = nodes
        self.children = {
            index: _in_file_order(nodes[index], children)
            for index, children in map_scenery._node_children(nodes).items()
        }
        # The game puts each node it loads at the front of its list, so a search of the
        # whole world meets the last one first.
        self.by_name: dict[str, list[int]] = {}
        for index in range(len(nodes) - 1, -1, -1):
            node = nodes[index]
            if not isinstance(node, dict) or map_scenery.is_free_slot(node):
                continue
            if isinstance(node.get("name"), str):
                self.by_name.setdefault(node["name"], []).append(index)

    def first_below(self, root: int | None, name: str) -> int | None:
        """The first node with a name in a root's tree, parents before children."""
        visited: set[int] = set()
        pending = [] if root is None else [root]
        while pending:
            index = pending.pop()
            if index in visited or not isinstance(self.nodes[index], dict):
                continue
            visited.add(index)
            if self.nodes[index].get("name") == name:
                return index
            pending.extend(reversed(self.children.get(index, [])))
        return None


@dataclass(frozen=True)
class _Binding:
    """The node an animation definition belongs to, and its root at or below that node."""

    node: int | None
    root: int | None


def _bind_definitions(
    tree: _NodeTree, definitions: list[dict[str, Any]]
) -> dict[int, _Binding]:
    """Each definition's node, by the definition's id().

    Definitions that follow each other and name the same node take the nodes with that
    name in turn, and begin again when there are more definitions than nodes.
    """
    bindings: dict[int, _Binding] = {}
    previous_name: Any = None
    turn = 0
    for definition in definitions:
        name = definition.get("name")
        turn = turn + 1 if name == previous_name else 0
        previous_name = name
        same_named = tree.by_name.get(name, []) if isinstance(name, str) else []
        node = same_named[turn % len(same_named)] if same_named else None
        bindings[id(definition)] = _bind(tree, definition, node)
    return bindings


def _bind(tree: _NodeTree, definition: dict[str, Any], node: int | None) -> _Binding:
    root_name = definition.get("anim_root_name")
    if not isinstance(root_name, str) or root_name == definition.get("name"):
        return _Binding(node, node)
    root = tree.first_below(node, root_name)
    if root is None:
        in_world = tree.by_name.get(root_name, [])
        root = in_world[0] if in_world else None
    return _Binding(node, root)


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


def _is_delayed(event: dict[str, Any]) -> bool:
    """Whether an event waits for a start time. A start time of 0 is no wait."""
    start = event.get("start")
    if start is None:
        return False
    time = start.get("time") if isinstance(start, dict) else None
    return not (isinstance(time, (int, float)) and time <= 0)


def _takes_time(event_type: str | None, payload: Any) -> bool:
    """Whether the events after this one wait for it to end."""
    values = payload if isinstance(payload, dict) else {}
    if event_type == "CallAnimation":
        return values.get("wait_for_completion") is not None
    return event_type in TIMED_EVENTS and values.get("run_time") != 0


class _MissionStart:
    """Runs animations as far as they get at once, and keeps which nodes they show.

    Whatever can't be settled from the files (a later event, a branch, an animation that
    waits for the player to be near) changes no state. What it would set goes to `possible`
    as (node, state).
    """

    def __init__(
        self,
        tree: _NodeTree,
        definitions: list[dict[str, Any]],
        active: dict[int, bool],
        possible: set[tuple[int, bool]],
    ) -> None:
        self.tree = tree
        self.bindings = _bind_definitions(tree, definitions)
        # The game starts the first definition with the name it looks for.
        self.by_anim_name: dict[str, dict[str, Any]] = {}
        for definition in definitions:
            anim_name = definition.get("anim_name")
            if isinstance(anim_name, str):
                self.by_anim_name.setdefault(anim_name, definition)
        self.active = active
        self.possible = possible
        # What already ran in this start, so that animations that call each other end.
        self.already_run: set[tuple[Any, ...]] = set()

    def reset(self, definition: dict[str, Any], settled: bool = True) -> None:
        """Run a definition's reset events, when its reset time is set (-1 counts too)."""
        events = _reset_events(definition)
        if definition.get("reset_time") is not None and events:
            self._run_events(definition, self.bindings[id(definition)], events, settled)

    def start(self, definition: dict[str, Any]) -> None:
        """Start one definition, with everything it calls."""
        self.already_run = set()
        self._start(definition, self.bindings[id(definition)], True)

    def _start(self, definition: dict[str, Any], binding: _Binding, settled: bool) -> None:
        # Prerequisites depend on the other animations, and the two ways of execution on
        # where the player is.
        if definition.get("activ_prereqs"):
            settled = False
        key = (id(definition), binding, settled)
        if key in self.already_run:
            return
        self.already_run.add(key)
        events = _reset_events(definition)
        if definition.get("reset_time") is not None and events:
            self._run_events(definition, binding, events, settled)
        if definition.get("execution") not in (None, "None"):
            settled = False
        for sequence in _sequences(definition):
            # A start puts every sequence in its reset state (anim_prepare).
            state = sequence.get("reset_state", sequence.get("seq_state"))
            if state == "Initial":
                self._run_sequence(definition, binding, sequence, settled)

    def _run_sequence(
        self,
        definition: dict[str, Any],
        binding: _Binding,
        sequence: dict[str, Any],
        settled: bool,
    ) -> None:
        key = (id(sequence), binding, settled)
        events = sequence.get("events")
        if key in self.already_run or not isinstance(events, list):
            return
        self.already_run.add(key)
        self._run_events(definition, binding, events, settled)

    def _run_events(
        self,
        definition: dict[str, Any],
        binding: _Binding,
        events: list[Any],
        settled: bool,
    ) -> None:
        has_waited = False
        open_branches = 0
        for event in events:
            if not isinstance(event, dict):
                continue
            event_type, payload = _event_payload(event)
            has_waited = has_waited or _is_delayed(event)
            at_once = settled and not has_waited and open_branches == 0
            values = payload if isinstance(payload, dict) else {}
            if event_type == "If":
                open_branches += 1
            elif event_type == "Endif":
                open_branches = max(0, open_branches - 1)
            elif event_type == "ObjectActiveState":
                self._set_active(binding, values, at_once)
            elif event_type == "CallSequence":
                for sequence in _sequences(definition):
                    if sequence.get("name") == values.get("name"):
                        self._run_sequence(definition, binding, sequence, at_once)
                        break
            elif event_type == "CallAnimation":
                self._call(binding, values, at_once)
            elif event_type == "Loop":
                # The sequence starts again, so what follows comes later or never.
                has_waited = True
            has_waited = has_waited or _takes_time(event_type, payload)

    def _call(self, binding: _Binding, values: dict[str, Any], at_once: bool) -> None:
        name = values.get("name")
        called = self.by_anim_name.get(name) if isinstance(name, str) else None
        if called is None:
            return
        called_binding = self.bindings[id(called)]
        operand = values.get("operand_node")
        if operand is not None:
            # The called animation moves to another node before it starts (anim_bind).
            node, others = self._find(binding, operand)
            if node is None:
                return
            at_once = at_once and not others
            called_binding = _bind(self.tree, called, node)
        self._start(called, called_binding, at_once)

    def _set_active(self, binding: _Binding, values: dict[str, Any], at_once: bool) -> None:
        target, others = self._find(binding, values.get("node"))
        state = values.get("state")
        if target is None or not isinstance(state, bool):
            return
        self.possible.update((other, state) for other in others)
        if not at_once:
            self.possible.add((target, state))
            return
        if others:
            # If the game takes another one of them, this node keeps the state it had.
            self.possible.add((target, self.active.get(target, True)))
        self.active[target] = state

    def _find(self, binding: _Binding, name: Any) -> tuple[int | None, list[int]]:
        """An event's node, and the nodes with its name when the choice isn't certain.

        The game looks below the definition's root, then below its node, then takes the
        first one in the world. That last one depends on the order of loading, so it is
        only certain when there is no other.
        """
        if name == INPUT_NODE_NAME:
            return binding.node, []
        if not isinstance(name, str):
            return None, []
        for start in (binding.root, binding.node):
            found = self.tree.first_below(start, name)
            if found is not None:
                return found, []
        in_world = self.tree.by_name.get(name, [])
        if not in_world:
            return None, []
        return in_world[0], in_world if len(in_world) > 1 else []


def _sequences(definition: dict[str, Any]) -> list[dict[str, Any]]:
    sequences = definition.get("sequences")
    if not isinstance(sequences, list):
        return []
    return [sequence for sequence in sequences if isinstance(sequence, dict)]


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

    # a. Each node's own active flag is its state before any animation runs.
    active: dict[int, bool] = {}
    for index, node in enumerate(nodes):
        if not isinstance(node, dict) or map_scenery.is_free_slot(node):
            continue
        flags = _node_flags(node)
        active[index] = bool(flags["active"]) if "active" in flags else True
    possible: set[tuple[int, bool]] = set()
    tree = _NodeTree(nodes)
    mission = _MissionStart(tree, definitions, active, possible)

    # b. reset_state events of every definition whose reset_time is set (a
    #    negative time counts as set), in definition order.
    for definition in definitions:
        mission.reset(definition)

    # c. Events of every OnStartup definition, only those that happen at once.
    for definition in definitions:
        if definition.get("activation") == "OnStartup":
            mission.start(definition)

    # d. The game hides the parts named "destroyed". The mission's start animation runs
    #    after this, so it can still show one.
    for index in tree.by_name.get(DESTROYED_NAME, []):
        active[index] = False
    after_step_d = dict(active)

    # e. The events that happen at once of the mission's start animation.
    start_definition = _find_definition(
        definitions, f"start_single_player_m{mission_number}", "start_single_player"
    )
    if start_definition is not None:
        mission.start(start_definition)

    # Instant Action runs its own switch on a copy of the state after step d;
    # the nodes it shows differently are uncertain.
    ia_definition = _find_definition(
        definitions, f"switch_ia_m{mission_number}", "switch_ia"
    )
    if ia_definition is not None:
        instant_action = _MissionStart(tree, definitions, after_step_d, possible)
        instant_action.start(ia_definition)
        possible.update(after_step_d.items())

    # An event that would set what a node already has leaves nothing open.
    uncertain = {index for index, state in possible if state != active.get(index)}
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
    part is "floor" when the node and all its parents have altitude_surface and none of
    them is hidden.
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
        if index in states.hidden:
            if not uncertain:
                # Hidden at mission start: left out with its whole subtree.
                continue
            # Drawn, because it may show up, but nothing can stand on it at the start.
            ancestor_floor = False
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
