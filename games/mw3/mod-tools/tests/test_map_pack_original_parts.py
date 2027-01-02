"""Asset-free tests for map_original_parts: mission-start states and the parts document.

The scenes here are synthetic GameZ nodes and animation definitions only; no game
file is read. The load order under test is the game's own (Missions::setup and
anim_load, see runtime/mw3-re/src/mech3/mission.cpp and docs/anim-postload.md).
"""

from __future__ import annotations

import math
import sys
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
for _import_dir in (str(MOD_TOOLS_DIR), str(TESTS_DIR)):
    if _import_dir not in sys.path:
        sys.path.insert(0, _import_dir)

from editor.core.map_original_parts import (  # noqa: E402
    StartingStates,
    original_parts,
    starting_states,
)


def world(children: list[int]) -> dict:
    return {
        "name": "World",
        "flags": {"active": True},
        "model_index": -1,
        "parent_indices": [],
        "child_indices": list(children),
        "data": {
            "World": {
                "area": {"left": -100.0, "right": 100.0, "top": 100.0, "bottom": -100.0}
            }
        },
    }


def node(
    name: str,
    *,
    model_index: int = -1,
    children: list[int] = (),
    parents: tuple[int, ...] = (0,),
    active: bool = True,
    terrain: bool = False,
    altitude_surface: bool = False,
    transform: object = "Initial",
    data: object = None,
) -> dict:
    return {
        "name": name,
        "flags": {
            "active": active,
            "terrain": terrain,
            "altitude_surface": altitude_surface,
        },
        "model_index": model_index,
        "parent_indices": list(parents),
        "child_indices": list(children),
        "data": {"Object3d": {"transform": transform}} if data is None else data,
    }


def placed(
    tx: float = 0.0,
    ty: float = 0.0,
    tz: float = 0.0,
    rx: float = 0.0,
    ry: float = 0.0,
    rz: float = 0.0,
    sx: float = 1.0,
    sy: float = 1.0,
    sz: float = 1.0,
) -> dict:
    return {
        "RotateTranslateScale": {
            "translate": {"x": tx, "y": ty, "z": tz},
            "rotate": {"x": rx, "y": ry, "z": rz},
            "scale": {"x": sx, "y": sy, "z": sz},
        }
    }


def tri_model() -> dict:
    """One triangle with corners on the axes, so transforms are easy to check."""
    return {
        "vertices": [
            {"x": 1.0, "y": 0.0, "z": 0.0},
            {"x": 0.0, "y": 1.0, "z": 0.0},
            {"x": 0.0, "y": 0.0, "z": 1.0},
        ],
        "polygons": [{"vertex_indices": [0, 1, 2], "materials": []}],
    }


def two_quad_model(water_first: bool = False) -> dict:
    """Two quads sharing an edge; the first can carry a water material."""
    polygons = [
        {"vertex_indices": [0, 1, 2, 3], "materials": [{"material_index": 0}]},
        {"vertex_indices": [0, 3, 4, 5], "materials": []},
    ]
    if not water_first:
        polygons.reverse()
    return {
        "vertices": [
            {"x": 0.0, "y": 0.0, "z": 0.0},
            {"x": 2.0, "y": 0.0, "z": 0.0},
            {"x": 2.0, "y": 0.0, "z": 2.0},
            {"x": 0.0, "y": 0.0, "z": 2.0},
            {"x": 4.0, "y": 0.0, "z": 2.0},
            {"x": 4.0, "y": 0.0, "z": 4.0},
        ],
        "polygons": polygons,
    }


def a_definition(
    name: str,
    anim_name: str | None = None,
    *,
    activation: str = "OnCall",
    reset_time: object = None,
    reset_events: list | None = None,
    sequences: list | None = None,
) -> dict:
    definition = {
        "name": name,
        "anim_name": anim_name if anim_name is not None else name,
        "anim_root_name": name,
        "activation": activation,
        "reset_time": reset_time,
        "sequences": [] if sequences is None else sequences,
    }
    if reset_events is not None:
        definition["reset_state"] = {"pointer": 1, "events": reset_events}
    return definition


def a_sequence(events: list, seq_state: str = "Initial") -> dict:
    return {
        "name": "seq",
        "seq_state": seq_state,
        "reset_state": "Initial",
        "pointer": 0,
        "events": events,
    }


def active_event(node_name: str, state: bool, start: object = None) -> dict:
    event = {"ObjectActiveState": {"node": node_name, "state": state}}
    if start is not None:
        event["start"] = start
    return event


def call_event(anim_name: str, start: object = None) -> dict:
    event = {"CallAnimation": {"name": anim_name}}
    if start is not None:
        event["start"] = start
    return event


def no_states() -> StartingStates:
    return StartingStates(frozenset(), frozenset())


class StartingStatesTests(unittest.TestCase):
    def test_step_a_uses_each_nodes_own_active_flag(self) -> None:
        nodes = [world([1, 2]), node("shown"), node("hidden_part", active=False)]
        states = starting_states(nodes, [], 1)
        self.assertEqual(states.hidden, frozenset({2}))
        self.assertEqual(states.uncertain, frozenset())

    def test_step_b_runs_reset_state_events_in_definition_order(self) -> None:
        nodes = [world([1]), node("target")]
        first = a_definition(
            "first", reset_time=10.0, reset_events=[active_event("target", False)]
        )
        second = a_definition(
            # A negative reset time still counts as set.
            "second", reset_time=-99, reset_events=[active_event("target", True)]
        )
        states = starting_states(nodes, [first, second], 1)
        self.assertEqual(states.hidden, frozenset())
        states = starting_states(nodes, [second, first], 1)
        self.assertEqual(states.hidden, frozenset({1}))

    def test_reset_time_none_is_ignored(self) -> None:
        nodes = [world([1]), node("target")]
        definition = a_definition(
            "d", reset_time=None, reset_events=[active_event("target", False)]
        )
        states = starting_states(nodes, [definition], 1)
        self.assertEqual(states.hidden, frozenset())

    def test_step_c_runs_onstartup_events_that_happen_at_once(self) -> None:
        nodes = [world([1, 2]), node("woken", active=False), node("late", active=True)]
        definition = a_definition(
            "boot",
            activation="OnStartup",
            sequences=[
                a_sequence([active_event("woken", True)]),
                # Only Initial sequences run.
                {
                    "name": "waiting",
                    "reset_state": "OnCall",
                    "events": [active_event("late", False)],
                },
            ],
        )
        states = starting_states(nodes, [definition], 1)
        self.assertEqual(states.hidden, frozenset())
        self.assertEqual(states.uncertain, frozenset())

    def test_step_d_hides_destroyed_parts_whatever_their_flag_says(self) -> None:
        nodes = [world([1, 2]), node("destroyed", active=True), node("kept")]
        states = starting_states(nodes, [], 1)
        self.assertEqual(states.hidden, frozenset({1}))

    def test_the_mission_start_can_show_a_destroyed_part(self) -> None:
        nodes = [world([1]), node("destroyed")]
        start = a_definition(
            "start",
            anim_name="start_single_player",
            sequences=[a_sequence([active_event("destroyed", True)])],
        )
        self.assertEqual(starting_states(nodes, [start], 1).hidden, frozenset())

    def test_step_e_runs_the_numbered_mission_start_animation(self) -> None:
        nodes = [world([1]), node("target")]
        definition = a_definition(
            "c2m2_start",
            anim_name="start_single_player_m2",
            sequences=[a_sequence([active_event("target", False)])],
        )
        states = starting_states(nodes, [definition], 2)
        self.assertEqual(states.hidden, frozenset({1}))
        # Mission 1 has no start_single_player_m1 here, so nothing runs for it.
        states = starting_states(nodes, [definition], 1)
        self.assertEqual(states.hidden, frozenset())

    def test_step_e_falls_back_to_start_single_player(self) -> None:
        nodes = [world([1]), node("target")]
        definition = a_definition(
            "start",
            anim_name="start_single_player",
            sequences=[a_sequence([active_event("target", False)])],
        )
        states = starting_states(nodes, [definition], 4)
        self.assertEqual(states.hidden, frozenset({1}))

    def test_steps_run_in_load_order(self) -> None:
        nodes = [world([1, 2]), node("ordered", active=True), node("reset_only")]
        reset = a_definition(
            "reset", reset_time=5.0, reset_events=[active_event("reset_only", False)]
        )
        startup = a_definition(
            "boot",
            activation="OnStartup",
            sequences=[a_sequence([active_event("ordered", False)])],
        )
        start = a_definition(
            "start",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([active_event("ordered", True)])],
        )
        states = starting_states(nodes, [reset, startup, start], 1)
        # The start animation runs after the OnStartup one, so "ordered" is shown.
        self.assertEqual(states.hidden, frozenset({2}))
        # Without the start animation the OnStartup event would have hidden it.
        states = starting_states(nodes, [reset, startup], 1)
        self.assertEqual(states.hidden, frozenset({1, 2}))

    def test_a_later_event_marks_uncertain_but_does_not_hide(self) -> None:
        nodes = [world([1, 2]), node("target"), node("after")]
        definition = a_definition(
            "start",
            anim_name="start_single_player_m1",
            sequences=[
                a_sequence(
                    [
                        active_event("target", False, start={"offset": "Event", "time": 2.0}),
                        # A null start after an earlier start time is not at once.
                        active_event("after", False),
                    ]
                )
            ],
        )
        states = starting_states(nodes, [definition], 1)
        self.assertEqual(states.hidden, frozenset())
        self.assertEqual(states.uncertain, frozenset({1, 2}))

    def test_a_called_animation_is_followed_and_a_loop_ends(self) -> None:
        nodes = [world([1]), node("obj", children=[2]), node("lamp", parents=(1,))]
        start = a_definition(
            "obj",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([call_event("helper_anim")])],
        )
        helper = a_definition(
            "obj",
            anim_name="helper_anim",
            sequences=[
                a_sequence([active_event("lamp", False), call_event("start_single_player_m1")])
            ],
        )
        # The helper's event applies through the call; its call back to the start
        # animation is already running, so the loop ends instead of recursing.
        states = starting_states(nodes, [start, helper], 1)
        self.assertEqual(states.hidden, frozenset({2}))
        self.assertEqual(states.uncertain, frozenset())

    def test_definitions_in_a_row_take_the_nodes_with_their_name_in_turn(self) -> None:
        nodes = [
            world([1, 3]),
            node("twin", children=[2]),
            node("lid", parents=(1,)),
            node("twin", children=[4]),
            node("lid", parents=(3,)),
        ]

        def closing(anim_name: str) -> dict:
            return a_definition(
                "twin",
                anim_name=anim_name,
                activation="OnStartup",
                sequences=[a_sequence([active_event("lid", False)])],
            )

        # The game puts the nodes it loads at the front of its list, so the last is first.
        states = starting_states(nodes, [closing("one")], 1)
        self.assertEqual(states.hidden, frozenset({4}))
        states = starting_states(nodes, [closing("one"), closing("two")], 1)
        self.assertEqual(states.hidden, frozenset({2, 4}))
        # Another definition between them starts the count again.
        between = a_definition("other")
        states = starting_states(nodes, [closing("one"), between, closing("two")], 1)
        self.assertEqual(states.hidden, frozenset({4}))

    def test_freed_places_in_the_file_take_no_animation(self) -> None:
        # The game's files keep deleted nodes: still named, and each naming the next freed
        # place as its parent. An animation that took one would leave a wreck standing.
        def freed(name: str, next_place: int) -> dict:
            return node(name, parents=(next_place,), data="Empty")

        nodes = [
            world([1, 3]),
            node("house", children=[2]),
            node("rubble", parents=(1,)),
            node("house", children=[4]),
            node("rubble", parents=(3,)),
            freed("house", 6),
            freed("rubble", 7),
            # The last one names a place behind the end of the file.
            freed("house", 8),
        ]
        closing = [
            a_definition(
                "house",
                anim_name=name,
                reset_time=-1.0,
                reset_events=[active_event("rubble", False)],
            )
            for name in ("one", "two")
        ]
        states = starting_states(nodes, closing, 1)
        self.assertEqual(states.hidden, frozenset({2, 4}))
        self.assertEqual(states.uncertain, frozenset())

    def test_a_later_event_that_changes_nothing_leaves_no_doubt(self) -> None:
        # A lamp's wreck is hidden at the start, and hidden once more when its light goes on.
        nodes = [world([1]), node("lamp", children=[2]), node("rubble", parents=(1,))]
        lamp = a_definition(
            "lamp",
            activation="OnStartup",
            reset_time=-1.0,
            reset_events=[active_event("rubble", False)],
            sequences=[a_sequence([active_event("rubble", False, start={"time": 5.0})])],
        )
        states = starting_states(nodes, [lamp], 1)
        self.assertEqual(states.hidden, frozenset({2}))
        self.assertEqual(states.uncertain, frozenset())

    def test_the_search_follows_the_order_a_node_lists_its_children_in(self) -> None:
        # The second child has the lower number and doesn't come first for that.
        nodes = [
            world([2]),
            node("rubble", parents=(2,)),
            node("house", children=[3, 1]),
            node("leg", children=[4], parents=(2,)),
            node("rubble", parents=(3,)),
        ]
        house = a_definition(
            "house", reset_time=-1.0, reset_events=[active_event("rubble", False)]
        )
        self.assertEqual(starting_states(nodes, [house], 1).hidden, frozenset({4}))

    def test_a_freed_place_is_never_drawn(self) -> None:
        nodes = [world([1]), node("house"), node("old", model_index=0, parents=(1,), data="Empty")]
        document = original_parts(nodes, [tri_model()], [], no_states())
        self.assertEqual(document["parts"], [])

    def test_only_the_first_node_below_the_root_gets_the_event(self) -> None:
        nodes = [
            world([1]),
            node("obj", children=[2, 3]),
            node("lamp", parents=(1,)),
            node("lamp", parents=(1,)),
        ]
        start = a_definition(
            "obj",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([active_event("lamp", False)])],
        )
        self.assertEqual(starting_states(nodes, [start], 1).hidden, frozenset({2}))

    def test_the_animation_root_is_searched_before_the_node(self) -> None:
        nodes = [
            world([1]),
            node("obj", children=[2, 3]),
            node("lamp", parents=(1,)),
            node("arm", children=[4], parents=(1,)),
            node("lamp", parents=(3,)),
        ]
        start = a_definition(
            "obj",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([active_event("lamp", False)])],
        )
        start["anim_root_name"] = "arm"
        self.assertEqual(starting_states(nodes, [start], 1).hidden, frozenset({4}))

    def test_the_input_node_is_the_definitions_own_node(self) -> None:
        nodes = [world([1]), node("obj", children=[2]), node("lamp", parents=(1,))]
        start = a_definition(
            "obj",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([active_event("INPUT_NODE", False)])],
        )
        self.assertEqual(starting_states(nodes, [start], 1).hidden, frozenset({1}))

    def start_with(self, events: list, *more: dict, **fields: object) -> StartingStates:
        """The states after a mission start with these events, over an obj, a part and a lamp."""
        nodes = [world([1, 2, 3]), node("obj"), node("part"), node("lamp")]
        start = a_definition(
            "obj",
            anim_name="start_single_player_m1",
            sequences=[a_sequence(events), *fields.pop("other_sequences", [])],
        )
        start.update(fields)
        return starting_states(nodes, [start, *more], 1)

    def test_events_as_the_extractor_writes_them(self) -> None:
        states = self.start_with(
            [
                {"start": None, "data": active_event("part", False)},
                {
                    "start": {"offset": "Event", "time": 3.0},
                    "data": active_event("lamp", False),
                },
            ]
        )
        self.assertEqual(states.hidden, frozenset({2}))
        self.assertEqual(states.uncertain, frozenset({3}))

    def test_a_start_time_of_zero_is_at_once(self) -> None:
        states = self.start_with(
            [active_event("part", False, start={"offset": "Animation", "time": 0.0})]
        )
        self.assertEqual(states.hidden, frozenset({2}))
        self.assertEqual(states.uncertain, frozenset())

    def test_an_event_after_one_that_takes_time_is_uncertain(self) -> None:
        for slow in (
            {"ObjectMotionFromTo": {"name": "lamp", "run_time": 2.0}},
            {"CallAnimation": {"name": "other", "wait_for_completion": 0}},
            {"Loop": {"loop_count": -1}},
        ):
            with self.subTest(slow=slow):
                states = self.start_with([slow, active_event("part", False)])
                self.assertEqual(states.hidden, frozenset())
                self.assertEqual(states.uncertain, frozenset({2}))
        # Nothing waits for a motion without a length.
        quick = {"ObjectMotionFromTo": {"name": "lamp", "run_time": 0.0}}
        states = self.start_with([quick, active_event("part", False)])
        self.assertEqual(states.hidden, frozenset({2}))

    def test_events_inside_a_branch_are_uncertain(self) -> None:
        states = self.start_with(
            [
                {"If": {"condition": {"RandomWeight": 0.5}}},
                active_event("part", False),
                {"Else": {}},
                active_event("part", True),
                {"Endif": {}},
                active_event("lamp", False),
            ]
        )
        self.assertEqual(states.hidden, frozenset({3}))
        self.assertEqual(states.uncertain, frozenset({2}))

    def test_a_called_sequence_runs(self) -> None:
        waiting = {
            "name": "waiting",
            "seq_state": "OnCall",
            "reset_state": "OnCall",
            "events": [active_event("part", False)],
        }
        call = {"CallSequence": {"name": "waiting"}}
        states = self.start_with([call], other_sequences=[waiting])
        self.assertEqual(states.hidden, frozenset({2}))
        self.assertEqual(self.start_with([], other_sequences=[waiting]).hidden, frozenset())
        late = {"CallSequence": {"name": "waiting"}, "start": {"offset": "Event", "time": 1.0}}
        states = self.start_with([late], other_sequences=[waiting])
        self.assertEqual(states.hidden, frozenset())
        self.assertEqual(states.uncertain, frozenset({2}))

    def test_a_start_puts_every_sequence_in_its_reset_state(self) -> None:
        runs = a_sequence([active_event("part", False)], seq_state="OnCall")
        waits = a_sequence([active_event("lamp", False)])
        waits["reset_state"] = "OnCall"
        states = self.start_with([], other_sequences=[runs, waits])
        self.assertEqual(states.hidden, frozenset({2}))

    def test_a_late_call_makes_the_called_animations_parts_uncertain(self) -> None:
        called = a_definition(
            "part",
            anim_name="closing",
            sequences=[a_sequence([active_event("INPUT_NODE", False)])],
        )
        states = self.start_with(
            [call_event("closing", start={"offset": "Event", "time": 1.0})], called
        )
        self.assertEqual(states.hidden, frozenset())
        self.assertEqual(states.uncertain, frozenset({2}))

    def test_a_call_can_move_the_animation_to_another_node(self) -> None:
        called = a_definition(
            "part",
            anim_name="closing",
            sequences=[a_sequence([active_event("INPUT_NODE", False)])],
        )
        call = {"CallAnimation": {"name": "closing", "operand_node": "lamp"}}
        self.assertEqual(self.start_with([call], called).hidden, frozenset({3}))

    def test_animations_with_conditions_are_uncertain(self) -> None:
        for condition in (
            {"execution": "ByZone"},
            {"execution": {"ByRange": {"min": 0.0, "max": 50.0}}},
            {"activ_prereqs": [{"Object": {"name": "lamp", "required": True, "active": True}}]},
        ):
            with self.subTest(condition=condition):
                states = self.start_with([active_event("part", False)], **condition)
                self.assertEqual(states.hidden, frozenset())
                self.assertEqual(states.uncertain, frozenset({2}))
        states = self.start_with([active_event("part", False)], execution="None")
        self.assertEqual(states.hidden, frozenset({2}))

    def test_late_instant_action_events_are_uncertain(self) -> None:
        nodes = [world([1, 2]), node("obj"), node("part")]
        switch_ia = a_definition(
            "obj",
            anim_name="switch_ia_m1",
            sequences=[
                a_sequence([active_event("part", False, start={"offset": "Event", "time": 1.0})])
            ],
        )
        states = starting_states(nodes, [switch_ia], 1)
        self.assertEqual(states.hidden, frozenset())
        self.assertEqual(states.uncertain, frozenset({2}))

    def test_a_name_found_nowhere_is_ignored(self) -> None:
        nodes = [world([1]), node("obj", children=[2]), node("lamp", parents=(1,))]
        definition = a_definition(
            "obj",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([active_event("ghost", False)])],
        )
        states = starting_states(nodes, [definition], 1)
        self.assertEqual(states.hidden, frozenset())
        self.assertEqual(states.uncertain, frozenset())

    def test_a_name_found_several_times_outside_the_roots_is_uncertain(self) -> None:
        nodes = [world([1, 2, 3]), node("obj"), node("amb"), node("amb")]
        definition = a_definition(
            "obj",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([active_event("amb", False)])],
        )
        states = starting_states(nodes, [definition], 1)
        # The game takes the last one it loaded; the order of loading isn't proven here.
        self.assertEqual(states.hidden, frozenset({3}))
        self.assertEqual(states.uncertain, frozenset({2, 3}))

    def test_a_name_found_once_in_the_world_is_used(self) -> None:
        nodes = [world([1, 2]), node("obj"), node("far_away")]
        definition = a_definition(
            "obj",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([active_event("far_away", False)])],
        )
        states = starting_states(nodes, [definition], 1)
        self.assertEqual(states.hidden, frozenset({2}))
        self.assertEqual(states.uncertain, frozenset())

    def test_instant_action_differences_are_uncertain(self) -> None:
        nodes = [world([1, 2]), node("sp_part"), node("ia_part", active=False)]
        start = a_definition(
            "sp",
            anim_name="start_single_player_m1",
            sequences=[a_sequence([active_event("ia_part", True)])],
        )
        switch_ia = a_definition(
            "ia",
            anim_name="switch_ia_m1",
            sequences=[
                a_sequence(
                    [active_event("ia_part", False), active_event("sp_part", False)]
                )
            ],
        )
        states = starting_states(nodes, [start, switch_ia], 1)
        # The mission shows both parts; Instant Action shows neither, so both differ.
        self.assertEqual(states.hidden, frozenset())
        self.assertEqual(states.uncertain, frozenset({1, 2}))

    def test_damaged_documents_do_not_crash(self) -> None:
        nodes = [
            world([1, "two", 99]),
            {"name": "no_flags"},
            node("target", active=False),
        ]
        definitions = [{"anim_name": 5}, {"name": "d", "reset_time": "soon"}]
        states = starting_states(nodes, definitions, 1)
        self.assertEqual(states.hidden, frozenset({2}))
        self.assertEqual(states.uncertain, frozenset())


class OriginalPartsTests(unittest.TestCase):
    def test_parent_transform_and_rotation_place_the_part(self) -> None:
        models = [tri_model()]
        nodes = [
            world([1]),
            node("parent", children=[2], transform=placed(tx=10.0)),
            node("child", model_index=0, parents=(1,), transform=placed(ry=math.pi / 2)),
        ]
        document = original_parts(nodes, models, [], no_states())
        # The child's matrix is the parent's translation times a 90 degree yaw, so
        # (1,0,0) lands at (10, 0, -1) and (0,0,1) at (11, 0, 0).
        self.assertEqual(
            document["vertices"],
            [[10.0, 0.0, -1.0], [10.0, 1.0, 0.0], [11.0, 0.0, 0.0]],
        )
        self.assertEqual(document["faces"], [[0, 1, 2]])
        self.assertEqual(len(document["parts"]), 1)

    def test_rotations_are_applied_in_the_games_order(self) -> None:
        quarter = math.pi / 2
        nodes = [
            world([1]),
            node("turned", model_index=0, transform=placed(rx=quarter, ry=quarter)),
        ]
        document = original_parts(nodes, [tri_model()], [], no_states())
        # About x first and then y: (0,1,0) goes to (0,0,1) and on to (1,0,0). In the other
        # order it would end at (0,0,1).
        self.assertEqual(document["vertices"][1], [1.0, 0.0, 0.0])

    def test_scale_is_applied_per_axis(self) -> None:
        models = [tri_model()]
        nodes = [
            world([1]),
            node("parent", children=[2], transform=placed(tx=10.0)),
            node("child", model_index=0, parents=(1,), transform=placed(sx=2.0)),
        ]
        document = original_parts(nodes, models, [], no_states())
        self.assertEqual(document["vertices"][0], [12.0, 0.0, 0.0])

    def test_coordinates_are_rounded_to_two_decimals(self) -> None:
        models = [tri_model()]
        nodes = [world([1]), node("moved", model_index=0, transform=placed(tx=1.006))]
        document = original_parts(nodes, models, [], no_states())
        self.assertEqual(document["vertices"][0], [2.01, 0.0, 0.0])

    def test_the_lod_rule_leaves_a_far_only_subtree_out(self) -> None:
        models = [tri_model()]
        near_lod = {"Lod": {"range": {"min": 0.0, "max": 100.0}}}
        far_lod = {"Lod": {"range": {"min": 10.0, "max": 500.0}}}
        damaged_lod = {"Lod": {"range": {"min": "far"}}}
        nodes = [
            world([1, 3, 5]),
            node("near", children=[2], data=near_lod),
            node("near_part", model_index=0, parents=(1,)),
            node("far", children=[4], data=far_lod),
            node("far_part", model_index=0, parents=(3,)),
            node("damaged", children=[6], data=damaged_lod),
            node("damaged_part", model_index=0, parents=(5,)),
        ]
        document = original_parts(nodes, models, [], no_states())
        names = [part["name"] for part in document["parts"]]
        self.assertEqual(names, ["near_part", "damaged_part"])

    def test_terrain_water_and_horizon_are_left_out(self) -> None:
        models = [tri_model(), two_quad_model(water_first=True)]
        materials = [{"Textured": {"texture": "lake01", "soil": "Water"}}]
        nodes = [
            world([1, 3, 5, 6]),
            # A terrain node is not drawn itself, but its children are walked.
            node("g0", model_index=0, terrain=True, altitude_surface=True, children=[2]),
            node("floor_under", model_index=0, parents=(1,), altitude_surface=True),
            node("horizon", children=[4]),
            node("sky", model_index=0, parents=(3,)),
            node("lake", model_index=1, parents=(0,)),
            node("shore", model_index=0, parents=(0,)),
        ]
        document = original_parts(nodes, models, materials, no_states())
        names = [part["name"] for part in document["parts"]]
        self.assertEqual(names, ["floor_under", "lake", "shore"])
        lake = document["parts"][1]
        # The water quad is left out; the plain quad remains.
        self.assertEqual(lake["face_count"], 2)
        self.assertEqual(len(document["faces"]), 1 + 2 + 1)

    def test_floor_needs_the_node_and_all_its_parents(self) -> None:
        models = [tri_model()]
        nodes = [
            world([1, 2, 3, 5]),
            node("ground", model_index=0, altitude_surface=True),
            node("wall", model_index=0, altitude_surface=False),
            node("room_base", model_index=0, altitude_surface=False, children=[4]),
            node("room_floor", model_index=0, parents=(3,), altitude_surface=True),
            node("deck", model_index=0, altitude_surface=True, children=[6]),
            node("deck_top", model_index=0, parents=(5,), altitude_surface=True),
        ]
        document = original_parts(nodes, models, [], no_states())
        floors = {part["name"]: part["floor"] for part in document["parts"]}
        self.assertEqual(
            floors,
            {
                "ground": True,
                "wall": False,
                "room_base": False,
                "room_floor": False,
                "deck": True,
                "deck_top": True,
            },
        )

    def test_a_hidden_node_is_left_out_with_its_children(self) -> None:
        models = [tri_model()]
        nodes = [
            world([1, 3]),
            node("gone", model_index=0, active=False, children=[2]),
            node("gone_child", model_index=0, parents=(1,)),
            node("kept", model_index=0),
        ]
        states = StartingStates(frozenset({1}), frozenset())
        document = original_parts(nodes, models, [], states)
        self.assertEqual([part["name"] for part in document["parts"]], ["kept"])

    def test_an_uncertain_hidden_part_is_still_drawn_and_marked(self) -> None:
        models = [tri_model()]
        nodes = [world([1]), node("wreck", model_index=0, active=False)]
        states = StartingStates(frozenset({1}), frozenset({1}))
        document = original_parts(nodes, models, [], states)
        self.assertEqual(len(document["parts"]), 1)
        self.assertEqual(document["parts"][0]["uncertain"], True)
        self.assertEqual(document["parts"][0]["face_count"], 1)

    def test_a_hidden_part_that_is_drawn_is_no_floor(self) -> None:
        models = [tri_model()]
        nodes = [
            world([1]),
            node("deck", model_index=0, altitude_surface=True, children=[2]),
            node("top", model_index=0, parents=(1,), altitude_surface=True),
        ]
        for hidden, is_floor in ((frozenset({1}), False), (frozenset(), True)):
            with self.subTest(hidden=hidden):
                states = StartingStates(hidden, frozenset({1}))
                document = original_parts(nodes, models, [], states)
                floors = [part["floor"] for part in document["parts"]]
                self.assertEqual(floors, [is_floor, is_floor])

    def test_damaged_materials_are_skipped(self) -> None:
        nodes = [world([1]), node("part", model_index=0)]
        for damaged in ([None], 5, [{"material_index": []}], [{}]):
            with self.subTest(materials=damaged):
                model = tri_model()
                model["polygons"][0]["materials"] = damaged
                document = original_parts(nodes, [model], [None, {"Textured": 3}], no_states())
                self.assertEqual(document["parts"][0]["face_count"], 1)

    def test_a_node_below_an_uncertain_one_is_uncertain_too(self) -> None:
        models = [tri_model()]
        nodes = [
            world([1]),
            node("maybe", children=[2]),
            node("below", model_index=0, parents=(1,)),
        ]
        states = StartingStates(frozenset(), frozenset({1}))
        document = original_parts(nodes, models, [], states)
        self.assertEqual(
            [(part["name"], part["uncertain"]) for part in document["parts"]],
            [("below", True)],
        )

    def test_vertices_are_welded_within_a_part_only(self) -> None:
        models = [two_quad_model()]
        nodes = [
            world([1, 2]),
            node("first", model_index=0),
            node("second", model_index=0, transform=placed(tx=100.0)),
        ]
        document = original_parts(nodes, models, [], no_states())
        # Each part welds its own six corners; the two parts share none.
        self.assertEqual(len(document["vertices"]), 12)
        self.assertEqual([part["face_count"] for part in document["parts"]], [4, 4])
        self.assertEqual(document["parts"][0]["first_face"], 0)
        self.assertEqual(document["parts"][1]["first_face"], 4)
        # A quad is split into two triangles by polygon_triangles.
        self.assertEqual(len(document["faces"]), 8)

    def test_parts_carry_their_bounds(self) -> None:
        models = [tri_model()]
        nodes = [world([1]), node("part", model_index=0, transform=placed(tx=5.0, ty=1.0))]
        document = original_parts(nodes, models, [], no_states())
        part = document["parts"][0]
        self.assertEqual(part["bounds"], [[5.0, 1.0, 0.0], [6.0, 2.0, 1.0]])

    def test_each_node_is_visited_once(self) -> None:
        models = [tri_model()]
        nodes = [
            world([1, 2]),
            node("a", children=[3]),
            node("b", children=[3]),
            node("shared", model_index=0, parents=(1, 2)),
        ]
        document = original_parts(nodes, models, [], no_states())
        self.assertEqual([part["name"] for part in document["parts"]], ["shared"])

    def test_damaged_fields_are_skipped(self) -> None:
        models = [
            {
                "vertices": [{"x": 0.0, "y": 0.0}, {"x": 1.0, "y": 0.0, "z": 0.0}],
                "polygons": [
                    {"vertex_indices": [0, 1, 9], "materials": []},
                    {"vertex_indices": "nope", "materials": []},
                    {"vertex_indices": [0, 1], "materials": []},
                ],
            }
        ]
        nodes = [
            world([1, 2]),
            {"name": "no_model_index", "child_indices": [3]},
            node("bad_model", model_index=77),
            node("bad_corners", model_index=0, parents=(1,)),
        ]
        document = original_parts(nodes, models, [], no_states())
        # Nothing drawable survives the damage, and nothing crashes.
        self.assertEqual(document["vertices"], [])
        self.assertEqual(document["faces"], [])
        self.assertEqual(document["parts"], [])


if __name__ == "__main__":
    unittest.main()
