"""The start and nav points a map pack writes into the base world's reader records."""

from __future__ import annotations

import copy
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor.core import map_records, map_scenery, map_world
from editor.core.map_pack import MapAsset, MapPackProject
from editor.core.map_records import NavPoint, RecordError
from test_map_pack_scenery import make_terrain_model, make_terrain_node, make_world_node


def pairs(record: list) -> dict:
    """A record's names and values as a dict, for readable assertions."""
    return dict(zip(record[::2], record[1::2], strict=True))


def make_aiv_document() -> list:
    """The form of the game's aiv.zrd, with made-up values."""
    return [
        [
            "player",
            [0, [10.0, 0.0, -20.0], 90.0, 1, "vlist", [[1.0, 2.0, 3.0, 4.0]]],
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
                    [12, [1.0, 2.0, 3.0], [2], "name", ["Ridge"], "auxname", ["Able"]],
                    "node_02",
                    [12, [4.0, 5.0, 6.0], None, "name", ["Gate"], "auxname", ["Baker"]],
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
    """A floor quad at y=0 and a hill quad lifted to y=6 by its node's ty."""
    world = make_world_node(
        left=-100.0, top=-100.0, right=100.0, bottom=100.0, rows=1, columns=1
    )
    floor_model = make_terrain_model(
        [
            (-100.0, 0.0, -100.0),
            (100.0, 0.0, -100.0),
            (100.0, 0.0, 100.0),
            (-100.0, 0.0, 100.0),
        ]
    )
    floor_model["polygons"] = [{"vertex_indices": [0, 1, 2, 3], "flags": {}}]
    hill_model = make_terrain_model(
        [(-10.0, 0.0, -10.0), (10.0, 0.0, -10.0), (10.0, 0.0, 10.0), (-10.0, 0.0, 10.0)]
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


class GroundLookupTests(unittest.TestCase):
    def test_all_surfaces_over_a_point_and_translation_honoured(self) -> None:
        nodes, models = make_ground_scene()
        self.assertEqual(sorted(map_scenery.ground_heights(nodes, models, 0.0, 0.0)), [0.0, 6.0])
        self.assertEqual(map_scenery.ground_heights(nodes, models, 50.0, 50.0), [0.0])

    def test_nearest_surface_to_the_authored_height_wins(self) -> None:
        nodes, models = make_ground_scene()
        self.assertEqual(map_scenery.ground_height(nodes, models, 0.0, 0.0, 5.0, "Nav"), 6.0)
        self.assertEqual(map_scenery.ground_height(nodes, models, 0.0, 0.0, 1.0, "Nav"), 0.0)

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
                (100.0, 99.0, -100.0),
                (100.0, 99.0, 100.0),
                (-100.0, 99.0, 100.0),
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
            [(0.0, 0.0, 0.0), (50.0, 0.0, 0.0), (0.0, 0.0, 50.0)]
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
