"""The start and nav points a map pack writes into the base world's reader records."""

from __future__ import annotations

import copy
import math
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor.core import map_objectives, map_records, map_scenery, map_world
from editor.core.map_pack import MapAsset, MapPackProject
from editor.core.map_records import NavPoint, RecordError
from editor.core.environment import EnvironmentConfig
from test_map_pack_scenery import make_terrain_model, make_terrain_node, make_world_node


def pairs(record: list) -> dict:
    """A record's names and values as a dict, for readable assertions."""
    return dict(zip(record[::2], record[1::2], strict=True))


def make_aiv_document() -> list:
    """The form of the game's aiv.zrd, with made-up values."""
    return [
        [
            "player",
            [0, [10.0, 0.0, -20.0], 90.0, 1, "vlist", [watch("reg_other", inside=1)]],
            "stealth",
            [0, [1.0, 2.0, 3.0], 45.0],
            "enemy_01",
            [2, [5.0, 0.0, 5.0], 0.0, 2],
        ]
    ]


def make_waynet_document(name: str = "waynet_1", point_names: tuple = ("Able", "Baker")) -> list:
    """The form of the game's waynet files: a header, then the start and the nav points."""
    record: list = ["version", [107], "name", [name]]
    for number, auxname in enumerate(("Start", *point_names)):
        following = [number + 1] if number < len(point_names) else None
        position = [10.0 * number, 1.0, 0.0]
        label = [f"MSG_{auxname.upper()}"]
        record += [
            f"node_{number:02d}",
            [12, position, following, "name", label, "auxname", [auxname]],
        ]
    return [record]


def make_objectives_document() -> list:
    """The form of the game's objectives.zrd, which holds every mission's block."""
    return [
        [
            "m1",
            [
                "primary",
                [
                    "valve_change",
                    ["desc", ["MSG_1"], "nav", ["Able"], "valve", ["tower_down"], "value", [1]],
                    "valve_change",
                    ["desc", ["MSG_2"], "nav", ["Baker"], "valve", ["reach"], "value", [1]],
                ],
            ],
            "m2",
            ["primary", ["valve_change", ["nav", ["Baker"], "valve", ["other"], "value", [1]]]],
            "ia1",
            ["primary", ["valve_change", ["nav", ["Baker"], "valve", ["ia"], "value", [1]]]],
        ]
    ]


# Ours (#1019): authored world records preserve unrelated weather and mission properties.
def make_lighting_document() -> list:
    return [[
        "m1", ["sun", ["orientation", [1.0, 2.0, 3.0], "ambient", [0.25]],
               "fog", ["color", [0.1, 0.2, 0.3], "range", [50.0, 1000.0],
                       "hwrange", [100.0, 1200.0], "node", ["clouds"],
                       "altitude", [10.0, 30.0], "state", [1]],
               "weather", ["type", ["RAIN"]]],
        "ia1", ["sun", ["orientation", [4.0, 5.0, 6.0]]],
        "m4", ["ambient_temperature", [30.0]],
        "mp1", ["sun", ["orientation", [7.0, 8.0, 9.0]]],
    ]]


class MapLightingRecordTests(unittest.TestCase):
    def test_sun_and_fog_reach_all_missions_and_ia_with_clipped_distance(self):
        for distance, expected in ((250.0, 250.0), (1500.0, 900.0)):
            document = make_lighting_document()
            original = copy.deepcopy(document)
            environment = EnvironmentConfig(azimuth=115.0, elevation=35.0,
                                            haze_color=[0.3, 0.5, 0.7], fog_distance=distance)
            map_records.write_map_lighting(document, environment, 900.0)
            blocks = pairs(document[0])
            for name in ("m1", "m4", "ia1"):
                block = pairs(blocks[name])
                self.assertEqual(pairs(block["sun"])["orientation"], [-35.0, -25.0, 0.0])
                fog = pairs(block["fog"])
                self.assertEqual(fog["color"], [0.3, 0.5, 0.7])
                self.assertEqual(fog["range"], [expected * 0.5, expected])
                self.assertEqual(fog["hwrange"], fog["range"])
            self.assertEqual(blocks["mp1"], pairs(original[0])["mp1"])
            first = pairs(blocks["m1"])
            self.assertEqual(first["weather"], pairs(pairs(original[0])["m1"])["weather"])
            self.assertEqual(pairs(first["sun"])["ambient"], [0.25])
            self.assertEqual(pairs(first["fog"])["node"], ["clouds"])
            self.assertEqual(pairs(first["fog"])["altitude"], [10.0, 30.0])

    def test_bad_world_ranges_and_record_shapes_are_refused(self):
        for far in (None, True, 0.0, -1.0, float("nan"), float("inf"), 1000001.0):
            with self.subTest(far=far), self.assertRaises(RecordError):
                map_records.write_map_lighting(make_lighting_document(), EnvironmentConfig(), far)
        with self.assertRaises(RecordError):
            map_records.write_map_lighting([["m1", ["sun", [1]]]], EnvironmentConfig(), 900.0)


class PlayerStartTests(unittest.TestCase):
    def test_only_the_place_and_yaw_of_player_and_stealth_change(self) -> None:
        document = make_aiv_document()
        map_records.move_player_start(document, [7.0, 8.0, 9.0], -35.0)
        expected = make_aiv_document()
        for place in (1, 3):
            expected[0][place][1] = [7.0, 8.0, 9.0]
            expected[0][place][2] = -35.0
        self.assertEqual(document, expected)

    def test_a_missing_start_is_refused(self) -> None:
        for name in ("player", "stealth"):
            document = make_aiv_document()
            place = document[0].index(name)
            del document[0][place : place + 2]
            with self.subTest(name=name), self.assertRaisesRegex(RecordError, name):
                map_records.move_player_start(document, [0.0, 0.0, 0.0], 0.0)


class NavPointTests(unittest.TestCase):
    def test_a_point_named_like_a_field_keeps_its_auxname(self) -> None:
        # The game searches every string of a node for its fields, the name included.
        document = make_waynet_document()
        map_records.write_nav_points(document, None, [NavPoint("auxname", [1.0, 2.0, 3.0])])
        node = pairs(document[0])["node_01"]
        self.assertEqual(node[3:], ["name", ["auxname "], "auxname", ["Able"]])

    def test_points_replace_the_bases_own_in_order(self) -> None:
        document = make_waynet_document(point_names=("Able", "Baker", "Charlie"))
        points = [NavPoint("Ridge", [1.0, 2.0, 3.0]), NavPoint("Gate", [4.0, 5.0, 6.0])]
        gone = map_records.write_nav_points(document, [7.0, 8.0, 9.0], points)
        self.assertEqual(gone, {"Charlie"})
        self.assertEqual(
            document,
            [
                [
                    "version",
                    [107],
                    "name",
                    ["waynet_1"],
                    "node_00",
                    [12, [7.0, 8.0, 9.0], [1], "name", ["MSG_START"], "auxname", ["Start"]],
                    "node_01",
                    [12, [1.0, 2.0, 3.0], [2], "name", ["Ridge "], "auxname", ["Able"]],
                    "node_02",
                    [12, [4.0, 5.0, 6.0], None, "name", ["Gate "], "auxname", ["Baker"]],
                ]
            ],
        )

    def test_a_start_alone_keeps_the_bases_points(self) -> None:
        document = make_waynet_document()
        self.assertEqual(map_records.write_nav_points(document, [7.0, 8.0, 9.0], []), set())
        expected = make_waynet_document()
        expected[0][5][1] = [7.0, 8.0, 9.0]
        self.assertEqual(document, expected)

    def test_points_can_be_added_to_a_net_with_only_a_start(self) -> None:
        # Instant Action's first map has no nav points of its own.
        document = make_waynet_document("waynet_ia1", point_names=())
        points = [NavPoint(f"P{number}", [float(number), 0.0, 0.0]) for number in range(10)]
        map_records.write_nav_points(document, None, points)
        record = pairs(document[0])
        self.assertEqual(record["node_00"][1:3], [[0.0, 1.0, 0.0], [1]])
        self.assertEqual(record["node_10"][2], None)
        names = [record[f"node_{number:02d}"][6][0] for number in range(1, 11)]
        self.assertEqual(names, list(map_records.NAV_AUXNAMES))

    def test_an_eleventh_point_and_a_net_without_a_start_are_refused(self) -> None:
        point = NavPoint("P", [0.0, 0.0, 0.0])
        with self.assertRaisesRegex(RecordError, "10 nav points"):
            map_records.write_nav_points(make_waynet_document(), None, [point] * 11)
        document = make_waynet_document()
        del document[0][4:6]
        with self.assertRaisesRegex(RecordError, "node_00"):
            map_records.write_nav_points(document, None, [point])


def make_region(name: str, *corners: tuple[float, float]) -> list:
    """The form of the game's region files; corners are (x, z), in the game's order."""
    record: list = ["version", [108], "name", [name]]
    for number, (x, z) in enumerate(corners):
        following = [(number + 1) % len(corners)]
        record += [f"node_{number:02d}", [12, [x, 1.0, z], following]]
    return [record]


def square(name: str, left: float, top: float, right: float, bottom: float) -> list:
    return make_region(name, (left, top), (left, bottom), (right, bottom), (right, top))


def watch(region: str, *, inside: int = 0, outside: int = 0) -> list:
    """One entry of the player's vlist, in the game's form."""
    return [1, 0, 0.25, 0, 0, 0.1, 0, 0.8, inside, region, 0, 0.0, 0, 60.0, 1, "valve", outside]


def holds(region: list, x: float, z: float) -> bool:
    """The runtime's own region test, written out: never on the outer side of an edge."""
    nodes = [value for name, value in pairs(region[0]).items() if name.startswith("node_")]
    for _, (first_x, _, first_z), (following,) in nodes:
        second_x, _, second_z = nodes[following][1]
        normal_x, normal_z = second_z - first_z, -(second_x - first_x)
        if (x - first_x) * normal_x + (z - first_z) * normal_z < 0:
            return False
    return True


class RegionTests(unittest.TestCase):
    """The base mission's own regions around the start and the play area."""

    def setUp(self) -> None:
        aiv = make_aiv_document()
        aiv[0][1][5] = [
            watch("reg_p1", inside=1),
            watch("reg_inside_x", outside=1),
            watch("reg_outside_x", outside=1),
        ]
        self.base = {
            "aiv.zrd": aiv,
            "waynet_4.zrd": make_waynet_document("waynet_4"),
            "objectives.zrd": make_objectives_document(),
            "reg_p1.zrd": square("reg_p1", 0.0, -30.0, 20.0, -10.0),
            "reg_inside_x.zrd": square("reg_inside_x", -500.0, -500.0, 500.0, 500.0),
            "reg_outside_x.zrd": square("reg_outside_x", -900.0, -900.0, 900.0, 900.0),
        }

    def edits(self, start: list[float]) -> dict:
        edits = map_records.plan_edits(
            lambda archive, name: self.base[name],
            mission_number=4,
            has_instant_action=False,
            start=start,
            yaw=0.0,
            points=[],
        )
        return edits["readerm4"]

    def test_the_fixture_squares_hold_their_middle(self) -> None:
        self.assertTrue(holds(self.base["reg_inside_x.zrd"], 0.0, 0.0))
        self.assertFalse(holds(self.base["reg_inside_x.zrd"], 501.0, 0.0))

    def test_the_start_region_moves_with_the_start(self) -> None:
        region = self.edits([110.0, 5.0, 80.0])["reg_p1.zrd"]
        self.assertEqual(region[0][5][1], [100.0, 6.0, 70.0])
        self.assertTrue(holds(region, 110.0, 80.0))

    def test_a_region_that_is_somewhere_else_stays(self) -> None:
        self.base["reg_p1.zrd"] = square("reg_p1", 200.0, 200.0, 220.0, 220.0)
        self.assertNotIn("reg_p1.zrd", self.edits([110.0, 5.0, 80.0]))

    def test_a_boundary_that_holds_the_start_stays(self) -> None:
        self.assertEqual(set(self.edits([110.0, 5.0, 80.0])), {"aiv.zrd", "reg_p1.zrd"})

    def test_a_boundary_widens_around_a_start_outside_it(self) -> None:
        edits = self.edits([2000.0, 5.0, 0.0])
        warning, loss = edits["reg_inside_x.zrd"], edits["reg_outside_x.zrd"]
        for region in (warning, loss):
            self.assertTrue(holds(region, 2000.0, 0.0))
            self.assertTrue(holds(region, -400.0, -400.0), "the base's area must stay inside")
            self.assertTrue(holds(region, 1000.0, 0.0), "the way between must be inside")
        # Walking on, the player is warned first and loses later.
        self.assertFalse(holds(warning, 2300.0, 0.0))
        self.assertTrue(holds(loss, 2300.0, 0.0))
        self.assertFalse(holds(loss, 2700.0, 0.0))

    def test_the_warning_still_comes_before_the_loss_just_past_the_warning_edge(self) -> None:
        # 800 lies between the two edges: the warning grows to 1000, so the loss at 900 must too.
        edits = self.edits([800.0, 5.0, 0.0])
        self.assertTrue(holds(edits["reg_inside_x.zrd"], 999.0, 0.0))
        self.assertTrue(holds(edits["reg_outside_x.zrd"], 1399.0, 0.0))

    def test_a_player_who_watches_nothing_keeps_every_region(self) -> None:
        # An empty list in a converted file is null.
        self.base["aiv.zrd"][0][1][5] = None
        self.assertEqual(set(self.edits([2000.0, 5.0, 0.0])), {"aiv.zrd"})

    def test_a_damaged_player_record_is_refused_with_the_name_of_its_file(self) -> None:
        self.base["aiv.zrd"][0][1][5] = [[1, 0]]  # Too short for an entry that watches a region.
        with self.assertRaisesRegex(RecordError, "readerm4.zbd, aiv.zrd: the player's record"):
            self.edits([110.0, 5.0, 80.0])

    def test_a_start_in_a_region_to_stay_out_of_is_refused(self) -> None:
        # As on c4b: going into the first region warns the player, and into the second one loses.
        self.base["aiv.zrd"][0][1][5] = [
            watch("reg_p1", inside=1),
            watch("reg_inside_x", inside=1),
            watch("reg_outside_x", inside=1),
        ]
        self.base["reg_inside_x.zrd"] = square("reg_inside_x", 50.0, 0.0, 400.0, 400.0)
        self.base["reg_outside_x.zrd"] = square("reg_outside_x", 100.0, 50.0, 300.0, 300.0)
        for x, z in ((110.0, 80.0), (60.0, 10.0)):
            with self.assertRaisesRegex(RecordError, f"x {x:.0f}, z {z:.0f} lies where"):
                self.edits([x, 5.0, z])
        self.assertEqual(set(self.edits([-300.0, 5.0, 80.0])), {"aiv.zrd", "reg_p1.zrd"})


class PlanTests(unittest.TestCase):
    """What changes in which archive; the base has missions the map doesn't use."""

    def setUp(self) -> None:
        self.base = {
            ("readerm1", "aiv.zrd"): make_aiv_document(),
            ("readeria1", "aiv.zrd"): make_aiv_document(),
            ("reader", "waynet_1.zrd"): make_waynet_document(),
            ("reader", "waynet_ia1.zrd"): make_waynet_document("waynet_ia1", ("Able",)),
            ("reader", "objectives.zrd"): make_objectives_document(),
        }

    def plan(self, **changes: object) -> dict:
        arguments = {
            "mission_number": 1,
            "has_instant_action": True,
            "start": None,
            "yaw": 0.0,
            "points": [],
        }
        arguments.update(changes)
        before = copy.deepcopy(self.base)
        edits = map_records.plan_edits(lambda *key: self.base[key], **arguments)
        self.assertEqual(self.base, before, "the base documents must not change")
        return edits

    def test_nothing_authored_changes_nothing(self) -> None:
        self.base.clear()  # Not even read, so an unusual base still exports.
        self.assertEqual(self.plan(), {})

    def test_start_and_point_reach_the_mission_and_instant_action(self) -> None:
        points = [NavPoint("Ridge", [1.0, 2.0, 3.0])]
        edits = self.plan(start=[7.0, 8.0, 9.0], yaw=15.0, points=points)
        self.assertEqual(set(edits), {"reader", "readerm1", "readeria1"})
        self.assertEqual(
            set(edits["reader"]), {"waynet_1.zrd", "waynet_ia1.zrd", "objectives.zrd"}
        )
        objectives = pairs(edits["reader"]["objectives.zrd"][0])
        original = pairs(make_objectives_document()[0])
        self.assertEqual(
            objectives["m1"][1][3], ["desc", ["MSG_2"], "valve", ["reach"], "value", [1]]
        )
        self.assertEqual(objectives["m1"][1][1], original["m1"][1][1])
        # Baker never existed in Instant Action's net, and mission 2 isn't part of the map.
        self.assertEqual(objectives["ia1"], original["ia1"])
        self.assertEqual(objectives["m2"], original["m2"])

    def test_a_base_without_instant_action(self) -> None:
        del self.base["readeria1", "aiv.zrd"], self.base["reader", "waynet_ia1.zrd"]
        edits = self.plan(has_instant_action=False, start=[7.0, 8.0, 9.0])
        self.assertEqual(set(edits), {"reader", "readerm1"})

    def test_a_refusal_names_the_file(self) -> None:
        self.base["readerm1", "aiv.zrd"] = [["stealth", [0, [0.0, 0.0, 0.0], 0.0]]]
        with self.assertRaisesRegex(RecordError, r"readerm1\.zbd, aiv\.zrd: 'player'"):
            self.plan(start=[7.0, 8.0, 9.0])


class SpawnNavValidationTests(unittest.TestCase):
    """What the project check accepts and refuses, on a base without object slots too."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "install"
        self.install.mkdir()
        self.cache = self.root / "cache"
        self.out_path = self.root / "out" / "map.mw3pack"
        self.out_path.parent.mkdir()

    def _validate(self, project: MapPackProject) -> tuple:
        return map_world._validate_project_inputs(
            project,
            self.out_path,
            game_root=self.install,
            cache_dir=self.cache,
            replace=False,
        )

    def _project(self, assets: list[MapAsset], base: str = "c4b") -> MapPackProject:
        return MapPackProject(
            pack_id="test-pack",
            pack_title="Test",
            author="test",
            version="1.0.0",
            description="",
            base_operation=base,
            assets=assets,
        )

    def test_spawn_and_nav_need_no_object_slots_on_c4b(self) -> None:
        project = self._project(
            [
                MapAsset("s1", "spawn", "Start", 1.0, 0.0, 2.0, yaw_deg=90.0, faction="player"),
                MapAsset("n1", "nav", "Alpha", 3.0, 0.0, 4.0),
            ]
        )
        self.assertEqual(self._validate(project)[5], "c4b")

    def test_enemy_spawn_is_refused_naming_the_asset(self) -> None:
        project = self._project([MapAsset("s1", "spawn", "Foe Start", 0.0, 0.0, 0.0)])
        with self.assertRaisesRegex(map_world.MapExportError, r"object: Foe Start: .*faction"):
            self._validate(project)

    def test_an_enemy_spawn_does_not_use_up_the_one_start(self) -> None:
        enemy = MapAsset("e1", "spawn", "Enemy", 0.0, 0.0, 0.0, faction="enemy")
        player = MapAsset("p1", "spawn", "Start", 0.0, 0.0, 0.0, faction="player")
        problems = map_world.point_problems([enemy, player])
        self.assertEqual([asset.asset_id for asset, _message in problems], ["e1"])

    def test_two_player_spawns_are_refused(self) -> None:
        project = self._project(
            [
                MapAsset("s1", "spawn", "First", 0.0, 0.0, 0.0, faction="player"),
                MapAsset("s2", "spawn", "Second", 1.0, 0.0, 1.0, faction="player"),
            ]
        )
        with self.assertRaisesRegex(map_world.MapExportError, "Second: a map has one start"):
            self._validate(project)

    def test_eleven_nav_points_are_refused(self) -> None:
        assets = [MapAsset(f"n{i}", "nav", f"P{i}", 0.0, 0.0, 0.0) for i in range(11)]
        with self.assertRaisesRegex(map_world.MapExportError, "room for 10 nav points"):
            self._validate(self._project(assets))

    def test_bad_nav_names_are_refused(self) -> None:
        cases = (
            ("", "1-32"),
            ("   ", "1-32"),
            ("A" * 33, "1-32"),
            ("MSG_Hello", "MSG_"),
            ("Nö", "plain letters"),
            ("tab\tname", "plain letters"),
        )
        for name, fragment in cases:
            with self.subTest(name=name):
                project = self._project([MapAsset("n1", "nav", name, 0.0, 0.0, 0.0)])
                with self.assertRaisesRegex(map_world.MapExportError, fragment):
                    self._validate(project)


def make_ground_scene() -> tuple[list[dict], list[dict]]:
    """A floor quad at y=0 and a hill quad lifted to y=6 by its node's ty.

    Every face winds so the game's directed edge test takes it as ground (its normal
    points up): corner 0, then the corners counterclockwise seen from above.
    """
    world = make_world_node(
        left=-100.0, top=-100.0, right=100.0, bottom=100.0, rows=1, columns=1
    )
    floor_model = make_terrain_model(
        [
            (-100.0, 0.0, -100.0),
            (-100.0, 0.0, 100.0),
            (100.0, 0.0, 100.0),
            (100.0, 0.0, -100.0),
        ]
    )
    floor_model["polygons"] = [{"vertex_indices": [0, 1, 2, 3], "flags": {}}]
    hill_model = make_terrain_model(
        [(-10.0, 0.0, -10.0), (-10.0, 0.0, 10.0), (10.0, 0.0, 10.0), (10.0, 0.0, -10.0)]
    )
    hill_model["polygons"] = [{"vertex_indices": [0, 1, 2, 3], "flags": {}}]
    hill_transform = {
        "RotateTranslateScale": {
            "rotate": {"x": 0.0, "y": 0.0, "z": 0.0},
            "translate": {"x": 0.0, "y": 6.0, "z": 0.0},
            "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
        }
    }
    nodes = [
        world,
        make_terrain_node("floor", 0, floor_model, cell_x=0, cell_z=0),
        make_terrain_node("hill", 1, hill_model, cell_x=0, cell_z=0, transform=hill_transform),
    ]
    return nodes, [floor_model, hill_model]


def _make_two_surface_scene(top_y: float) -> tuple[list[dict], list[dict]]:
    """A floor quad at y=0 over the whole area and one quad at top_y over (0, 0)."""
    world = make_world_node(
        left=-100.0, top=-100.0, right=100.0, bottom=100.0, rows=1, columns=1
    )
    floor_model = make_terrain_model(
        [
            (-100.0, 0.0, -100.0),
            (-100.0, 0.0, 100.0),
            (100.0, 0.0, 100.0),
            (100.0, 0.0, -100.0),
        ]
    )
    floor_model["polygons"] = [{"vertex_indices": [0, 1, 2, 3], "flags": {}}]
    top_model = make_terrain_model(
        [(-5.0, top_y, -5.0), (-5.0, top_y, 5.0), (5.0, top_y, 5.0), (5.0, top_y, -5.0)]
    )
    top_model["polygons"] = [{"vertex_indices": [0, 1, 2, 3], "flags": {}}]
    nodes = [
        world,
        make_terrain_node("floor", 0, floor_model, cell_x=0, cell_z=0),
        make_terrain_node("top", 1, top_model, cell_x=0, cell_z=0),
    ]
    return nodes, [floor_model, top_model]


def _add_surface(
    nodes: list[dict],
    models: list[dict],
    name: str,
    corners: list[tuple[float, float, float]],
    *,
    strip: bool = False,
    active: bool = True,
    altitude_surface: bool = True,
    terrain: bool = True,
    parent: int = 0,
    transform: object = "Initial",
) -> dict:
    """Append one node with one polygon over `corners` (wound up), and return the node."""
    model = make_terrain_model(corners)
    model["polygons"] = [
        {"vertex_indices": list(range(len(corners))), "flags": {"tri_strip": strip}}
    ]
    node = make_terrain_node(name, len(models), model, cell_x=0, cell_z=0, transform=transform)
    node["flags"]["active"] = active
    node["flags"]["terrain"] = terrain
    node["flags"]["altitude_surface"] = altitude_surface
    node["parent_indices"] = [parent]
    nodes.append(node)
    models.append(model)
    return node


class GroundLookupTests(unittest.TestCase):
    def test_all_surfaces_over_a_point_and_translation_honoured(self) -> None:
        nodes, models = make_ground_scene()
        self.assertEqual(sorted(map_scenery.ground_heights(nodes, models, 0.0, 0.0)), [0.0, 6.0])
        self.assertEqual(map_scenery.ground_heights(nodes, models, 50.0, 50.0), [0.0])

    def test_nearest_surface_to_the_authored_height_wins(self) -> None:
        nodes, models = make_ground_scene()
        self.assertEqual(map_scenery.ground_height(nodes, models, 0.0, 0.0, 5.0, "Nav"), 6.0)
        self.assertEqual(map_scenery.ground_height(nodes, models, 0.0, 0.0, 1.0, "Nav"), 0.0)

    def test_a_point_over_water_stands_on_the_bed(self) -> None:
        nodes, models = make_ground_scene()
        models[1]["polygons"][0]["materials"] = [{"material_index": 1, "uv_coords": []}]
        water = map_scenery.water_material_indexes(
            [{"Textured": {"soil": "Default"}}, {"Textured": {"soil": "Water"}}]
        )
        height = map_scenery.ground_height(nodes, models, 0.0, 0.0, 6.0, "Nav", water)
        self.assertEqual(height, 0.0)

    def test_a_node_the_game_skips_for_ground_is_skipped(self) -> None:
        nodes, models = make_ground_scene()
        nodes[2]["flags"]["altitude_surface"] = False
        self.assertEqual(map_scenery.ground_heights(nodes, models, 0.0, 0.0), [0.0])

    def test_outside_the_ground_is_refused_naming_the_asset(self) -> None:
        nodes, models = make_ground_scene()
        with self.assertRaisesRegex(
            map_scenery.SceneryError, r"object: Far Point: .*outside the ground"
        ):
            map_scenery.ground_height(nodes, models, 500.0, 500.0, 0.0, "Far Point")

    def test_non_terrain_nodes_are_not_ground(self) -> None:
        nodes, models = make_ground_scene()
        prop_model = make_terrain_model(
            [
                (-100.0, 99.0, -100.0),
                (-100.0, 99.0, 100.0),
                (100.0, 99.0, 100.0),
                (100.0, 99.0, -100.0),
            ]
        )
        prop_model["polygons"] = [{"vertex_indices": [0, 1, 2, 3], "flags": {}}]
        nodes.append(
            make_terrain_node("prop", 2, prop_model, cell_x=0, cell_z=0, is_terrain=False)
        )
        models.append(prop_model)
        self.assertEqual(sorted(map_scenery.ground_heights(nodes, models, 0.0, 0.0)), [0.0, 6.0])

    def test_ground_reflects_terrain_edits(self) -> None:
        nodes, models = make_ground_scene()
        triangle_model = make_terrain_model(
            [(0.0, 0.0, 0.0), (0.0, 0.0, 50.0), (50.0, 0.0, 0.0)]
        )
        triangle_model["polygons"] = [{"vertex_indices": [0, 1, 2], "flags": {}}]
        nodes.append(make_terrain_node("tilt", 2, triangle_model, cell_x=0, cell_z=0))
        models.append(triangle_model)
        result = map_scenery.apply_terrain_edits(nodes, models, {"0.0,0.0": 30.0})
        self.assertEqual(result.changed_vertices, 1)
        # Plane through (0,30,0), (50,0,0), (0,0,50): y = 30 * (1 - x/50 - z/50).
        heights = map_scenery.ground_heights(nodes, models, 25.0, 5.0)
        self.assertEqual(len(heights), 2)
        self.assertAlmostEqual(sorted(heights)[1], 12.0, delta=1e-6)
        self.assertEqual(sorted(heights)[0], 0.0)

    def test_a_face_seen_from_below_is_not_ground(self) -> None:
        nodes, models = make_ground_scene()
        # The same quad wound the other way faces down, and the game's directed edge
        # test refuses it.
        _add_surface(
            nodes,
            models,
            "ceiling",
            [(-20.0, 50.0, -20.0), (20.0, 50.0, -20.0), (20.0, 50.0, 20.0), (-20.0, 50.0, 20.0)],
        )
        self.assertEqual(sorted(map_scenery.ground_heights(nodes, models, 0.0, 0.0)), [0.0, 6.0])

    def test_a_point_exactly_on_an_outer_edge_is_ground(self) -> None:
        nodes, models = make_ground_scene()
        # (-100, 0) lies exactly on the floor quad's edge; the game's 0.0001 tolerance
        # keeps the point on the ground.
        self.assertEqual(map_scenery.ground_heights(nodes, models, -100.0, 0.0), [0.0])

    def test_a_strip_counts_with_the_games_corner_order(self) -> None:
        nodes, models = make_ground_scene()
        # point_polygon (gmod_hit.cpp 0x0054be40) cuts a strip into (v0, v1, v2) and
        # (v1, v3, v2) — not consecutive triples, whose second triangle would wind
        # down and count for nothing.
        _add_surface(
            nodes,
            models,
            "strip",
            [(30.0, 7.0, 0.0), (30.0, 7.0, 10.0), (40.0, 7.0, 0.0), (40.0, 7.0, 10.0)],
            strip=True,
        )
        # (32, 2) lies in the first triangle; (38, 8) only in the second.
        self.assertEqual(map_scenery.ground_heights(nodes, models, 32.0, 2.0), [0.0, 7.0])
        self.assertEqual(map_scenery.ground_heights(nodes, models, 38.0, 8.0), [0.0, 7.0])

    def test_a_bridge_without_the_terrain_flag_counts(self) -> None:
        nodes, models = make_ground_scene()
        _add_surface(
            nodes,
            models,
            "bridge",
            [(-5.0, 9.0, -5.0), (-5.0, 9.0, 5.0), (5.0, 9.0, 5.0), (5.0, 9.0, -5.0)],
            terrain=False,
        )
        self.assertEqual(
            sorted(map_scenery.ground_heights(nodes, models, 0.0, 0.0)), [0.0, 6.0, 9.0]
        )

    def test_an_inactive_node_is_left_out(self) -> None:
        nodes, models = make_ground_scene()
        nodes[2]["flags"]["active"] = False  # the hill
        self.assertEqual(map_scenery.ground_heights(nodes, models, 0.0, 0.0), [0.0])

    def test_a_child_inherits_its_parents_rotation(self) -> None:
        nodes, models = make_ground_scene()
        yaw_90 = {
            "RotateTranslateScale": {
                "rotate": {"x": 0.0, "y": math.pi / 2, "z": 0.0},
                "translate": {"x": 0.0, "y": 0.0, "z": 0.0},
                "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
            }
        }
        parent = make_terrain_node(
            "rot_parent", 0, models[0], cell_x=0, cell_z=0, transform=yaw_90
        )
        parent["model_index"] = -1  # a grouping node: no model of its own
        nodes.append(parent)
        parent_index = len(nodes) - 1
        # The runtime's matrix for a yaw of +90 degrees turns the child's +x axis
        # toward -z (rotate_y, zmth_matrix.cpp 0x005207b0: Ry = [[c,0,s],[0,1,0],
        # [-s,0,c]]), so this quad — local x in [10, 20], z in [0, 10] — lands at
        # z = -x, over (0..10, -20..-10).
        child = _add_surface(
            nodes,
            models,
            "child_quad",
            [(10.0, 5.0, 0.0), (10.0, 5.0, 10.0), (20.0, 5.0, 10.0), (20.0, 5.0, 0.0)],
            parent=parent_index,
        )
        parent["child_indices"] = [nodes.index(child)]
        self.assertEqual(
            sorted(map_scenery.ground_heights(nodes, models, 5.0, -15.0)), [0.0, 5.0]
        )
        # Where the quad would sit without the rotation, only the floor is.
        self.assertEqual(map_scenery.ground_heights(nodes, models, 15.0, 5.0), [0.0])

    def test_a_part_named_destroyed_does_not_count(self) -> None:
        nodes, models = make_ground_scene()
        _add_surface(
            nodes,
            models,
            "destroyed",
            [(-20.0, 99.0, -20.0), (-20.0, 99.0, 20.0), (20.0, 99.0, 20.0), (20.0, 99.0, -20.0)],
        )
        self.assertEqual(sorted(map_scenery.ground_heights(nodes, models, 0.0, 0.0)), [0.0, 6.0])

    def test_a_node_with_a_damaged_transform_is_left_out(self) -> None:
        nodes, models = make_ground_scene()
        # A transform that is neither "Initial" nor a RotateTranslateScale is damaged.
        _add_surface(
            nodes,
            models,
            "broken",
            [(-20.0, 40.0, -20.0), (-20.0, 40.0, 20.0), (20.0, 40.0, 20.0), (20.0, 40.0, -20.0)],
            transform={"NotARotateTranslateScale": {}},
        )
        self.assertEqual(sorted(map_scenery.ground_heights(nodes, models, 0.0, 0.0)), [0.0, 6.0])

    def test_a_start_under_a_surface_6m_up_is_placed_on_it(self) -> None:
        nodes, models = _make_two_surface_scene(6.0)
        ground = map_scenery.Ground(nodes, models)
        self.assertEqual(
            ground.place(0.0, 0.0, 0.0, "Start", map_scenery.MECH_GROUND_STEP), 6.0
        )

    def test_a_start_under_a_surface_15m_up_stays_below_it(self) -> None:
        nodes, models = _make_two_surface_scene(15.0)
        ground = map_scenery.Ground(nodes, models)
        self.assertEqual(
            ground.place(0.0, 0.0, 0.0, "Start", map_scenery.MECH_GROUND_STEP), 0.0
        )

    def test_a_nav_point_stays_below_a_surface_that_would_lift_a_start(self) -> None:
        nodes, models = _make_two_surface_scene(6.0)
        ground = map_scenery.Ground(nodes, models)
        self.assertEqual(ground.place(0.0, 0.0, 0.0, "Nav", map_scenery.KEEP_SURFACE), 0.0)


# Ours (#1020): these records exercise the archive builder without original game data.
class ObjectiveTriggerTests(unittest.TestCase):
    def setUp(self) -> None:
        self.project = MapPackProject("test-map", "Test Map")
        self.base = {
            ("reader", "objectives.zrd"): make_objectives_document(),
            ("reader", "landmines.zrd"): [[
                "weapon", ["LANDMINE"], "radius", [20.0],
                "m1", [[900.0, 1.0, 900.0]], "m2", [[800.0, 2.0, 800.0]],
            ]],
        }
        for archive in ("readerm1", "readerm4", "readeria1"):
            self.base[archive, "aiv.zrd"] = make_aiv_document()
            self.base[archive, "valves.zrd"] = [["boundary", ["value", [0]]]]

    def compile(self, *, edits=None, names=None, ground=None, mission=1, instant=True,
                objects=None) -> dict:
        if objects is None:
            objects = [
                {"asset_id": "b1", "name": "bunker_02",
                 "definitions": [{"name": "bunker_02", "anim_name": "hit_bunker02"}],
                 "has_healthy_subnode": True},
                {"asset_id": "t1", "name": "turret_03"},
            ]
        return map_objectives.plan_edits(
            self.project, lambda archive, name: self.base[archive, name],
            mission_number=mission, has_instant_action=instant,
            objects=objects,
            edits=edits or {}, reserved_names=names or set(),
            ground=ground or (lambda point, label: point[0] / 10.0 + point[2] / 20.0),
        )

    def goal(self, target: str, group: str = "primary", **fields) -> None:
        self.project.objectives[group].append({"desc": f"Reach {target}", "target": target,
                                               **fields})

    def test_field_bases_lose_a_map_with_its_own_goals_only_if_it_asks_for_that(self) -> None:
        self.goal("any_enemy")
        block = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(block["field_bases"], ["off"])
        self.project.objectives["protect_field_bases"] = True
        block = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertNotIn("field_bases", block)
        # A block that already has the word doesn't keep it, and never gets it twice.
        document = self.base["reader", "objectives.zrd"]
        block = document[0][document[0].index("m1") + 1]
        block += ["field_bases", ["off"]]
        self.assertNotIn("field_bases",
                         pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"]))
        self.project.objectives["protect_field_bases"] = False
        compiled = pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"]
        self.assertEqual(compiled.count("field_bases"), 1)
        self.project.objectives["protect_field_bases"] = "yes"
        self.assertEqual(map_objectives.check_objectives(self.project),
                         ["Objectives protect_field_bases: must be true or false."])

    def titled(self, title: str, edits=None, mission: int = 1) -> dict:
        return map_objectives.put_title(
            title, lambda archive, name: self.base[archive, name],
            mission_number=mission, edits=edits or {},
        )

    def test_the_maps_title_heads_its_mission_and_everything_else_stays(self) -> None:
        before = copy.deepcopy(self.base)
        stock = pairs(before["reader", "objectives.zrd"][0])
        blocks = pairs(self.titled("Frozen Pass")["reader"]["objectives.zrd"][0])
        self.assertEqual(blocks["m1"][:2], ["desc", ["Frozen Pass"]])
        self.assertEqual(pairs(blocks["m1"][2:]), pairs(stock["m1"]))
        self.assertEqual({name: value for name, value in blocks.items() if name != "m1"},
                         {name: value for name, value in stock.items() if name != "m1"})
        self.assertEqual(self.base, before)

    def test_the_title_keeps_the_maps_own_goals_and_replaces_an_older_title(self) -> None:
        self.goal("any_enemy")
        compiled = self.compile()
        once = self.titled("First", compiled)
        block = pairs(self.titled("Second Name", once)["reader"]["objectives.zrd"][0])["m1"]
        self.assertEqual(block.count("desc"), 1)
        goals = pairs(compiled["reader"]["objectives.zrd"][0])["m1"]
        self.assertEqual(pairs(block), {"desc": ["Second Name"], **pairs(goals)})

    def test_a_title_is_stored_as_text_the_game_can_show_and_not_mistake(self) -> None:
        for title, stored in (("primary", "primary "), ("Zürich  Nord", "Zurich Nord")):
            with self.subTest(title=title):
                block = pairs(self.titled(title)["reader"]["objectives.zrd"][0])["m1"]
                self.assertEqual(block[:2], ["desc", [stored]])
        # Nothing of this title is in the game's fonts, so the base's own heading stays.
        self.assertEqual(self.titled("\u5c71\u9053"), {})

    def test_each_target_compiles_to_the_readers_form_and_other_blocks_stay(self) -> None:
        self.project.assets = [
            MapAsset("b1", "bunker", "Bunker", 0.0, 0.0, 0.0),
            MapAsset("t1", "turret_srm", "Turret", 0.0, 0.0, 0.0),
            MapAsset("n1", "nav", "Ridge", 300.0, 0.0, 300.0),
            MapAsset("e1", "trig_evac", "Evac", 200.0, 0.0, 200.0),
        ]
        for target in ("any_enemy", "b1", "t1", "n1", "trig_evac"):
            self.goal(target, completed=True)
        self.goal("e1", "secondary")
        self.base["readerm1", "aiv.zrd"][0].extend([
            "friend_01", [2, [0.0, 0.0, 0.0], 0.0, 1],
            "neutral_01", [2, [0.0, 0.0, 0.0], 0.0, 0],
            "transport_01", [2, [0.0, 0.0, 0.0], 0.0],
        ])
        before = copy.deepcopy(self.base)
        result = self.compile()
        blocks = pairs(result["reader"]["objectives.zrd"][0])
        groups = pairs(blocks["m1"])
        primary = groups["primary"]
        self.assertEqual(primary[:2], ["destroy_entity", [
            "desc", ["Reach any_enemy"], "enemy_01", "transport_01",
        ]])
        self.assertEqual(primary[2:4], ["node_change", [
            "desc", ["Reach b1"], "node", ["bunker_02", "healthy"], "state", ["inactive"],
        ]])
        self.assertEqual(primary[4:6], ["destroy_entity", ["desc", ["Reach t1"], "turret_03"]])
        self.assertEqual(primary[6:8], ["reach_area", [
            "desc", ["Reach n1"], "nav", ["Able"], "radius", [50.0],
        ]])
        self.assertEqual(groups["final"], ["valve_change", [
            "desc", ["Reach trig_evac"], "valve", ["map_trigger_1"], "value", [1],
        ]])
        self.assertEqual(groups["secondary"][0], "valve_change")
        self.assertEqual(blocks["m2"], pairs(before["reader", "objectives.zrd"][0])["m2"])
        self.assertEqual(blocks["ia1"], pairs(before["reader", "objectives.zrd"][0])["ia1"])
        self.assertEqual(self.base, before)

    def test_goals_that_can_never_or_at_once_be_met_are_refused(self) -> None:
        # The game wins a mission through its primary goals only.
        self.goal("any_enemy", "secondary")
        self.assertIn("needs a primary goal",
                      " ".join(map_objectives.check_objectives(self.project)))
        self.goal("any_enemy")
        self.assertEqual(map_objectives.check_objectives(self.project), [])
        self.project.objectives["final"] = [{"desc": "Leave", "target": "any_enemy"}]
        self.assertIn("isn't read", " ".join(map_objectives.check_objectives(self.project)))
        del self.project.objectives["final"]

        start = pairs(self.base["readerm1", "aiv.zrd"][0])["player"][1]
        evac = MapAsset("e1", "trig_evac", "Evac", start[0] + 30.0, 0.0, start[2])
        self.project.assets = [evac]
        self.compile()  # Without a goal on it, a trigger around the start is allowed.
        self.goal("e1")
        with self.assertRaisesRegex(RecordError, "starts inside"):
            self.compile()
        evac.trigger_radius = 20.0
        self.compile()

    def test_audio_actions_use_only_mission_loaded_sound_names(self) -> None:
        asset = MapAsset("a1", "trig_sensor", "Callout", 0.0, 0.0, 0.0)
        self.project.assets = [asset]
        for audio, expected in (
            ("betty_alarm", "mech_warning"),
            ("radio_clan_incoming", "Enemy_Male1_Engage1"),
            ("hq_roger", "affirmative"),
            ("dropship_inbound", "com_mech"),
        ):
            for action in ("sound_alarm", "radio_callout"):
                with self.subTest(audio=audio, action=action):
                    asset.trigger_audio = audio
                    asset.trigger_action = action
                    valves = self.compile()["readerm1"]["valves.zrd"]
                    self.assertEqual(pairs(valves[0])["map_trigger_1"], [
                        "value", [0], "sound_once", [expected, 1],
                    ])

    def test_evac_alone_and_implicit_object_goals_keep_their_order(self) -> None:
        self.project.assets = [MapAsset("e1", "trig_evac", "Evac", 200.0, 0.0, 200.0)]
        self.goal("e1")
        groups = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(groups["primary"][0], "valve_change")
        self.assertEqual(groups["final"], [])
        self.project.assets.append(MapAsset("b1", "bunker", "Bunker", 0.0, 0.0, 0.0,
                                            is_objective=True, objective_desc="Destroy bunker"))
        groups = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(groups["primary"], ["node_change", [
            "desc", ["Destroy bunker"], "node", ["bunker_02", "healthy"], "state", ["inactive"],
        ]])
        self.goal("b1", "secondary")
        groups = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(groups["primary"][0], "valve_change")
        self.assertEqual(groups["secondary"][0], "node_change")

    def test_empty_goals_leave_objectives_alone_and_triggers_compose_with_start_edits(self) -> None:
        self.assertEqual(self.compile(), {})
        self.project.assets = [MapAsset("s1", "trig_sensor", "Sensor", 3.0, 2.0, 5.0,
                                        trigger_action="radio_callout", trigger_audio="hq_roger",
                                        trigger_message="Hold 50% here")]
        existing = {"readerm1": {"aiv.zrd": make_aiv_document()}}
        map_records.move_player_start(existing["readerm1"]["aiv.zrd"], [7.0, 8.0, 9.0], 20.0)
        before = copy.deepcopy(existing)
        result = self.compile(edits=existing, names={"map_trigger_1", "reg_map_trigger_2"})
        self.assertNotIn("reader", result)
        for archive in ("readerm1", "readeria1"):
            region = result[archive]["reg_map_trigger_3.zrd"]
            self.assertEqual(len(map_records._corners(region)), 16)
            # The game drops a region whose version or name isn't the expected one.
            self.assertEqual(region[0][:4], ["version", [108], "name", ["reg_map_trigger_3"]])
            self.assertTrue(holds(region, 3.0, 5.0))
            self.assertFalse(holds(region, 100.0, 100.0))
            player = pairs(result[archive]["aiv.zrd"][0])["player"]
            watches = pairs(player[4:])["vlist"]
            self.assertEqual(watches[0], watch("reg_other", inside=1))
            self.assertEqual(watches[-1], [1, 0, 0.0, 0, 0, 0.0, 0, 0.0, 1,
                                           "reg_map_trigger_3", 0, 0.0, 0, 0.0, 1,
                                           "map_trigger_3", 0])
            valve = pairs(result[archive]["valves.zrd"][0])["map_trigger_3"]
            self.assertEqual(valve, ["value", [0], "sound_once", ["affirmative", 1],
                                     "message", ["Hold 50% here", 1]])
        self.assertEqual(pairs(result["readerm1"]["aiv.zrd"][0])["player"][1], [7.0, 8.0, 9.0])
        self.assertEqual(existing, before)

    def test_failure_group_needs_only_surviving_valves(self) -> None:
        self.goal("any_enemy")
        block = pairs(self.base["reader", "objectives.zrd"][0])["m1"]
        # The player's existing vlist creates "valve" without an action record for it.
        for valve, expected in (("boundary", True), ("valve", True), ("missing", False)):
            failure = ["valve_change", ["valve", [valve], "value", [1]]]
            block[:] = ["desc", ["Map"], "fail", failure]
            groups = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
            self.assertEqual(groups["fail"], failure if expected else [])
            self.assertEqual(groups["desc"], ["Map"])

    def test_each_failure_condition_survives_on_its_own(self) -> None:
        self.goal("any_enemy")
        block = pairs(self.base["reader", "objectives.zrd"][0])["m1"]
        boundary = ["valve_change", ["valve", ["boundary"], "value", [1]]]
        lost_building = ["node_change", ["node", ["hangar_01"], "state", ["inactive"]]]
        both = ["obj_list", ["list", lost_building + boundary]]  # Lost only when both hold.
        block[:] = ["fail", ["silent", [1]] + lost_building + boundary + both]
        groups = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(groups["fail"], ["silent", [1]] + boundary)
        block[:] = ["fail", ["silent", [1]] + lost_building]
        groups = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(groups["fail"], [])

    def test_no_text_is_stored_as_a_field_name_the_game_knows(self) -> None:
        # The game searches the whole record for a field's name, the texts included.
        # Every name mech_objective.cpp and zrdrvalve.cpp look for:
        goal_fields = (
            "active button cmd cond_salvage desc entity fail final goal_count group key list m1 "
            "nav node part persist point primary radius salvage secondary set_valve silent "
            "simultaneous sound state test value valve velocity visible weapon"
        ).split()
        valve_fields = (
            "all_nonzero all_zero animation animation_once any_nonzero any_zero attack_strategy "
            "canleave delayupdate destroy message missionabort missioncomplete missionreset "
            "namelist scan_aim scan_hit scan_time setteam shutdown sound sound_once teleport "
            "update value"
        ).split()
        for name in sorted({*goal_fields, *valve_fields}):
            with self.subTest(text=name):
                self.project.assets = [
                    MapAsset("s1", "trig_sensor", "Sensor", 300.0, 2.0, 5.0,
                             trigger_action="radio_callout", trigger_audio="hq_roger",
                             trigger_message=name),
                ]
                self.project.objectives = {
                    "primary": [{"desc": name, "target": "any_enemy"}], "secondary": [],
                }
                result = self.compile()
                goal = pairs(pairs(result["reader"]["objectives.zrd"][0])["m1"])["primary"]
                self.assertEqual(goal[1][:2], ["desc", [f"{name} "]])
                valve = pairs(result["readerm1"]["valves.zrd"][0])["map_trigger_1"]
                self.assertEqual(valve[-2:], ["message", [f"{name} ", 1]])

    def test_mines_use_float_ground_points_keep_base_mines_and_only_m_blocks(self) -> None:
        self.project.assets = [MapAsset("m1", "trig_minefield", "Mines", 0.0, 9.0, 0.0,
                                        trigger_radius=500.0)]
        result = self.compile()
        mines = pairs(result["reader"]["landmines.zrd"][0])
        self.assertEqual(mines["weapon"], ["LANDMINE"])
        self.assertEqual(mines["radius"], [20.0])
        self.assertEqual(mines["m1"][0], [900.0, 1.0, 900.0])
        self.assertEqual(mines["m2"], [[800.0, 2.0, 800.0]])
        self.assertNotIn("ia1", mines)
        self.assertEqual(len(mines["m1"]), 121)
        for x, height, z in mines["m1"][1:]:
            self.assertIsInstance(x, float)
            self.assertIsInstance(height, float)
            self.assertIsInstance(z, float)
            self.assertLessEqual(math.hypot(x, z), 500.00001)
            self.assertAlmostEqual(height, x / 10.0 + z / 20.0)
        def missing_ground(point, label):
            raise map_scenery.SceneryError(f"{label}: outside the ground")

        with self.assertRaisesRegex(map_scenery.SceneryError, "Mines: outside the ground"):
            self.compile(ground=missing_ground)
        self.project.base_operation = "c4b"
        result = self.compile(mission=4, instant=False)
        self.assertNotIn("readeria1", result)
        self.assertEqual(len(pairs(result["reader"]["landmines.zrd"][0])["m4"]), 120)

    def test_unknown_ambiguous_and_unplaced_targets_are_named_once_per_goal(self) -> None:
        self.project.assets = [MapAsset("e1", "trig_evac", "First", 0.0, 0.0, 0.0),
                               MapAsset("e2", "trig_evac", "Second", 0.0, 0.0, 0.0)]
        for target in ("unknown", "trig_evac", "spawn"):
            self.goal(target, id=f"bad-{target}")
        problems = map_objectives.check_objectives(self.project)
        self.assertEqual(len(problems), 3)
        for target, problem in zip(("unknown", "trig_evac", "spawn"), problems, strict=True):
            self.assertIn(f"bad-{target}", problem)
        with self.assertRaisesRegex(RecordError, "bad-unknown"):
            self.compile()

    def test_bad_triggers_and_missing_enemy_records_are_refused(self) -> None:
        asset = MapAsset("s1", "trig_sensor", "Alarm", 0.0, 0.0, 0.0)
        self.project.assets = [asset]
        for field, value, expected in (
            ("trigger_action", "spawn_ambush", "placed enemies"),
            ("trigger_audio", "custom_file", "custom_file"),
            ("trigger_radius", float("nan"), "5 and 500"),
            ("trigger_message", "two\nlines", "one line"),
        ):
            with self.subTest(field=field):
                original = getattr(asset, field)
                setattr(asset, field, value)
                self.assertIn(expected, " ".join(map_objectives.check_objectives(self.project)))
                setattr(asset, field, original)
        self.project.assets = []
        self.goal("any_enemy", id="clear-area")
        self.base["readerm1", "aiv.zrd"][0] = self.base["readerm1", "aiv.zrd"][0][:4]
        with self.assertRaisesRegex(RecordError, "clear-area.*no team 2"):
            self.compile()

    def test_null_lists_in_converted_archives_are_read_as_empty(self) -> None:
        # A converted archive writes every empty list as null.
        mines = self.base["reader", "landmines.zrd"][0]
        mines[mines.index("m1") + 1] = None
        player = pairs(self.base["readerm1", "aiv.zrd"][0])["player"]
        player[player.index("vlist") + 1] = None
        objectives = self.base["reader", "objectives.zrd"][0]
        objectives[objectives.index("m1") + 1] = None
        self.project.assets = [MapAsset("m1", "trig_minefield", "Mines", 0.0, 9.0, 0.0,
                                        trigger_radius=15.0)]
        self.goal("any_enemy")
        result = self.compile()
        mines = pairs(result["reader"]["landmines.zrd"][0])
        self.assertEqual(len(mines["m1"]), 7)  # The field's own points, and no stock ones.
        self.assertEqual(mines["m2"], [[800.0, 2.0, 800.0]])
        watches = pairs(pairs(result["readerm1"]["aiv.zrd"][0])["player"][4:])["vlist"]
        self.assertEqual(len(watches), 1)
        groups = pairs(pairs(result["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(groups["primary"][0], "destroy_entity")
        self.assertEqual(groups["fail"], [])

    def test_an_objectives_block_that_is_not_a_record_is_refused_by_name(self) -> None:
        self.goal("any_enemy")
        objectives = self.base["reader", "objectives.zrd"][0]
        objectives[objectives.index("m1") + 1] = ["desc"]  # A name without its value.
        with self.assertRaisesRegex(RecordError, "objectives.zrd: m1 is not a list"):
            self.compile()

    def test_a_repair_station_cannot_be_a_goal_target(self) -> None:
        self.project.assets = [MapAsset("r1", "repair_station", "Repair", 0.0, 0.0, 0.0)]
        self.goal("r1")
        self.assertIn("can't be destroyed", " ".join(map_objectives.check_objectives(self.project)))
        with self.assertRaisesRegex(RecordError, "can't be destroyed"):
            self.compile()

    def test_a_goal_on_an_object_without_a_destruction_animation_is_refused(self) -> None:
        self.project.assets = [MapAsset("b1", "bunker", "Bunker", 0.0, 0.0, 0.0)]
        self.goal("b1")
        self.assertEqual(map_objectives.check_objectives(self.project), [])
        for placed in (
            {"asset_id": "b1", "name": "bunker_02"},
            {"asset_id": "b1", "name": "bunker_02", "definitions": [{}],
             "has_healthy_subnode": False},
        ):
            with self.subTest(placed=placed):
                with self.assertRaisesRegex(RecordError, "can never be met"):
                    self.compile(objects=[placed])

    def test_text_longer_than_255_characters_is_refused(self) -> None:
        asset = MapAsset("s1", "trig_sensor", "Alarm", 0.0, 0.0, 0.0)
        self.project.assets = [asset]
        asset.trigger_message = "x" * 256
        self.assertIn("at most 255 characters",
                      " ".join(map_objectives.check_objectives(self.project)))
        asset.trigger_message = "x" * 255
        self.assertEqual(map_objectives.check_objectives(self.project), [])
        self.goal("any_enemy", id="long", desc="y" * 256)
        self.assertIn("description needs at most 255 characters",
                      " ".join(map_objectives.check_objectives(self.project)))
        self.project.objectives["primary"][-1]["desc"] = "y" * 255
        self.assertEqual(map_objectives.check_objectives(self.project), [])

    def test_a_nav_goal_within_50_metres_of_the_start_is_refused(self) -> None:
        start = pairs(self.base["readerm1", "aiv.zrd"][0])["player"][1]
        nav = MapAsset("n1", "nav", "Ridge", start[0] + 30.0, 0.0, start[2])
        self.project.assets = [nav]
        self.goal("n1")
        with self.assertRaisesRegex(RecordError, "within 50 metres"):
            self.compile()
        nav.x = start[0] + 80.0
        groups = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(groups["primary"][0], "reach_area")

    def test_saved_but_unused_values_are_refused(self) -> None:
        for kind in ("spawn", "nav", "trig_sensor"):
            asset = MapAsset("s1", kind, "Point", 0.0, 0.0, 0.0, is_objective=True)
            self.project.assets = [asset]
            problems = " ".join(map_objectives.check_objectives(self.project))
            self.assertIn("can't be a goal", problems)
        self.project.assets = []
        self.project.objectives["fail"] = [{"desc": "Lose", "target": "any_enemy"}]
        self.assertIn("Objectives fail: isn't read",
                      " ".join(map_objectives.check_objectives(self.project)))
        del self.project.objectives["fail"]
        # An action that emits no sound still can't carry an unknown audio name.
        asset = MapAsset("e1", "trig_evac", "Evac", 200.0, 0.0, 200.0, trigger_audio="explosion")
        self.project.assets = [asset]
        self.assertIn("unsupported trigger_audio",
                      " ".join(map_objectives.check_objectives(self.project)))

    def test_evac_routing_follows_the_action_not_the_trigger_type(self) -> None:
        sensor = MapAsset("s1", "trig_sensor", "Sensor", 200.0, 0.0, 200.0,
                          trigger_action="evac_complete")
        evac = MapAsset("e1", "trig_evac", "Evac", 300.0, 0.0, 300.0,
                        trigger_action="sound_alarm")
        self.project.assets = [sensor, evac]
        self.goal("s1", id="sensor-evac")
        self.goal("e1", id="evac-alarm")
        groups = pairs(pairs(self.compile()["reader"]["objectives.zrd"][0])["m1"])
        self.assertEqual(groups["final"], ["valve_change", [
            "desc", ["Reach s1"], "valve", ["map_trigger_1"], "value", [1]]])
        self.assertEqual(groups["primary"], ["valve_change", [
            "desc", ["Reach e1"], "valve", ["map_trigger_2"], "value", [1]]])

    def test_reserved_names_are_matched_without_regard_to_case(self) -> None:
        self.project.assets = [MapAsset("s1", "trig_sensor", "Sensor", 3.0, 2.0, 5.0)]
        result = self.compile(names={"Reg_Map_Trigger_1", "MAP_TRIGGER_2"})
        valve = pairs(result["readerm1"]["valves.zrd"][0])
        self.assertIn("map_trigger_3", valve)
        self.assertNotIn("map_trigger_1", valve)


class ManifestEntryTests(unittest.TestCase):
    """A record the pack adds to an archive is listed in its manifest, once, last."""

    def test_a_new_record_is_appended_once_last_with_the_made_comment(self) -> None:
        manifest = [
            {"name": "aiv.zrd", "flags": 45991, "info": {"Valid": {"comment": "c", "datetime": "d"}}},
            {"name": "waynet_1.zrd", "flags": 45991, "info": {"Valid": {"comment": "c", "datetime": "d"}}},
        ]
        self.assertTrue(map_records.add_manifest_entry(manifest, "player_loadout.zrd"))
        self.assertEqual(len(manifest), 3)
        self.assertEqual(manifest[-1]["name"], "player_loadout.zrd")
        self.assertEqual(manifest[-1]["flags"], 45991)
        self.assertEqual(
            manifest[-1]["info"]["Valid"],
            {"comment": "Made by Mod Studio", "datetime": map_records.MADE_DATETIME},
        )
        # Listed already: not added again, and the order stays.
        self.assertFalse(map_records.add_manifest_entry(manifest, "player_loadout.zrd"))
        self.assertEqual(len(manifest), 3)
        self.assertFalse(map_records.add_manifest_entry(manifest, "aiv.zrd"))
        self.assertEqual([entry["name"] for entry in manifest][-1], "player_loadout.zrd")

    def test_a_manifest_that_is_not_a_list_is_refused(self) -> None:
        with self.assertRaises(RecordError):
            map_records.add_manifest_entry({"name": "x"}, "player_loadout.zrd")


if __name__ == "__main__":
    unittest.main()
