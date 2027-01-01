"""Placed enemy mechs: the aiv.zrd records, nets, valves and goals a map pack writes."""

from __future__ import annotations

import copy
import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
for _path in (str(MOD_TOOLS_DIR), str(TESTS_DIR)):
    if _path not in sys.path:
        sys.path.insert(0, _path)

from editor.core import formats, map_cache, map_enemies, map_objectives, map_records, map_scenery
from editor.core import map_pack
from editor.core.map_pack import MapAsset, MapPackProject, TerrainConfig
from editor.core.map_records import NavPoint
from test_map_pack_cache import authored_maps
from test_map_pack_records import make_waynet_document
from test_map_pack_world import _sample_gamez_scene, _sample_interp_entries


def pairs(record: list) -> dict:
    """A record's names and values as a dict, for readable assertions."""
    return dict(zip(record[::2], record[1::2], strict=True))


def make_aiv_document() -> list:
    """The form of the game's aiv.zrd: the player, the stealth camera, mechs and vehicles."""
    return [
        [
            "player",
            [0, [10.0, 0.0, -20.0], 90.0, 1, "vlist",
             [[1, 0, 0.0, 0, 0, 0.0, 0, 0.0, 1, "reg_other", 0, 0.0, 0, 0.0, 1, "opening", 0]]],
            "stealth",
            [0, [1.0, 2.0, 3.0], 45.0],
            # A team 2 mech, with its vlist standing in the middle of its tags.
            "owens_01",
            [4, [5.0, 0.0, 5.0], 0.0, 2,
             "params", [500.0, 1, 100.0, 1000.0, 0.0, 0.0, 0.0, 0.0, 0.0],
             "p2", [0, 1, 0, 0, 0.0, 0.0, 0.0, 0.0],
             "p10", [3, 7],
             "vlist", [[1, 0, 0.0, 0, 0, 0.0, 0, 0.0, 1, "reg_other",
                        0, 0.0, 0, 0.0, 1, "story_valve", 0]],
             "p12", ["owens", 0, 0],
             "pilot", ["MSG_Stock_Pilot", "can_configure", [1]]],
            # A team 2 mech of another kind: the template for a madcat enemy.
            "madcat_01",
            [5, [6.0, 0.0, 6.0], 0.0, 2,
             "params", [2000.0, 0, 1000.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
             "p2", [1, 0, 0, 0, 0.0, 0.0, 0.0, 0.0],
             "p12", ["madcat", 0, 0],
             "pilot", ["MSG_Other_Pilot", "can_configure", [1]]],
            # A team 2 mech without p2, as a few stock ones are: never a template.
            "thor_01",
            [6, [6.5, 0.0, 6.5], 0.0, 2,
             "params", [1500.0, 0, 100.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
             "p12", ["thor", 0, 0],
             "pilot", ["MSG_Incomplete_Pilot"]],
            # A team 2 elemental: never a template.
            "elemental_01",
            [1, [7.0, 0.0, 7.0], 0.0, 2, "p12", ["elemental", 0, 0]],
            # A team 2 vehicle: never a template, and it leaves with the other enemies.
            "bulldog_01",
            [3, [8.0, 0.0, 8.0], 0.0, 2],
        ]
    ]


def make_valves_document() -> list:
    return [
        [
            "opening", ["value", [0]],
            "boundary", ["value", [0]],
        ]
    ]


def make_objectives_document() -> list:
    return [
        [
            "m1",
            [
                "primary",
                [
                    "destroy_entity",
                    ["desc", ["MSG_1"], "owens_01", "bulldog_01"],
                    "valve_change",
                    ["desc", ["MSG_2"], "valve", ["opening"], "value", [1]],
                ],
                "fail",
                ["valve_change", ["valve", ["boundary"], "value", [1]]],
            ],
            "m2",
            ["primary", ["valve_change", ["valve", ["other"], "value", [1]]]],
        ]
    ]


def make_project(assets: list[MapAsset]) -> MapPackProject:
    project = MapPackProject(pack_id="test_pack", pack_title="Test", base_operation="c1")
    project.assets = assets
    return project


def enemy_asset(**overrides) -> MapAsset:
    values = dict(
        asset_id="raider1", asset_type="mech_owens", name="", x=100.0, y=0.0, z=200.0,
        yaw_deg=45.0, faction="enemy", ai_stance="guard", ai_range="medium",
        ai_skill="regular", ai_retreat_health=15,
    )
    values.update(overrides)
    return MapAsset(**values)


def flat_ground(point, label, step):
    return 3.0


def recording_ground(calls: list) -> object:
    def ground(point, label, step):
        calls.append((list(point), label, step))
        return 3.0

    return ground


class EnemyCheckTests(unittest.TestCase):
    def test_valid_enemies_pass_and_saved_only_fields_are_not_refused(self):
        project = make_project([enemy_asset()])
        self.assertEqual(map_enemies.check_enemies(project), [])
        # ai_skill and ai_retreat_health stay saved in the project only, so no
        # record field holds them and their values are not refused.
        odd = make_project([enemy_asset(ai_skill="nonsense", ai_retreat_health=999)])
        self.assertEqual(map_enemies.check_enemies(odd), [])

    def test_bad_mechs_factions_stances_and_ranges_are_refused(self):
        for bad in ("mech_hatamoto", "mech_elemental", "mech_"):
            with self.subTest(bad=bad):
                project = make_project([enemy_asset(asset_type=bad)])
                self.assertIn("is not one of the game's mechs",
                              map_enemies.check_enemies(project)[0])
        for faction in ("friendly", "neutral"):
            with self.subTest(faction=faction):
                project = make_project([enemy_asset(faction=faction)])
                self.assertIn("only enemy mechs can be placed",
                              map_enemies.check_enemies(project)[0])
        project = make_project([enemy_asset(ai_stance="roam")])
        self.assertIn("ai_stance", map_enemies.check_enemies(project)[0])
        project = make_project([enemy_asset(ai_range="huge")])
        self.assertIn("ai_range", map_enemies.check_enemies(project)[0])

    def test_a_patrol_needs_nav_points(self):
        project = make_project([enemy_asset(ai_stance="patrol")])
        self.assertIn("nav points", map_enemies.check_enemies(project)[0])
        project.assets.append(MapAsset("n1", "nav", "Alpha", 1.0, 0.0, 1.0))
        self.assertEqual(map_enemies.check_enemies(project), [])

    def test_at_most_24_enemies(self):
        project = make_project([enemy_asset(asset_id=f"e{i:02d}") for i in range(24)])
        self.assertEqual(map_enemies.check_enemies(project), [])
        project.assets.append(enemy_asset(asset_id="e24"))
        self.assertIn("at most 24", map_enemies.check_enemies(project)[0])

    def test_an_ambush_no_trigger_wakes_is_refused_by_name(self):
        close = enemy_asset(asset_id="close", ai_stance="ambush", x=10.0, z=10.0)
        far = enemy_asset(asset_id="far", ai_stance="ambush", x=900.0, z=900.0)
        trig = MapAsset("t1", "trig_ambush", "Line", 0.0, 0.0, 0.0, trigger_radius=50.0)
        problems = map_enemies.check_enemies(make_project([close, far, trig]))
        self.assertTrue(any("far" in problem for problem in problems))
        self.assertFalse(any("close" in problem for problem in problems))
        problems = map_enemies.check_enemies(make_project([close]))
        self.assertTrue(
            any("close" in problem and "ambush trigger" in problem for problem in problems)
        )

    def test_a_spawn_ambush_trigger_without_ambush_is_refused(self):
        trig = MapAsset("t1", "trig_ambush", "Line", 0.0, 0.0, 0.0, trigger_radius=50.0)
        problems = map_enemies.check_enemies(make_project([trig]))
        self.assertTrue(any("no enemy to wake" in problem for problem in problems))

    def test_woken_by_picks_those_inside_else_the_nearest(self):
        inside1 = enemy_asset(asset_id="a", ai_stance="ambush", x=10.0, z=0.0)
        inside2 = enemy_asset(asset_id="b", ai_stance="ambush", x=0.0, z=20.0)
        outside = enemy_asset(asset_id="c", ai_stance="ambush", x=30.0, z=0.0)
        trig = MapAsset("t1", "trig_ambush", "Line", 0.0, 0.0, 0.0, trigger_radius=25.0)
        self.assertEqual(map_enemies.woken_by(trig, [inside1, inside2, outside]),
                         [inside1, inside2])
        far_trig = MapAsset("t2", "trig_ambush", "Far", 0.0, 0.0, 0.0, trigger_radius=5.0)
        self.assertEqual(map_enemies.woken_by(far_trig, [inside1, outside]), [inside1])

    def test_objectives_check_refuses_an_ambush_without_a_trigger(self):
        project = make_project([enemy_asset(ai_stance="ambush")])
        problems = map_objectives.check_objectives(project)
        self.assertTrue(any("no trigger wakes it" in problem for problem in problems))


class EnemyPlanTests(unittest.TestCase):
    def load(self, archive, name):
        documents = {
            ("readerm1", "aiv.zrd"): make_aiv_document(),
            ("readerm1", "valves.zrd"): make_valves_document(),
            ("reader", "objectives.zrd"): make_objectives_document(),
        }
        if (archive, name) in documents:
            return copy.deepcopy(documents[(archive, name)])
        raise map_records.RecordError("no such file")

    def plan(self, project, *, nav_points=(), taken_net_numbers=(), ground=flat_ground, edits=None):
        return map_enemies.plan_edits(
            project, self.load, mission_number=1, ground=ground, edits=edits or {},
            nav_points=list(nav_points), taken_net_numbers=set(taken_net_numbers),
        )

    def test_no_enemies_leaves_every_archive_untouched(self):
        project = make_project([])
        self.assertEqual(self.plan(project), {})

    def test_a_guard_becomes_a_whole_new_record_and_a_one_node_net(self):
        calls: list = []
        project = make_project([enemy_asset()])
        edits = self.plan(project, ground=recording_ground(calls))
        # The base's team 2 records left; the new record is appended, named
        # mapfoe_01 (not the asset_id), with the template's tags realigned around
        # the vlist that stood in the middle.
        self.assertEqual(edits["readerm1"]["aiv.zrd"], [
            [
                "player",
                [0, [10.0, 0.0, -20.0], 90.0, 1, "vlist",
                 [[1, 0, 0.0, 0, 0, 0.0, 0, 0.0, 1, "reg_other", 0, 0.0, 0, 0.0, 1, "opening", 0]]],
                "stealth",
                [0, [1.0, 2.0, 3.0], 45.0],
                "mapfoe_01",
                [99, [100.0, 3.0, 200.0], 45.0, 2,
                 "params", [1000.0, 1, 500.0, 150.0, 0.0, 0.0, 0.0, 0.0, 0.0],
                 "p2", [0, 1, 0, 0, 0.0, 0.0, 0.0, 0.0],
                 "p10", [3, 0],
                 "p12", ["owens", 0, 0],
                 "pilot", ["MSG_Stock_Pilot"]],
            ],
        ])
        # A standing mech's net is one node with no links, as in the stock files.
        self.assertEqual(edits["readerm1"]["net_99.zrd"], [
            ["version", [106], "name", ["net_99"],
             "node_00", [12, [100.0, 3.0, 200.0], None]],
        ])
        # The mech's own place is grounded with the mech's step, like the player's start.
        self.assertEqual(calls, [([100.0, 0.0, 200.0], "raider1", map_scenery.MECH_GROUND_STEP)])

    def test_names_are_generated_and_skip_names_the_archive_holds(self):
        self.assertEqual(map_enemies.record_names(make_aiv_document(), [object(), object()]),
                         ["mapfoe_01", "mapfoe_02"])
        aiv = make_aiv_document()
        aiv[0] += ["mapfoe_01", [2, [1.0, 0.0, 1.0], 0.0, 2]]
        self.assertEqual(map_enemies.record_names(aiv, [object(), object()]),
                         ["mapfoe_02", "mapfoe_03"])
        # Duplicate and empty asset_ids still get two distinct records.
        project = make_project([
            enemy_asset(asset_id="", name=""), enemy_asset(asset_id="", name=""),
        ])
        edits = self.plan(project)
        self.assertEqual(list(pairs(edits["readerm1"]["aiv.zrd"][0])),
                         ["player", "stealth", "mapfoe_01", "mapfoe_02"])
        self.assertEqual(pairs(edits["readerm1"]["aiv.zrd"][0])["mapfoe_02"][0], 98)

    def test_the_template_prefers_the_same_mech_and_zeroes_p10(self):
        project = make_project([
            enemy_asset(asset_id="m1", asset_type="mech_madcat"),
            enemy_asset(asset_id="s1", asset_type="mech_shadowcat"),
        ])
        edits = self.plan(project)
        record = pairs(edits["readerm1"]["aiv.zrd"][0])
        # The madcat enemy copies the madcat record; with no shadowcat record,
        # the first one stands in — never the elemental.
        madcat = pairs(record["mapfoe_01"][4:])
        shadowcat = pairs(record["mapfoe_02"][4:])
        self.assertEqual(madcat["pilot"], ["MSG_Other_Pilot"])
        self.assertNotIn("p10", madcat)  # the madcat record has none to zero
        self.assertEqual(shadowcat["pilot"], ["MSG_Stock_Pilot"])
        self.assertEqual(shadowcat["p10"], [3, 0])  # the template's number zeroed

    def test_a_record_without_p2_is_no_template(self):
        project = make_project([enemy_asset(asset_type="mech_thor")])
        record = pairs(self.plan(project)["readerm1"]["aiv.zrd"][0])
        thor = pairs(record["mapfoe_01"][4:])
        self.assertEqual(thor["p12"], ["thor", 0, 0])
        self.assertEqual(thor["pilot"], ["MSG_Stock_Pilot"])

    def test_a_base_with_only_an_elemental_mech_is_refused(self):
        def load(archive, name):
            return [["player", [0, [0.0, 0.0, 0.0], 0.0, 1],
                     "stealth", [0, [1.0, 2.0, 3.0], 45.0],
                     "elemental_01", [1, [7.0, 0.0, 7.0], 0.0, 2, "p12", ["elemental", 0, 0]]]]

        project = make_project([enemy_asset()])
        with self.assertRaisesRegex(map_records.RecordError, "no team 2 mech record"):
            map_enemies.plan_edits(
                project, load, mission_number=1, ground=flat_ground, edits={},
                nav_points=[], taken_net_numbers=set(),
            )

    def test_stances_set_canleave_the_leash_and_the_power_down_flag(self):
        nav = [NavPoint("Alpha", [10.0, 1.0, 0.0])]
        trig = MapAsset("t1", "trig_ambush", "Line", 100.0, 0.0, 200.0, trigger_radius=50.0)
        project = make_project([
            enemy_asset(asset_id="g", ai_stance="guard", ai_range="medium"),
            enemy_asset(asset_id="p", ai_stance="patrol", ai_range="short", x=0.0, z=0.0),
            enemy_asset(asset_id="f", ai_stance="free_fire", ai_range="long", x=1.0, z=1.0),
            enemy_asset(asset_id="a", ai_stance="ambush", ai_range="medium", x=100.0, z=200.0),
            MapAsset("n1", "nav", "Alpha", 10.0, 1.0, 0.0),
            trig,
        ])
        calls: list = []
        edits = self.plan(project, nav_points=nav, ground=recording_ground(calls))
        record = pairs(edits["readerm1"]["aiv.zrd"][0])
        guard = pairs(record["mapfoe_01"][4:])
        patrol = pairs(record["mapfoe_02"][4:])
        free = pairs(record["mapfoe_03"][4:])
        ambush = pairs(record["mapfoe_04"][4:])
        # canleave is 1 for every stance; the leash is params item 4 and is used
        # only when p2's second item (+0xcc bit 0) is 1.
        self.assertEqual(guard["params"], [1000.0, 1, 500.0, 150.0, 0.0, 0.0, 0.0, 0.0, 0.0])
        self.assertEqual(guard["p2"][1], 1)
        self.assertEqual(patrol["params"], [500.0, 1, 300.0, 250.0, 0.0, 0.0, 0.0, 0.0, 0.0])
        self.assertEqual(patrol["p2"][1], 1)
        self.assertEqual(free["params"], [2000.0, 1, 1000.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0])
        self.assertEqual(free["p2"][1], 0)
        self.assertEqual(ambush["params"], [1000.0, 1, 500.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0])
        self.assertEqual(ambush["p2"][1], 0)
        self.assertEqual(ambush["p12"], ["owens", 0, 1])  # powered down at start
        self.assertEqual(free["p12"], ["owens", 0, 0])
        # The mech's place uses the mech's step; the patrol's nav node KEEP_SURFACE.
        self.assertIn(([100.0, 0.0, 200.0], "g", map_scenery.MECH_GROUND_STEP), calls)
        self.assertIn(([10.0, 1.0, 0.0], "p", map_scenery.KEEP_SURFACE), calls)

    def test_ranges_write_the_sight_and_attack_ranges(self):
        for ai_range, sight, attack in (("short", 500.0, 300.0), ("medium", 1000.0, 500.0),
                                        ("long", 2000.0, 1000.0)):
            with self.subTest(ai_range=ai_range):
                project = make_project([enemy_asset(ai_range=ai_range)])
                edits = self.plan(project)
                params = pairs(pairs(edits["readerm1"]["aiv.zrd"][0])["mapfoe_01"][4:])["params"]
                self.assertEqual(params[0], sight)   # +0x1c, the sight range
                self.assertEqual(params[2], attack)  # +0x20, the attack range

    def test_a_patrol_net_walks_the_places_there_and_back(self):
        nav = [NavPoint("Alpha", [10.0, 1.0, 0.0]), NavPoint("Baker", [20.0, 1.0, 0.0])]
        project = make_project([
            enemy_asset(asset_id="p", ai_stance="patrol", x=100.0, z=200.0),
            MapAsset("n1", "nav", "Alpha", 10.0, 1.0, 0.0),
            MapAsset("n2", "nav", "Baker", 20.0, 1.0, 0.0),
        ])
        edits = self.plan(project, nav_points=nav)
        # Places: the mech's own, then the two nav points; the nodes are there and
        # back, each linking to the next and the last to the first.
        self.assertEqual(edits["readerm1"]["net_99.zrd"], [
            ["version", [106], "name", ["net_99"],
             "node_00", [12, [100.0, 3.0, 200.0], [1]],
             "node_01", [12, [10.0, 3.0, 0.0], [2]],
             "node_02", [12, [20.0, 3.0, 0.0], [3]],
             "node_03", [12, [10.0, 3.0, 0.0], [0]]],
        ])
        one = self.plan(make_project([
            enemy_asset(asset_id="p", ai_stance="patrol", x=5.0, z=5.0),
            MapAsset("n1", "nav", "Alpha", 10.0, 1.0, 0.0),
        ]), nav_points=[nav[0]])
        self.assertEqual(one["readerm1"]["net_99.zrd"], [
            ["version", [106], "name", ["net_99"],
             "node_00", [12, [5.0, 3.0, 5.0], [1]],
             "node_01", [12, [10.0, 3.0, 0.0], [0]]],
        ])

    def test_taken_net_numbers_are_not_given_out(self):
        project = make_project([enemy_asset()])
        edits = self.plan(project, taken_net_numbers={99, 98, 97})
        record = pairs(edits["readerm1"]["aiv.zrd"][0])
        self.assertEqual(record["mapfoe_01"][0], 96)
        self.assertIn("net_96.zrd", edits["readerm1"])


class ObjectivesWithEnemiesTests(unittest.TestCase):
    def setUp(self) -> None:
        self.project = MapPackProject("test-map", "Test Map")
        self.base = {
            ("reader", "objectives.zrd"): make_objectives_document(),
            ("readerm1", "aiv.zrd"): make_aiv_document(),
            ("readerm1", "valves.zrd"): make_valves_document(),
            ("readeria1", "aiv.zrd"): make_aiv_document(),
            ("readeria1", "valves.zrd"): make_valves_document(),
        }

    def compile(self, *, edits=None, names=None):
        return map_objectives.plan_edits(
            self.project, lambda archive, name: self.base[archive, name],
            mission_number=1, has_instant_action=True,
            objects=[], edits=edits or {}, reserved_names=names or set(),
            ground=lambda point, label: 0.0,
        )

    def goals(self, result):
        return pairs(pairs(result["reader"]["objectives.zrd"][0])["m1"])

    def test_enemies_without_goals_get_one_primary_destroy_all_enemies(self):
        self.project.assets = [enemy_asset()]
        result = self.compile()
        self.assertEqual(self.goals(result), {
            "primary": ["destroy_entity", ["desc", ["Destroy all enemies"], "mapfoe_01"]],
            "secondary": [],
            "final": [],
            "fail": ["valve_change", ["valve", ["boundary"], "value", [1]]],
        })
        # The other missions' blocks stay as they were.
        blocks = pairs(result["reader"]["objectives.zrd"][0])
        self.assertEqual(blocks["m2"], pairs(make_objectives_document()[0])["m2"])

    def test_any_enemy_covers_exactly_the_placed_enemies(self):
        self.project.assets = [
            enemy_asset(asset_id="g1"),
            enemy_asset(asset_id="p1", ai_stance="patrol"),
            MapAsset("n1", "nav", "Alpha", 1.0, 0.0, 1.0),
        ]
        self.project.objectives = {
            "primary": [{"desc": "Clear them", "target": "any_enemy"}], "secondary": [],
        }
        result = self.compile()
        self.assertEqual(self.goals(result)["primary"], [
            "destroy_entity", ["desc", ["Clear them"], "mapfoe_01", "mapfoe_02"],
        ])

    def test_an_enemy_target_uses_its_record_name(self):
        self.project.assets = [enemy_asset(asset_id="g1")]
        self.project.objectives = {
            "primary": [{"desc": "Kill it", "target": "g1"}], "secondary": [],
        }
        result = self.compile()
        self.assertEqual(self.goals(result)["primary"],
                         ["destroy_entity", ["desc", ["Kill it"], "mapfoe_01"]])
        # Two enemies sharing an asset_id cannot be told apart as a target.
        self.project.assets = [enemy_asset(asset_id="same"), enemy_asset(asset_id="same")]
        self.project.objectives = {
            "primary": [{"desc": "Kill it", "target": "same"}], "secondary": [],
        }
        with self.assertRaisesRegex(map_records.RecordError, "more than one object"):
            self.compile()

    def test_a_spawn_ambush_valve_wakes_the_ambush_mech_in_the_mission_archive_only(self):
        self.project.assets = [
            enemy_asset(asset_id="a1", ai_stance="ambush", x=50.0, z=50.0),
            MapAsset("t1", "trig_ambush", "Line", 0.0, 0.0, 0.0, trigger_radius=100.0),
        ]
        # Reserved names push the trigger's valve to map_trigger_2: counting
        # triggers would look for the wrong valve.
        result = self.compile(names={"map_trigger_1", "reg_map_trigger_1"})
        mission = pairs(result["readerm1"]["valves.zrd"][0])
        self.assertEqual(mission["map_trigger_2"], ["value", [0], "shutdown", ["mapfoe_01", 0, 1]])
        self.assertIn("reg_map_trigger_2.zrd", result["readerm1"])
        instant = pairs(result["readeria1"]["valves.zrd"][0])
        self.assertEqual(instant["map_trigger_2"], ["value", [0]])  # no placed enemies there
        self.assertIn("reg_map_trigger_2.zrd", result["readeria1"])

    def test_nothing_authored_changes_nothing(self):
        self.assertEqual(self.compile(), {})


class PackedEnemiesTests(unittest.TestCase):
    """One guard, one patrol and one ambush mech through build_mw3pack itself."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "install"
        self.tools = self.root / "tools"
        self.cache = self.root / "cache"
        self.output_dir = self.root / "output"
        self.output_dir.mkdir()
        self.tools.mkdir()
        for executable in ("unzbd.exe", "rezbd.exe"):
            (self.tools / executable).write_bytes(f"authored {executable}".encode("ascii"))
        for relative in ("reader.zbd", "interp.zbd", "rimage.zbd"):
            self._write_source(relative)
        for relative in ("gamez.zbd", "anim.zbd", "reader.zbd", "readerm1.zbd", "readeria1.zbd"):
            self._write_source(f"c1/{relative}")
        self.interp_entries = _sample_interp_entries()
        self.packed_gamez_payloads: list = []
        self.packed_reader_payloads: dict = {}
        for name in (
            "unpack_gamez_zbd", "unpack_anim_zbd", "unpack_reader_zbd", "unpack_interp_zbd",
            "extract_single_texture", "pack_gamez_zbd", "pack_reader_zbd",
        ):
            patcher = mock.patch.object(formats, name, side_effect=getattr(self, f"_stub_{name}"))
            patcher.start()
            self.addCleanup(patcher.stop)

    def _write_source(self, relative: str) -> None:
        path = self.install / "zbd" / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(f"authored archive bytes for {relative}".encode("ascii"))

    def _stub_unpack_reader_zbd(self, source, folder, *, mech3ax_dir):
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "data.json").write_text("[]", encoding="utf-8")
        if source.resolve() == (self.install / "zbd/reader.zbd").resolve():
            (folder / "maps.zrd.json").write_text(json.dumps(authored_maps()), encoding="utf-8")
            return folder
        documents = {}
        if source.name == "reader.zbd":
            for name in ("waynet_1", "waynet_4", "waynet_ia1"):
                documents[f"{name}.zrd"] = make_waynet_document(name, ("Able", "Baker", "Charlie"))
            documents["objectives.zrd"] = make_objectives_document()
        elif source.name == "readerm1.zbd":
            documents["aiv.zrd"] = make_aiv_document()
            documents["valves.zrd"] = make_valves_document()
            # A net the archive already holds, so 99 is not a free number.
            documents["net_99.zrd"] = [["version", [106], "name", ["net_99"],
                                        "node_00", [12, [0.0, 0.0, 0.0], None]]]
        elif source.name == "readeria1.zbd":
            documents["aiv.zrd"] = make_aiv_document()
            documents["valves.zrd"] = make_valves_document()
        for name, document in documents.items():
            (folder / f"{name}.json").write_text(json.dumps(document), encoding="utf-8")
        listed = [{"name": name, "flags": 7} for name in documents]
        (folder / "manifest.json").write_text(json.dumps(listed), encoding="utf-8")
        return folder

    def _stub_unpack_gamez_zbd(self, source, folder, *, mech3ax_dir):
        folder.mkdir(parents=True, exist_ok=True)
        nodes, models = _sample_gamez_scene()
        (folder / "nodes.json").write_text(json.dumps(nodes), encoding="utf-8")
        (folder / "models.json").write_text(json.dumps(models), encoding="utf-8")
        (folder / "materials.json").write_text("[]", encoding="utf-8")
        (folder / "metadata.json").write_text(json.dumps({
            "node_array_size": 20000, "node_last_free": len(nodes),
        }), encoding="utf-8")
        return folder

    def _stub_unpack_anim_zbd(self, source, folder, *, mech3ax_dir):
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "metadata.json").write_text(json.dumps({
            "anim_def_names": ["rbunk01-hit_bunker01-healthy"], "script_names": [],
        }), encoding="utf-8")
        (folder / "rbunk01-hit_bunker01-healthy.json").write_text(json.dumps({
            "name": "rbunk01", "anim_name": "hit_bunker01", "anim_root_name": "healthy",
            "activation": "WeaponHit", "ptrs": {"anim_ptr": 42}, "sequences": [],
        }), encoding="utf-8")
        return folder

    def _stub_unpack_interp_zbd(self, source, output, *, mech3ax_dir):
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps(self.interp_entries), encoding="utf-8")
        return output

    def _stub_extract_single_texture(self, source, bitmap, output, *, mech3ax_dir):
        output.write_bytes(b"authored recon png")
        return True

    def _stub_pack_gamez_zbd(self, source_dir, output_zbd, *, mech3ax_dir):
        nodes = json.loads((Path(source_dir) / "nodes.json").read_text(encoding="utf-8"))
        models = json.loads((Path(source_dir) / "models.json").read_text(encoding="utf-8"))
        self.packed_gamez_payloads.append((nodes, models))
        Path(output_zbd).write_bytes(json.dumps({"nodes": nodes, "models": models}).encode("utf-8"))
        return Path(output_zbd)

    def _stub_pack_reader_zbd(self, source_dir, output_zbd, *, mech3ax_dir):
        payload = {}
        for path in sorted(Path(source_dir).rglob("*.zrd.json")):
            payload[path.name] = json.loads(path.read_text(encoding="utf-8"))
        # As the real packer does, leave out a record that the manifest doesn't list.
        manifest = json.loads((Path(source_dir) / "manifest.json").read_text(encoding="utf-8"))
        listed = {f"{entry['name']}.json" for entry in manifest}
        payload = {name: document for name, document in payload.items() if name in listed}
        self.packed_reader_payloads[Path(output_zbd).name] = payload
        Path(output_zbd).write_bytes(f"packed {Path(output_zbd).name}".encode("ascii"))
        return Path(output_zbd)

    def test_guard_patrol_and_ambush_reach_the_mission_archive(self) -> None:
        map_cache.prepare_map_caches(
            "c1", game_root=self.install, mech3ax_dir=self.tools, cache_dir=self.cache
        )
        project = MapPackProject(
            pack_id="enemy-map", pack_title="Enemy Map", author="test", version="1.0.0",
            description="", base_operation="c1", lighting=None,
            terrain=TerrainConfig(), drop_config={},
            assets=[
                MapAsset("s1", "spawn", "Start", 10.0, 8.0, 20.0, yaw_deg=90.0, faction="player"),
                MapAsset("n1", "nav", "Alpha", 30.0, 0.0, -40.0),
                MapAsset("n2", "nav", "Beta", -60.0, 0.0, 50.0),
                MapAsset("g1", "mech_owens", "Guard", 25.0, 0.0, -40.0, faction="enemy",
                         ai_stance="guard", ai_range="medium"),
                MapAsset("p1", "mech_madcat", "Patrol", -10.0, 0.0, 60.0, faction="enemy",
                         ai_stance="patrol", ai_range="short"),
                MapAsset("a1", "mech_shadowcat", "Ambush", 30.0, 0.0, -40.0, faction="enemy",
                         ai_stance="ambush", ai_range="long"),
                MapAsset("t1", "trig_ambush", "Ambush Line", 30.0, 0.0, -40.0,
                         trigger_radius=100.0),
            ],
        )
        manifests: dict = {}
        original_pack = self._stub_pack_reader_zbd

        def pack(source_dir, output_zbd, *, mech3ax_dir):
            manifest = json.loads((Path(source_dir) / "manifest.json").read_text(encoding="utf-8"))
            manifests[Path(output_zbd).name] = [entry["name"] for entry in manifest]
            return original_pack(source_dir, output_zbd, mech3ax_dir=mech3ax_dir)

        out_path = self.output_dir / "enemies.mw3pack"
        with mock.patch.object(formats, "pack_reader_zbd", side_effect=pack):
            map_pack.build_mw3pack(
                project, out_path, game_root=self.install, mech3ax_dir=self.tools,
                cache_dir=self.cache,
            )
        self.assertTrue(zipfile.is_zipfile(out_path))
        with zipfile.ZipFile(out_path) as archive:
            names = set(archive.namelist())
        for arc in ("reader.zbd", "readerm1.zbd", "readeria1.zbd"):
            self.assertIn(f"mod/zbd/enemy-map/{arc}", names)

        payloads = self.packed_reader_payloads
        self.assertEqual(set(payloads), {"reader.zbd", "readerm1.zbd", "readeria1.zbd"})
        mission = payloads["readerm1.zbd"]

        # The manifest lists every record the pack added.
        for net in ("net_98.zrd", "net_97.zrd", "net_96.zrd"):
            self.assertIn(net, manifests["readerm1.zbd"])
        self.assertIn("reg_map_trigger_1.zrd", manifests["readerm1.zbd"])

        # aiv.zrd: the base's team 2 records left; the placed enemies are in as
        # mapfoe_01..03, with net_99 taken so the highest free net is 98.
        aiv = pairs(mission["aiv.zrd.json"][0])
        self.assertEqual(list(aiv), ["player", "stealth", "mapfoe_01", "mapfoe_02", "mapfoe_03"])
        self.assertEqual(aiv["player"][1], [10.0, 6.0, 20.0])  # the start, on the hill
        self.assertEqual(aiv["mapfoe_01"], [
            98, [25.0, 0.0, -40.0], 0.0, 2,
            "params", [1000.0, 1, 500.0, 150.0, 0.0, 0.0, 0.0, 0.0, 0.0],
            "p2", [0, 1, 0, 0, 0.0, 0.0, 0.0, 0.0],
            "p10", [3, 0],
            "p12", ["owens", 0, 0],
            "pilot", ["MSG_Stock_Pilot"],
        ])
        self.assertEqual(aiv["mapfoe_02"][0:4], [97, [-10.0, 0.0, 60.0], 0.0, 2])
        self.assertEqual(pairs(aiv["mapfoe_02"][4:]), {
            "params": [500.0, 1, 300.0, 250.0, 0.0, 0.0, 0.0, 0.0, 0.0],
            "p12": ["madcat", 0, 0],
            "pilot": ["MSG_Other_Pilot"],
            "p2": [1, 1, 0, 0, 0.0, 0.0, 0.0, 0.0],
        })
        self.assertEqual(aiv["mapfoe_03"][0:4], [96, [30.0, 0.0, -40.0], 0.0, 2])
        self.assertEqual(pairs(aiv["mapfoe_03"][4:]), {
            "params": [2000.0, 1, 1000.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
            "p2": [0, 0, 0, 0, 0.0, 0.0, 0.0, 0.0],
            "p10": [3, 0],
            "p12": ["shadowcat", 0, 1],
            "pilot": ["MSG_Stock_Pilot"],
        })

        # The nets: the guard's and the ambush's stand on one node with no links;
        # the patrol's walks its place and the nav points there and back.
        self.assertEqual(mission["net_98.zrd.json"], [
            ["version", [106], "name", ["net_98"], "node_00", [12, [25.0, 0.0, -40.0], None]],
        ])
        self.assertEqual(mission["net_96.zrd.json"], [
            ["version", [106], "name", ["net_96"], "node_00", [12, [30.0, 0.0, -40.0], None]],
        ])
        self.assertEqual(mission["net_97.zrd.json"], [
            ["version", [106], "name", ["net_97"],
             "node_00", [12, [-10.0, 0.0, 60.0], [1]],
             "node_01", [12, [30.0, 0.0, -40.0], [2]],
             "node_02", [12, [-60.0, 0.0, 50.0], [3]],
             "node_03", [12, [30.0, 0.0, -40.0], [0]]],
        ])

        # The trigger's valve wakes the ambush mech, in the mission archive only.
        self.assertEqual(pairs(mission["valves.zrd.json"][0])["map_trigger_1"],
                         ["value", [0], "shutdown", ["mapfoe_03", 0, 1]])
        self.assertIn("reg_map_trigger_1.zrd.json", mission)
        instant_valves = pairs(payloads["readeria1.zbd"]["valves.zrd.json"][0])
        self.assertEqual(instant_valves["map_trigger_1"], ["value", [0]])

        # objectives.zrd: the base's block is replaced by one "Destroy all
        # enemies" goal whose any_enemy covers exactly the placed enemies.
        objectives = pairs(payloads["reader.zbd"]["objectives.zrd.json"][0])
        self.assertEqual(pairs(objectives["m1"]), {
            "primary": ["destroy_entity", ["desc", ["Destroy all enemies"],
                                            "mapfoe_01", "mapfoe_02", "mapfoe_03"]],
            "secondary": [],
            "final": [],
            "fail": ["valve_change", ["valve", ["boundary"], "value", [1]]],
        })
        self.assertEqual(objectives["m2"], pairs(make_objectives_document()[0])["m2"])

        # No placed mech became scenery: the GameZ nodes are the base's own.
        nodes, _models = self.packed_gamez_payloads[0]
        self.assertEqual(len(nodes), len(_sample_gamez_scene()[0]))


if __name__ == "__main__":
    unittest.main()
