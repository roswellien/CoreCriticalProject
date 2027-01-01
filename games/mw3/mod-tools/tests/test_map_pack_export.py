"""Asset-free tests for map_export: the support table, project checks and leaving parts out."""

from __future__ import annotations

import copy
import dataclasses
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
for _import_dir in (str(MOD_TOOLS_DIR), str(REPO_ROOT / "tools" / "packs")):
    if _import_dir not in sys.path:
        sys.path.insert(0, _import_dir)

from editor.core import (  # noqa: E402
    environment, map_cache, map_export, map_objectives, map_scenery, map_world,
)

PROJECT = {
    "format": "MW3_MAP_PACK_V1",
    "pack_id": "test_map",
    "pack_title": "Test Map",
    "author": "Tester",
    "version": "1.0.0",
    "description": "",
    "base_operation": "c1",
    "assets": [],
    "drop_config": {},
}


def an_object(kind: str, number: int = 1, **fields) -> dict:
    return {
        "asset_id": f"{kind}_{number}",
        "asset_type": kind,
        "name": f"{kind} {number}",
        "x": 0.0,
        "y": 0.0,
        "z": 0.0,
        **fields,
    }


class MapExportTests(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)

    def write(self, **changes) -> Path:
        document = {**copy.deepcopy(PROJECT), **changes}
        (self.folder / "project.json").write_text(json.dumps(document), encoding="utf-8")
        return self.folder

    def set_state(self, field: str, state: str) -> None:
        table = copy.deepcopy(map_export.load_support())
        table["fields"][field]["state"] = state
        patch = mock.patch.object(map_export, "load_support", return_value=table)
        patch.start()
        self.addCleanup(patch.stop)

    def build(self, **options) -> tuple[dict, mock.Mock]:
        """Build with the real checks, but a stand-in for the part that needs the game."""

        def fake_build(project, archive, **_):
            archive.write_bytes(b"archive")
            return archive

        with mock.patch.object(map_world, "build_mw3pack", side_effect=fake_build) as builder:
            result = map_export.build_project(
                self.folder,
                self.folder,
                game_root=self.folder,
                mech3ax_dir=self.folder,
                cache_dir=self.folder,
                **options,
            )
        return result, builder

    # Ours (#1363): the editor and builder must offer the same copyable types.
    def test_table_has_the_builders_own_templates_and_limits(self) -> None:
        table = map_export.load_support()
        self.assertEqual(set(table["objects"]), set(map_cache.BASE_WORLDS))
        self.assertEqual(table["object_limit"], 200)
        self.assertEqual(table["fields"]["objects.placement"]["state"], "game")
        for base, counts in table["objects"].items():
            templates = map_scenery.OBJECT_TEMPLATES[base]
            self.assertEqual(counts, {kind: None for kind in templates})

    def test_empty_map_has_no_problem_and_names_its_mission(self) -> None:
        result = map_export.check_project(self.write())
        self.assertEqual(result["problems"], [])
        self.assertEqual(result["missions"], [{"world": "test_map", "number": 1}])
        self.assertEqual(result["not_in_game"], [])

    def test_the_demo_map_can_be_exported_as_it_is_shipped(self) -> None:
        templates = Path(map_export.__file__).parents[2] / "templates"
        demo = json.loads((templates / "map-demo" / "project.json").read_text(encoding="utf-8"))
        self.assertEqual(map_export.check_project(self.write(**demo))["problems"], [])

    def test_a_field_without_a_support_row_is_saved_only(self) -> None:
        table = copy.deepcopy(map_export.load_support())
        del table["fields"]["briefing"]
        folder = self.write(objectives={"briefing_text": "Go."})
        with mock.patch.object(map_export, "load_support", return_value=table):
            result = map_export.check_project(folder)
        self.assertIn({"field": "briefing", "issue": None}, result["not_in_game"])

    def test_bad_details_are_named_and_never_skippable(self) -> None:
        self.write(pack_id="c1", pack_title="", version="1", base_operation="t1")
        problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual(
            [problem["field"] for problem in problems],
            ["pack_id", "pack_title", "version", "base_operation"],
        )
        self.assertFalse(any(problem["skippable"] for problem in problems))
        with self.assertRaisesRegex(map_world.MapExportError, "stock world"):
            self.build(skip_unsupported=True)

    def test_parts_the_game_cannot_use_stop_the_export_until_left_out(self) -> None:
        self.set_state("spawn", "saved")
        self.set_state("nav", "saved")
        self.set_state("drop_config.player", "saved")
        factories = [an_object("factory", number) for number in (1, 2)]
        others = [an_object("spawn"), an_object("nav"), an_object("dock"), an_object("trig_evac")]
        self.write(assets=factories + others, drop_config={"player_mech": "mech_madcat"})
        before = (self.folder / "project.json").read_bytes()

        with self.assertRaisesRegex(map_world.MapExportError, "can't be exported"):
            self.build()
        result, builder = self.build(skip_unsupported=True)

        self.assertEqual(
            [(item["code"], item["asset_id"]) for item in result["left_out"]],
            [
                ("spawn", "spawn_1"),
                ("nav", "nav_1"),
                ("object_type", "dock_1"),
                ("drop_config", None),
            ],
        )
        exported = builder.call_args.args[0]
        self.assertEqual(
            [item.asset_id for item in exported.assets], ["factory_1", "factory_2", "trig_evac_1"]
        )
        self.assertEqual(exported.drop_config, {})
        self.assertEqual((self.folder / "project.json").read_bytes(), before)
        self.assertEqual(Path(result["archive"]).name, "test_map-1.0.0.mw3pack")
        self.assertNotIn("problems", result)

    def test_objects_that_share_an_id_are_told_apart(self) -> None:
        factories = [an_object("factory"), an_object("factory")]
        self.write(assets=factories)
        table = map_export.load_support()
        table["object_limit"] = 1
        with mock.patch.object(map_export, "load_support", return_value=table):
            result, builder = self.build(skip_unsupported=True)
        self.assertEqual(len(result["left_out"]), 1)
        self.assertEqual(len(builder.call_args.args[0].assets), 1)

    def test_null_count_means_no_limit(self) -> None:
        table = map_export.load_support()
        table["objects"]["c1"]["factory"] = None
        self.write(assets=[an_object("factory", number) for number in range(50)])
        with mock.patch.object(map_export, "load_support", return_value=table):
            self.assertEqual(map_export.check_project(self.folder)["problems"], [])

    def test_objects_past_the_map_limit_are_named(self) -> None:
        table = map_export.load_support()
        table["object_limit"] = 2
        self.write(assets=[an_object("bunker", number) for number in (1, 2, 3)])
        with mock.patch.object(map_export, "load_support", return_value=table):
            problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual([item["asset_id"] for item in problems], ["bunker_3"])

    def test_a_goal_on_an_object_left_out_stops_the_export_even_when_skipping(self) -> None:
        table = map_export.load_support()
        table["object_limit"] = 1
        self.write(
            assets=[an_object("bunker", 1), an_object("bunker", 2)],
            objectives={"primary": [{"id": "goal", "desc": "Destroy it", "target": "bunker_2"}]},
        )
        with mock.patch.object(map_export, "load_support", return_value=table):
            with self.assertRaisesRegex(map_world.MapExportError, "left out"):
                self.build(skip_unsupported=True)
            # The plain check still lists only the dropped object, not a goal error.
            summary = map_export.check_project(self.folder)
        self.assertEqual([item["code"] for item in summary["problems"]], ["object_count"])

    def test_an_object_goal_left_out_with_its_object_stops_the_export(self) -> None:
        table = map_export.load_support()
        table["object_limit"] = 1
        self.write(assets=[an_object("bunker", 1),
                           an_object("bunker", 2, is_objective=True,
                                     objective_desc="Destroy it")])
        with mock.patch.object(map_export, "load_support", return_value=table):
            with self.assertRaisesRegex(map_world.MapExportError, "left out with the object"):
                self.build(skip_unsupported=True)

    def test_field_that_works_in_game_is_neither_stopped_nor_noted(self) -> None:
        self.write(assets=[an_object("spawn", faction="player")])
        self.set_state("spawn", "game")
        self.assertEqual(map_export.check_project(self.folder)["problems"], [])
        self.write(lighting={"rain_intensity": 0.5})
        self.set_state("lighting.rain", "saved")
        self.assertIn("lighting.rain", self.noted())
        self.set_state("lighting.rain", "game")
        self.assertNotIn("lighting.rain", self.noted())

    def noted(self) -> list[str]:
        """The fields a check names as not used in game."""
        return [item["field"] for item in map_export.check_project(self.folder)["not_in_game"]]

    def test_lighting_set_to_zero_or_false_is_noted(self) -> None:
        for group, lighting in (
            ("time_of_day", {"time_of_day": 0.0}),
            ("fog", {"fog_distance": 0.0}),
            ("sun", {"strength": 0.5}),
        ):
            with self.subTest(group=group):
                self.write(lighting=lighting)
                self.set_state(f"lighting.{group}", "saved")
                self.assertIn(f"lighting.{group}", self.noted())
        self.write(lighting={})
        self.assertFalse([field for field in self.noted() if field.startswith("lighting.")])

    def test_left_out_object_takes_no_place(self) -> None:
        table = map_export.load_support()
        table["object_limit"] = 2
        table["objects"]["c1"].update(factory=1, bunker=3)
        self.write(
            assets=[an_object("factory", 1), an_object("factory", 2), an_object("bunker", 1)]
        )
        with mock.patch.object(map_export, "load_support", return_value=table):
            problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual([item["asset_id"] for item in problems], ["factory_2"])

    def test_values_the_builder_refuses_are_named_by_the_check(self) -> None:
        for context, changes in (
            ("terrain", {"terrain": {"height_modifications": {"bad_key": 5.0}}}),
            ("terrain", {"terrain": {"height_modifications": [1, 2]}}),
            ("terrain", {"terrain": {"height_modifications": {"10,20": True}}}),
            ("terrain", {"terrain": {"width": "Infinity"}}),
            ("object", {"assets": [an_object("bunker", x="NaN")]}),
            ("object", {"assets": [an_object("trig_evac", yaw_deg="1e999")]}),
            ("project", {"drop_config": []}),
            ("project", {"drop_config": [1]}),
            ("project", {"drop_config": False}),
            ("project", {"base_operation": []}),
            ("project", {"assets": [an_object("bunker", x=10**309)]}),
        ):
            with self.subTest(changes=str(changes)[:60]):
                self.write(**changes)
                with self.assertRaisesRegex(ValueError, f"^{context}: "):
                    map_export.check_project(self.folder)
        self.write(drop_config=None)
        self.assertEqual(map_export.check_project(self.folder)["problems"], [])

    def test_unreadable_files_are_named(self) -> None:
        path = self.write() / "project.json"
        text = path.read_text(encoding="utf-8")
        path.write_text(text[:-1] + ', "a": 1' + "0" * 5000 + "}", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "^project: .*too large"):
            map_export.check_project(self.folder)
        path.write_text(text, encoding="utf-8")
        with (
            mock.patch.object(map_export.os, "open", side_effect=PermissionError(13, "Denied")),
            self.assertRaisesRegex(ValueError, "^project: project.json could not be read. Denied"),
        ):
            map_export.check_project(self.folder)

    def test_points_the_builder_refuses_are_named_and_can_be_left_out(self) -> None:
        self.write(
            assets=[
                an_object("spawn", asset_id="wrong_side", faction="enemy"),
                an_object("spawn", asset_id="start", faction="player"),
                an_object("spawn", asset_id="second", faction="player"),
                an_object("nav", asset_id="nameless", name=""),
                an_object("nav", asset_id="good", name="Able"),
            ]
        )
        problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual(
            [(problem["code"], problem["asset_id"], problem["skippable"]) for problem in problems],
            [("spawn", "wrong_side", True), ("spawn", "second", True), ("nav", "nameless", True)],
        )

    def test_a_patrol_enemy_without_a_usable_nav_point_fails_the_check(self) -> None:
        # Ours (#1020): a nav point that is left out doesn't count, like a trigger that is, so
        # the check names the patrol enemy instead of the export failing midway through.
        patrol = an_object("mech_madcat", faction="enemy", ai_stance="patrol", name="Walker")
        # A nav point that is kept counts for the patrol.
        self.write(assets=[patrol, an_object("nav", asset_id="good", name="Able")])
        self.assertEqual(map_export.check_project(self.folder)["problems"], [])
        # One that the builder refuses (a nameless one) is left out, and the patrol has none.
        self.write(assets=[patrol, an_object("nav", asset_id="bad", name="")])
        problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual(
            [(problem["code"], problem["asset_id"], problem["skippable"]) for problem in problems],
            [("nav", "bad", True), ("objectives", "mech_madcat_1", False)],
        )
        self.assertIn("a patrol needs nav points", problems[1]["message"])
        with self.assertRaisesRegex(map_world.MapExportError, "a patrol needs nav points"):
            self.build(skip_unsupported=True)

    def test_drop_config_shape_is_checked(self) -> None:
        self.write(drop_config={"player_mech": "mech_madcat"})
        self.assertEqual(map_export.check_project(self.folder)["problems"], [])
        self.write(drop_config={"player_mech": "mech_madcat", "weapons": {"right_arm": 5}})
        problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual([problem["field"] for problem in problems], ["drop_config"])
        self.assertIn("must be a name, a list, or null", problems[0]["message"])
        self.assertFalse(problems[0]["skippable"])
        self.write(drop_config={"player_mech": "mech_madcat", "armor_tons": "lots"})
        problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual(problems[0]["message"], "drop_config.armor_tons: it must be a number.")
        self.assertFalse(problems[0]["skippable"])
        self.write(drop_config=["mech_madcat"])
        with self.assertRaisesRegex(ValueError, "drop_config must be an object or null"):
            map_export.check_project(self.folder)

    def test_used_fields_the_game_ignores_are_noted(self) -> None:
        self.write(
            assets=[an_object("bunker", health=250, is_objective=True,
                              objective_desc="Destroy bunker"), an_object("trig_evac")],
            objectives={"primary": [{"desc": "Win", "target": "bunker_1"}],
                        "briefing_text": "Go"},
            lighting={"time_of_day": 6.0, "fog_distance": 800, "rain_intensity": 0.5,
                      "wet_reflection": 0.5, "shadow_range": 500.0},
        )
        result = map_export.check_project(self.folder)
        self.assertEqual(result["problems"], [])
        fields = {note["field"] for note in result["not_in_game"]}
        self.assertEqual(
            fields,
            {
                "objects.combat",
                "lighting.weather",
            },
        )

    def test_a_placed_enemy_exports_and_names_what_is_only_saved(self) -> None:
        self.write(assets=[an_object("mech_madcat", faction="enemy")])
        result = map_export.check_project(self.folder)
        self.assertEqual(result["problems"], [])
        self.assertEqual([note["field"] for note in result["not_in_game"]], [])
        self.write(assets=[an_object("mech_madcat", faction="enemy", health=250, ai_skill="elite",
                                     ai_retreat_health=40, ai_stance="free_fire")])
        result = map_export.check_project(self.folder)
        self.assertEqual(result["problems"], [])
        self.assertEqual({note["field"] for note in result["not_in_game"]},
                         {"enemies.health", "enemies.skill", "enemies.retreat"})

    # Ours (#1020): the CLI's check path shares the builder's exact, unskippable refusals.
    def test_goal_and_trigger_errors_match_builder_validation(self) -> None:
        self.write(
            assets=[an_object("trig_sensor", trigger_radius=1.0)],
            objectives={"primary": [{"id": "bad-goal", "desc": "Find it", "target": "lost"}]},
        )
        document = map_export.read_project_document(self.folder)
        project = map_export._load_project(document)
        expected = map_objectives.check_objectives(project)
        summary = map_export.check_project(self.folder)
        self.assertEqual([item["message"] for item in summary["problems"]], expected)
        self.assertTrue(all(not item["skippable"] for item in summary["problems"]))
        self.assertNotIn("triggers.spawn_ambush", [item["field"] for item in summary["not_in_game"]])
        with self.assertRaisesRegex(map_world.MapExportError, "Goal 'Find it': 'lost' isn't on this map"):
            self.build(skip_unsupported=True)
        with self.assertRaises(map_world.MapExportError) as caught:
            map_world._validate_project_inputs(
                project, self.folder / "map.mw3pack", game_root=self.folder / "install",
                cache_dir=self.folder / "cache", replace=False,
            )
        self.assertEqual(str(caught.exception), "objectives: " + " ".join(expected))

    def saved_ambushes(self):
        """A support table from before ambushes worked, for the rule that saved parts follow."""
        table = copy.deepcopy(map_export.load_support())
        table["fields"]["triggers.spawn_ambush"] = {"state": "saved", "issue": 1020}
        return mock.patch.object(map_export, "load_support", return_value=table)

    def test_a_trigger_the_game_cannot_run_yet_can_be_left_out(self) -> None:
        self.enterContext(self.saved_ambushes())
        # An empty action on an ambush trigger means the same as spawn_ambush.
        ambushes = [an_object("trig_ambush", trigger_action=action) for action in ("", "spawn_ambush")]
        for ambush in ambushes:
            self.write(assets=[ambush, an_object("trig_sensor", trigger_radius=50.0)])
            summary = map_export.check_project(self.folder)
            self.assertEqual(
                [(item["code"], item["asset_id"], item["skippable"]) for item in summary["problems"]],
                [("trigger_action", "trig_ambush_1", True)],
            )
            self.assertIn("starting an ambush isn't used", summary["problems"][0]["message"])
            self.assertIn(
                "triggers.spawn_ambush", [item["field"] for item in summary["not_in_game"]]
            )
            result, built = self.build(skip_unsupported=True)
            self.assertEqual([item["asset_id"] for item in result["left_out"]], ["trig_ambush_1"])
            exported = built.call_args.args[0]
            self.assertEqual([item.asset_id for item in exported.assets], ["trig_sensor_1"])
            (self.folder / "test_map-1.0.0.mw3pack").unlink(missing_ok=True)

    def test_a_problem_with_an_enemy_or_its_trigger_leads_to_the_object(self) -> None:
        enemy = an_object("mech_madcat", faction="enemy", ai_stance="ambush", name="Sniper")
        self.write(assets=[enemy, an_object("trig_sensor", trigger_radius=1.0, name="Grid")])
        problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual(
            [(item["asset_id"], item["skippable"]) for item in problems],
            [("trig_sensor_1", False), ("mech_madcat_1", False)],
        )
        self.assertIn("Sniper: it waits for an ambush trigger", problems[1]["message"])
        # Two objects with one name: the message can't say which one it means.
        twin = {**enemy, "asset_id": "twin"}
        self.write(assets=[enemy, twin])
        problems = map_export.check_project(self.folder)["problems"]
        self.assertEqual([item["asset_id"] for item in problems], [None, None])

    def test_a_goal_must_not_aim_at_a_trigger_that_is_left_out(self) -> None:
        self.enterContext(self.saved_ambushes())
        self.write(
            assets=[an_object("trig_ambush", trigger_action="spawn_ambush")],
            objectives={"primary": [{"desc": "Spring it", "target": "trig_ambush_1"}]},
        )
        with self.assertRaisesRegex(map_world.MapExportError, "Spring it"):
            self.build(skip_unsupported=True)

    def test_supported_actions_and_empty_new_projects_are_reported_honestly(self) -> None:
        project = map_export.MapPackProject("new-map", "New Map")
        self.assertEqual(project.objectives, {"primary": [], "secondary": []})
        self.assertEqual(project.drop_config, {})
        project = map_export.MapPackProject.from_dict(PROJECT)
        self.assertEqual(project.objectives, {"primary": [], "secondary": []})
        table = map_export.load_support()
        for action in ("evac_complete", "sound_alarm", "radio_callout", "minefield_detonate"):
            self.assertEqual(table["fields"][f"triggers.{action}"]["state"], "game")
        self.assertEqual(table["fields"]["triggers.spawn_ambush"]["state"], "game")
        self.assertEqual(table["fields"]["briefing"]["state"], "game")
        self.write(assets=[an_object("trig_sensor", trigger_action="future_action")])
        result = map_export.check_project(self.folder)
        self.assertIn("triggers.future_action", [item["field"] for item in result["not_in_game"]])

    def test_lighting_groups_match_the_table_and_the_lighting_fields(self) -> None:
        rows = {name for name in map_export.load_support()["fields"] if name.startswith("lighting.")}
        self.assertEqual(rows, {f"lighting.{group}" for group in map_export.LIGHTING_GROUPS})
        known = {item.name for item in dataclasses.fields(environment.EnvironmentConfig)}
        grouped = {name for names in map_export.LIGHTING_GROUPS.values() for name in names}
        # These two have no editor: they describe lamps and indoor maps of the original game.
        self.assertEqual(known - grouped, {"env_lights", "is_interior"})
        self.assertEqual(grouped - known, set())

    def test_unreadable_projects_are_refused_by_name(self) -> None:
        cases = {
            '{"format": "MW3_MAP_PACK_V1", "a": 1, "a": 2}': "'a' twice",
            '{"format": "MW3_MAP_PACK_V1", "a": NaN}': "NaN",
            '{"format": "MW3_MAP_PACK_V1", "a": 1e999}': "1e999",
            '{"format": "MW3_MAP_PACK_V1", "assets": {}}': "assets must be a list",
            '{"format": "MW3_MAP_PACK_V1", "assets": [1]}': "Object 1",
            '{"format": "MW3_MAP_PACK_V1", "assets": [{"x": "far"}]}': "x must be a finite number",
            '{"format": "other"}': "not a map project",
            "{": "not valid JSON",
        }
        for text, message in cases.items():
            with self.subTest(text=text):
                (self.folder / "project.json").write_text(text, encoding="utf-8")
                with self.assertRaisesRegex(ValueError, message):
                    map_export.check_project(self.folder)
        (self.folder / "project.json").unlink()
        with self.assertRaisesRegex(ValueError, "not found"):
            map_export.check_project(self.folder)

    def test_bridge_commands_reply_with_one_json_object(self) -> None:
        self.write(assets=[an_object("dock")])
        bridge = [sys.executable, "-B", "-I", str(MOD_TOOLS_DIR / "studio_bridge.py")]
        folder = str(self.folder)
        checked = subprocess.run(
            [*bridge, "map-check-project", "--project", folder], capture_output=True, text=True
        )
        self.assertEqual(json.loads(checked.stdout)["problems"][0]["code"], "object_type")
        folders = [
            word
            for name in ("--project", "--output", "--game-root", "--mech3ax-dir", "--cache-dir")
            for word in (name, folder)
        ]
        refused = subprocess.run(
            [*bridge, "map-build-pack", *folders], capture_output=True, text=True
        )
        self.assertEqual(refused.returncode, 1)
        self.assertEqual(json.loads(refused.stdout)["context"], "project")
        # Ours (#1020): the public command must surface goals without opening game files.
        self.write(objectives={"primary": [{"id": "bridge-goal", "desc": "Reach gate",
                                            "target": "missing-gate"}]})
        checked = subprocess.run(
            [*bridge, "map-check-project", "--project", folder], capture_output=True, text=True
        )
        self.assertEqual(checked.returncode, 0)
        problems = json.loads(checked.stdout)["problems"]
        self.assertEqual(len(problems), 1)
        self.assertEqual(problems[0]["code"], "objectives")
        self.assertIn("Reach gate", problems[0]["message"])


if __name__ == "__main__":
    unittest.main()
