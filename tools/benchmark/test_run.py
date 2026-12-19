"""Asset-free checks for the benchmark's Play settings and argv."""

import hashlib
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
from unittest.mock import patch

import run


class BenchmarkLaunchTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        # resolve() expands Windows 8.3 short names (RUNNER~1) the way run.py does.
        self.root = Path(temporary.name).resolve()
        self.data = self.root / "data"
        self.runtime = self.root / "NativePreview"
        self.profile = self.root / "run-profile"
        self.output = self.root / "run"
        self.exe = self.root / "build" / "mw3.exe"
        self.definition = self.root / "definition.json"
        self.saved = {
            "Width": 3440,
            "Height": 1440,
            "WindowMode": "fullscreen_windowed",
            "AntiAliasing": "fxaa",
            "AnisotropicFiltering": 16,
            "DrawDistance": 1200,
            "FogDistance": 1100,
            "RenderThread": True,
            "Headlights": True,
            "DynamicLighting": True,
            "Shadows": True,
            "WaterDetail": True,
            "CloudDetail": True,
            "ActivePacks": [],
            "GamePath": str(self.root / "game"),
        }
        self.write(self.definition, {"version": 1, "scenes": [{"id": "c1mp1", "seed": 7}]})
        self.write(self.runtime / "runtime.json", {"roles": {"executable": "bin/mw3.exe"}})
        (self.data / "mods").mkdir(parents=True)

    @staticmethod
    def write(path, value):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(value), encoding="utf-8")

    def pack(self, pack_id, kind):
        path = self.data / "mods" / pack_id
        self.write(
            path / "pack.json",
            {"schema_version": 2, "id": pack_id, "native_payload": {"profile": kind}},
        )
        return str(path)

    def build(self, overrides, mode="current"):
        settings = run.apply_mode(run.effective_settings(self.saved, overrides), mode)
        return run.build_launch(
            self.definition,
            "c1mp1",
            self.output,
            self.profile,
            self.data,
            self.runtime,
            self.exe,
            settings,
        )

    def test_retired_flare_settings_are_ignored(self):
        expected = run.effective_settings(self.saved, {})
        for style in ("modern", "original"):
            for enabled in (True, False):
                with self.subTest(style=style, enabled=enabled):
                    self.saved.update(FlareStyle=style, LensFlare=enabled)
                    self.assertEqual(run.effective_settings(self.saved, {}), expected)
        self.assertNotIn("lens-flare", run.OPTIONS)

    def test_play_fullscreen_and_active_pack_precedence(self):
        updated = "com.mw3remaster.updated-mw3-mechs"
        mw5 = "com.mw3remaster.mw5-mechs"
        self.saved["ActivePacks"] = [mw5, "environment", updated, "skin"]
        first = self.pack(updated, "prepared-native-v1")
        second = self.pack(mw5, "prepared-native-v1")
        environment = self.pack("environment", "prepared-environment-v1")
        skin = self.pack("skin", "prepared-skins-v1")
        self.pack("disabled-ui", "prepared-ui-v1")
        self.pack(".rollback", "prepared-native-v1")
        fake_plan = {
            "ok": True,
            "argv": ["installed.exe", "--cc-vulkan-wsi", "--cc-render-thread", "1"],
        }
        with patch.object(run, "plan_launch", return_value=fake_plan) as planner:
            plan = self.build({})
        request = planner.call_args.args[0]
        self.assertEqual((request["schema_version"], request["window_mode"]), (4, "borderless"))
        self.assertEqual(
            (request["width"], request["height"], request["aa"], request["af"]),
            (3440, 1440, "fxaa", 16),
        )
        self.assertEqual(request["game_dir"], self.saved["GamePath"])
        self.assertEqual(request["write_dir"], str(self.profile))
        self.assertNotIn("lens_flare", request)
        self.assertNotIn("flare_style", request)
        preview = request["preview"]
        self.assertEqual(preview["model_packs"], [first, second])
        self.assertEqual(preview["environment_packs"], [environment])
        self.assertEqual(preview["skin_packs"], [skin])
        self.assertEqual(preview["ui_packs"], [])
        self.assertEqual((preview["draw_distance"], preview.get("fog_distance")), (1200, None))
        self.assertTrue(
            all(
                preview[k]
                for k in (
                    "headlights",
                    "dynamic_lighting",
                    "shadows",
                    "water_detail",
                    "cloud_detail",
                )
            )
        )
        argv = plan["argv"]
        self.assertNotIn("--window", argv)
        self.assertNotIn("--no-mods", argv)
        self.assertEqual(argv[argv.index("--benchmark-resolution") + 1], "3440x1440")
        roots = [argv[i + 1] for i, token in enumerate(argv) if token == "--benchmark-pack"]
        self.assertEqual(roots, [first, second, environment, skin])
        self.assertEqual(self.saved["ActivePacks"], [mw5, "environment", updated, "skin"])

    def test_overrides_and_play_dependencies(self):
        ui = self.pack("ui", "prepared-ui-v1")
        fake_plan = {"ok": True, "argv": ["installed.exe", "--window", "1280x720", "--windowed"]}
        overrides = {
            "Resolution": "1280x720",
            "WindowMode": "windowed",
            "AntiAliasing": "4",
            "AnisotropicFiltering": 8,
            "DrawDistance": 800,
            "FogDistance": 0,
            "DynamicLighting": False,
            "Shadows": False,
            "Headlights": True,
            "WaterDetail": False,
            "CloudDetail": False,
            "MissileExhaust": False,
            "GamePath": "override",
            "ActivePacks": ["ui"],
        }
        with patch.object(run, "plan_launch", return_value=fake_plan) as planner:
            plan = self.build(overrides)
        request = planner.call_args.args[0]
        self.assertEqual(
            (request["width"], request["height"], request["window_mode"]), (1280, 720, "windowed")
        )
        self.assertEqual(
            (request["aa"], request["af"]), ("4", 8)
        )
        self.assertEqual(request["game_dir"], "override")
        self.assertNotIn("lens_flare", request)
        self.assertNotIn("flare_style", request)
        preview = request["preview"]
        self.assertEqual((preview["draw_distance"], preview.get("fog_distance")), (800, None))
        self.assertFalse(
            any(
                preview[k]
                for k in (
                    "headlights",
                    "dynamic_lighting",
                    "shadows",
                    "water_detail",
                    "cloud_detail",
                    "missile_exhaust",
                )
            )
        )
        self.assertEqual(preview["ui_packs"], [ui])
        self.assertTrue(preview["hud_text"])
        self.assertIn("--window", plan["argv"])

    def test_current_uses_play_request_and_only_measurement_overrides(self):
        play_request = {"schema_version": 4, "window_mode": "borderless",
                        "preview": {"hud": "core-critical", "hud_text": True,
                                    "ui_packs": ["ui"], "geometry": "partial"},
                        "visuals": {"pom": True, "pom_quality": "high"},
                        "supports_vsync": True, "disk_cache": True, "vsync": True,
                        "render_thread": False, "write_dir": "play-profile"}
        with (patch.dict(os.environ, {"MW3_BENCHMARK_PLAY_REQUEST": json.dumps(play_request)}),
              patch.object(run, "plan_launch", return_value={"ok": True, "argv": ["mw3"]}) as planner):
            self.build({})
        expected = {**play_request, "write_dir": str(self.profile), "render_thread": True,
                    "vsync": False, "disk_cache": False}
        self.assertEqual(planner.call_args.args[0], expected)
        self.assertNotIn("fog_distance", expected["preview"])
        self.assertTrue(expected["preview"]["hud_text"])

    def test_scenery_benchmark_requires_the_benchmarked_executable(self):
        self.saved["ActivePacks"] = ["trees"]
        self.pack("trees", "prepared-scenery-v1")
        self.exe.parent.mkdir()
        self.exe.write_bytes(b"benchmark build")
        runtime_file = self.runtime / "runtime.json"
        executable_role = "bin/mw3.exe"
        descriptor = {
            "roles": {"executable": executable_role},
            "files": {executable_role: {"sha256": hashlib.sha256(b"older build").hexdigest()}},
            "capabilities": {"scenery-replacements": [1]},
        }
        plan = {"ok": True, "argv": ["staged.exe"]}
        with patch.object(run, "plan_launch", return_value=plan) as planner:
            self.write(runtime_file, descriptor)
            with self.assertRaisesRegex(ValueError, "stage the exact"):
                self.build({})
            planner.assert_not_called()

            descriptor["files"][executable_role]["sha256"] = run.sha256(self.exe)
            self.write(runtime_file, descriptor)
            self.assertEqual(self.build({})["argv"][0], str(self.exe))

            play_runtime = self.root / "older-preview"
            play_request = {
                **planner.call_args.args[0],
                "runtime_root": str(play_runtime),
                "executable": str(play_runtime / executable_role),
            }
            descriptor["capabilities"].clear()
            self.write(play_runtime / "runtime.json", descriptor)
            with patch.dict(os.environ, {"MW3_BENCHMARK_PLAY_REQUEST": json.dumps(play_request)}):
                with self.assertRaisesRegex(ValueError, "scenery-replacements version 1"):
                    self.build({})

    def test_malformed_play_request_is_a_benchmark_error(self):
        for value in ("{broken", "null", "[]", '{"preview": null}'):
            with (self.subTest(value=value),
                  patch.dict(os.environ, {"MW3_BENCHMARK_PLAY_REQUEST": value}),
                  patch.object(run, "plan_launch") as planner,
                  self.assertRaisesRegex(ValueError, "MW3_BENCHMARK_PLAY_REQUEST")):
                self.build({})
            planner.assert_not_called()

    def test_mech_normal_maps_follow_the_saved_setting(self):
        # #771: no saved key means Light; a saved level and a CLI override both reach the request.
        fake_plan = {"ok": True, "argv": ["installed.exe"]}
        for saved, overrides, expected in (
            (None, {}, "light"),
            ("ultra", {}, "ultra"),
            ("ultra", {"MechNormalMaps": "off"}, "off"),
        ):
            with self.subTest(saved=saved, overrides=overrides):
                if saved is None:
                    self.saved.pop("MechNormalMaps", None)
                else:
                    self.saved["MechNormalMaps"] = saved
                with patch.object(run, "plan_launch", return_value=fake_plan) as planner:
                    self.build(overrides)
                request = planner.call_args.args[0]
                self.assertEqual(request["preview"]["mech_normal_maps"], expected)

    def test_missile_exhaust_follows_the_saved_setting(self):
        # #895: no saved key means on, like Play; a saved choice and a CLI override both reach
        # the request.
        fake_plan = {"ok": True, "argv": ["installed.exe"]}
        for saved, overrides, expected in (
            (None, {}, True),
            (False, {}, False),
            (False, {"MissileExhaust": True}, True),
        ):
            with self.subTest(saved=saved, overrides=overrides):
                if saved is None:
                    self.saved.pop("MissileExhaust", None)
                else:
                    self.saved["MissileExhaust"] = saved
                with patch.object(run, "plan_launch", return_value=fake_plan) as planner:
                    self.build(overrides)
                request = planner.call_args.args[0]
                self.assertIs(request["preview"]["missile_exhaust"], expected)

    @unittest.skipUnless(os.name == "nt", "The Play planner needs Windows paths")
    def test_saved_parallax_quality_reaches_the_native_arguments(self):
        (self.root / "game").mkdir()
        for quality in ("off", "low", "high"):
            with self.subTest(quality=quality):
                self.saved["PomQuality"] = quality
                argv = self.build({})["argv"]
                if quality == "off":
                    self.assertNotIn("--cc-pom", argv)
                else:
                    self.assertEqual(argv[argv.index("--cc-pom") + 1], quality)
        self.saved["PomQuality"] = "invalid"
        with self.assertRaises(ValueError):
            self.build({})

    def test_stock_ignores_broken_inactive_packs_and_missing_mods(self):
        broken = self.data / "mods" / "broken"
        broken.mkdir()
        (broken / "pack.json").write_text("{broken")
        (self.root / "game").mkdir()
        self.saved["ActivePacks"] = ["broken"]
        with patch.object(run, "plan_launch", return_value={"ok": True, "argv": ["mw3"]}):
            self.assertNotIn("--benchmark-pack", self.build({}, mode="stock")["argv"])
        self.assertEqual(run.read_packs(self.root / "missing", []), [])

    def test_mandatory_conflicts_and_invalid_resolution_are_refused(self):
        for overrides in (
            {"RenderThread": False},
            {"Renderer": "dxgi"},
            {"VSync": True},
            {"PresentMode": "fifo"},
            {"DiskCache": True},
            {"Resolution": "bad"},
        ):
            with self.subTest(overrides=overrides), self.assertRaises(ValueError):
                run.effective_settings(self.saved, overrides)
        self.saved["RenderThread"] = False
        self.assertTrue(run.effective_settings(self.saved, {})["RenderThread"])

    def test_suite_runs_all_scenes_in_order_with_fresh_profiles(self):
        self.write(
            self.definition,
            {"version": 1, "scenes": [{"id": scene, "seed": 7} for scene in run.SUITE_SCENES]},
        )
        profiles = []

        def fake_scene(definition, scene, output, profile, *inputs, **options):
            self.assertFalse(profile.exists())
            profiles.append(profile)
            profile.mkdir(parents=True)
            self.write(output / "summary.json", {"valid": True, "scene_id": scene})
            return 0

        with patch.object(run, "run_scene", side_effect=fake_scene):
            run.run_suite(
                self.definition, self.output, self.data, self.runtime, self.exe, self.saved
            )
        manifest = run.read_json(self.output / "suite.json")
        self.assertEqual(manifest["definition_sha256"], run.sha256(self.definition))
        self.assertEqual([profile.name for profile in profiles], list(run.SUITE_SCENES))
        self.assertEqual([entry["id"] for entry in manifest["scenes"]], list(run.SUITE_SCENES))
        self.assertNotIn("label", manifest)

    def test_suite_does_not_publish_manifest_after_scene_failure(self):
        self.write(
            self.definition, {"version": 1, "scenes": [{"id": scene} for scene in run.SUITE_SCENES]}
        )
        with (
            patch.object(run, "run_scene", return_value=1) as launch,
            self.assertRaisesRegex(ValueError, "c1mp1.*status 1"),
        ):
            run.run_suite(
                self.definition,
                self.output,
                self.data,
                self.runtime,
                self.exe,
                self.saved,
            )
        self.assertEqual(launch.call_count, 1)
        self.assertFalse((self.output / "suite.json").exists())

    def test_scene_claims_profile_before_the_planner_writes_to_it(self):
        def planner(request):
            profile = Path(request["write_dir"])
            self.assertTrue(profile.is_dir())
            (profile / "catalog.bin").write_bytes(b"catalog")
            return {"ok": True, "argv": ["installed.exe"]}

        with (
            patch.object(run, "plan_launch", side_effect=planner),
            patch.object(run, "launch_scene", return_value=0) as launch,
        ):
            code = run.run_scene(
                self.definition,
                "c1mp1",
                self.output,
                self.profile,
                self.data,
                self.runtime,
                self.exe,
                run.apply_mode(self.saved, "current"),
            )
        self.assertEqual(code, 0)
        self.assertTrue((self.profile / "catalog.bin").is_file())
        self.assertTrue((self.profile / "launch-plan.json").is_file())
        self.assertEqual(launch.call_count, 1)

    def test_strict_cli_rejects_suite_and_invalid_capture(self):
        required = ["run.py", "--launcher-runtime", str(self.runtime), "--out", str(self.output)]
        for flags, message in (
            (["--strict", "--suite"], "single-scene only"),
            (["--strict-capture", "0"], "requires --strict and a nonnegative tick index"),
            (
                ["--strict", "--strict-capture", "-1"],
                "requires --strict and a nonnegative tick index",
            ),
        ):
            with (
                self.subTest(flags=flags),
                patch.object(sys, "argv", required + flags),
                redirect_stderr(StringIO()) as stderr,
            ):
                self.assertEqual(run.main(), 2)
                self.assertIn(message, stderr.getvalue())

    def test_strict_cli_adds_native_flags_to_saved_and_executed_argv(self):
        data = self.root / "MW3Remaster"
        self.write(data / "settings.json", self.saved)
        (data / "mods").mkdir()
        reader = Path(self.saved["GamePath"]) / "zbd" / "reader.zbd"
        reader.parent.mkdir(parents=True)
        reader.touch()
        self.exe.parent.mkdir()
        self.exe.touch()
        required = [
            "run.py",
            "--launcher-runtime",
            str(self.runtime),
            "--out",
            str(self.output),
            "--definition",
            str(self.definition),
            "--exe",
            str(self.exe),
            "--strict",
        ]
        for capture in ([], ["--strict-capture", "0"]):
            output = self.output.with_name(f"run-{len(capture)}")
            argv = required.copy()
            argv[argv.index("--out") + 1] = str(output)
            with (
                self.subTest(capture=capture),
                patch.dict(os.environ, {"LOCALAPPDATA": str(self.root)}),
                patch.object(sys, "argv", argv + capture),
                patch.object(run, "BENCHMARK_ROOT", self.root),
                patch.object(run, "plan_launch", return_value={"ok": True, "argv": ["mw3"]}),
                patch.object(run, "launch_scene", return_value=0) as launch,
                redirect_stdout(StringIO()),
            ):
                self.assertEqual(run.main(), 0)
                executed = launch.call_args.args[0]["argv"]
                expected = ["--benchmark-strict"]
                if capture:
                    expected.extend(("--benchmark-strict-capture", "0"))
                native_strict = executed[executed.index("--benchmark-strict") :]
                self.assertEqual(native_strict, expected)
                plan = output.with_name(output.name + "-profile") / "launch-plan.json"
                self.assertEqual(run.read_json(plan)["argv"], executed)

    def test_stock_mode_launches_the_original_look(self):
        self.pack("environment", "prepared-environment-v1")
        self.pack("ui", "prepared-ui-v1")
        self.saved["ActivePacks"] = ["environment", "ui"]
        fake_plan = {"ok": True, "argv": ["installed.exe"]}
        with patch.object(run, "plan_launch", return_value=fake_plan) as planner:
            plan = self.build({}, mode="stock")
        # The planner is stubbed, so the stock fixes are checked on the request it got;
        # the --benchmark-* arguments come from build_launch itself.
        request = planner.call_args.args[0]
        self.assertEqual(request["lighting"], "off")
        self.assertEqual(request["visuals"], {"pom": False})
        self.assertEqual((request["aa"], request["af"]), ("off", 1))
        self.assertNotIn("flare_style", request)
        preview = request["preview"]
        self.assertEqual(preview["draw_distance"], 800)
        self.assertNotIn("fog_distance", preview)
        for field in (
            "dynamic_lighting",
            "shadows",
            "headlights",
            "water_detail",
            "cloud_detail",
            "missile_exhaust",
        ):
            self.assertFalse(preview[field])
        for field in ("model_packs", "skin_packs", "environment_packs", "ui_packs"):
            self.assertEqual(preview[field], [])
        argv = plan["argv"]
        self.assertNotIn("--benchmark-pack", argv)
        self.assertEqual(argv[argv.index("--benchmark-resolution") + 1], "3440x1440")
        self.assertEqual(argv[argv.index("--benchmark-window-mode") + 1], "borderless")
        self.assertEqual(plan["launcher_settings"]["Mode"], "stock")

    # The Play planner accepts only Windows paths, so the real planner cannot run on the
    # Linux CI build; the stubbed-planner test above covers the request on every platform.
    @unittest.skipUnless(os.name == "nt", "The Play planner needs Windows paths")
    def test_stock_mode_plan_has_no_upgrade_arguments(self):
        # The real planner runs here, so this checks the arguments the game is given.
        self.pack("environment", "prepared-environment-v1")
        self.saved["ActivePacks"] = ["environment"]
        (self.root / "game").mkdir()
        # A night scene, which in current mode would force headlights on.
        self.write(
            self.definition,
            {"version": 1, "scenes": [{"id": "c1mp1", "seed": 7, "headlights": True}]},
        )
        argv = self.build({}, mode="stock")["argv"]

        def value_of(flag):
            return argv[argv.index(flag) + 1]

        self.assertEqual(value_of("--cc-lighting"), "off")
        self.assertEqual(value_of("--cc-aa"), "off")
        self.assertEqual(value_of("--cc-af"), "1")
        self.assertNotIn("--cc-flare-style", argv)
        for flag in (
            "--cc-dynamic-lighting",
            "--cc-sun-shadows",
            "--cc-water-detail",
            "--cc-cloud-detail",
            "--cc-missile-exhaust",
        ):
            self.assertEqual(value_of(flag), "0")
        for flag in (
            "--benchmark-pack",
            "--cc-pom",
            "--cc-draw-distance",
            "--cc-fog-distance",
            "--cc-effect-lights",
            "--cc-fixture-lights",
            "--cc-mech-headlights",
            "--cc-hud",
        ):
            self.assertNotIn(flag, argv)
        pack_root = str(self.data / "mods")
        self.assertFalse([argument for argument in argv if argument.startswith(pack_root)])
        self.assertEqual(value_of("--benchmark-resolution"), "3440x1440")
        self.assertEqual(value_of("--benchmark-window-mode"), "borderless")

    def test_stock_mode_leaves_a_night_scene_unlit(self):
        self.write(
            self.definition,
            {"version": 1, "scenes": [{"id": "c1mp1", "seed": 7, "headlights": True}]},
        )
        # Start from lights off in the saved settings, so only the night-scene rule
        # can turn them on in current mode.
        self.saved["Headlights"] = False
        self.saved["DynamicLighting"] = False
        fake_plan = {"ok": True, "argv": ["installed.exe"]}
        with patch.object(run, "plan_launch", return_value=fake_plan) as planner:
            self.build({}, mode="stock")
            self.build({})
        stock_request, current_request = (call.args[0] for call in planner.call_args_list)
        stock_preview = stock_request["preview"]
        self.assertFalse(stock_preview["headlights"])
        self.assertFalse(stock_preview["dynamic_lighting"])
        current_preview = current_request["preview"]
        self.assertTrue(current_preview["headlights"])
        self.assertTrue(current_preview["dynamic_lighting"])

    def test_apply_mode_rejects_an_unknown_mode(self):
        settings = run.effective_settings(self.saved, {})
        with self.assertRaisesRegex(ValueError, "Unknown benchmark mode: turbo"):
            run.apply_mode(settings, "turbo")

    def test_apply_mode_does_not_change_its_argument(self):
        settings = run.effective_settings(self.saved, {})
        before = dict(settings)
        applied = run.apply_mode(settings, "stock")
        self.assertEqual(settings, before)
        self.assertIsNot(applied, settings)
        self.assertEqual(applied["Mode"], "stock")
        self.assertEqual(applied["ActivePacks"], [])
        for toggle in run.TOGGLES:
            self.assertFalse(applied[toggle])
        self.assertEqual(applied["AntiAliasing"], "off")
        self.assertEqual(applied["AnisotropicFiltering"], 1)
        self.assertEqual(applied["DrawDistance"], 800)
        self.assertIsNone(applied["FogDistance"])
        self.assertNotIn("FlareStyle", applied)
        self.assertEqual((applied["Width"], applied["Height"]), (3440, 1440))
        self.assertEqual(applied["WindowMode"], "fullscreen_windowed")
        self.assertEqual(applied["GamePath"], self.saved["GamePath"])


if __name__ == "__main__":
    unittest.main()
