"""Check the launcher's player benchmark coordinator without a game install."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import player
from run import sha256

SCENES = ("c1mp1", "c2mp2", "c3mp1", "c4mp2")


def fake_freeze(calls):
    """Stand in for freeze(): write a log and receipt the way the real one does."""

    def freeze(executable, game, recipe, seed, output, allowed_root):
        assert output.is_relative_to(allowed_root)
        output.mkdir(parents=True)
        log = output / f"match-{seed}.jsonl"
        log.write_text(f'{{"recipe":"{recipe.name}"}}\n', encoding="utf-8")
        (output / "freeze.json").write_text(json.dumps({"sha256": sha256(log)}), encoding="utf-8")
        calls.append(recipe.name)

    return freeze


def definition(shipped_hash="0" * 64):
    return {
        "version": 1,
        "scenes": [
            {"id": scene, "log": "x", "log_sha256": shipped_hash, "measured_seconds": 30}
            for scene in SCENES
        ],
    }


class ReferenceTest(unittest.TestCase):
    def test_first_run_generates_then_reuses_frozen_logs(self):
        with tempfile.TemporaryDirectory() as temporary:
            references = Path(temporary) / "references"
            calls = []
            freeze = fake_freeze(calls)
            path, notes = player.prepare_references(
                references, definition(), Path("fixtures"), None, None, freeze, sha256
            )
            self.assertEqual(calls, [player.SCENE_RECIPES[scene] for scene in SCENES])
            self.assertEqual(notes, list(SCENES))
            written = json.loads(path.read_text(encoding="utf-8"))
            for scene in written["scenes"]:
                log = references / scene["log"]
                self.assertEqual(scene["log_sha256"], sha256(log))
            self.assertFalse(list(references.glob("*.partial-*")))

            calls.clear()
            player.prepare_references(
                references, definition(), Path("fixtures"), None, None, freeze, sha256
            )
            self.assertEqual(calls, [])

    def test_matching_shipped_hash_is_not_reported(self):
        with tempfile.TemporaryDirectory() as temporary:
            references = Path(temporary)
            player.prepare_references(
                references, definition(), Path("f"), None, None, fake_freeze([]), sha256
            )
            frozen = sha256(references / "c1mp1" / "match-7.jsonl")
            shipped = definition()
            shipped["scenes"][0]["log_sha256"] = frozen
            _, notes = player.prepare_references(
                references, shipped, Path("f"), None, None, fake_freeze([]), sha256
            )
            self.assertNotIn("c1mp1", notes)

    def test_changed_frozen_log_is_refused(self):
        with tempfile.TemporaryDirectory() as temporary:
            references = Path(temporary)
            player.prepare_references(
                references, definition(), Path("f"), None, None, fake_freeze([]), sha256
            )
            (references / "c3mp1" / "match-7.jsonl").write_text("edited\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "changed since it was first generated"):
                player.prepare_references(
                    references, definition(), Path("f"), None, None, fake_freeze([]), sha256
                )

    def test_incomplete_scene_folder_is_regenerated(self):
        with tempfile.TemporaryDirectory() as temporary:
            references = Path(temporary)
            player.prepare_references(
                references, definition(), Path("f"), None, None, fake_freeze([]), sha256
            )
            (references / "c2mp2" / "match-7.jsonl").unlink()
            calls = []
            player.prepare_references(
                references, definition(), Path("f"), None, None, fake_freeze(calls), sha256
            )
            self.assertEqual(calls, [player.SCENE_RECIPES["c2mp2"]])
            self.assertTrue((references / "c2mp2" / "match-7.jsonl").is_file())

    def test_short_frame_row_is_a_readable_error(self):
        with tempfile.TemporaryDirectory() as temporary:
            csv = Path(temporary) / "frames.csv"
            csv.write_text("scene_id,interval_ms\nc1mp1,10\n\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "Malformed benchmark frame row"):
                player.read_intervals(csv)

    def test_reference_key_depends_on_every_input(self):
        base = player.reference_key("a", "b", "c")
        self.assertNotEqual(base, player.reference_key("x", "b", "c"))
        self.assertNotEqual(base, player.reference_key("a", "x", "c"))
        self.assertNotEqual(base, player.reference_key("a", "b", "x"))

    def test_executable_without_benchmark_options_is_unsupported(self):
        with tempfile.TemporaryDirectory() as temporary:
            exe = Path(temporary) / "mw3.exe"
            exe.write_bytes(b"MZ --benchmark-scene only")
            self.assertFalse(player.executable_supports_benchmark(exe))
            exe.write_bytes(b"MZ --benchmark-scene --arena-record-every-update")
            self.assertTrue(player.executable_supports_benchmark(exe))


class ReportTest(unittest.TestCase):
    FRAMES_HEADER = "scene_id,frame_seq,replay_time_seconds,present_elapsed_seconds,interval_ms\n"

    def write_scene(self, suite, scene, average_fps, low_1_percent_fps, intervals, presents):
        """Write one scene's frames.csv and summary.json the way the game does."""
        directory = suite / scene
        directory.mkdir()
        rows = [f"{scene},0,0,0,"]
        for number, interval in enumerate(intervals, start=1):
            rows.append(f"{scene},{number},0,0,{interval}")
        (directory / "frames.csv").write_text(
            self.FRAMES_HEADER + "\n".join(rows) + "\n", encoding="utf-8"
        )
        statistics = {
            "average_fps": average_fps,
            "low_1_percent_fps": low_1_percent_fps,
            "p95_ms": max(intervals),
            "p99_ms": max(intervals),
            "mean_ms": sum(intervals) / len(intervals),
        }
        summary = {"statistics": statistics, "measured_presents": presents, "gpu": "Test GPU",
                   "settings": {"pom": "off", "packs": [{"id": "pack", "sha256": "old"}]}}
        (directory / "summary.json").write_text(json.dumps(summary), encoding="utf-8")

    def test_pooled_statistics_match_native_formulas(self):
        intervals = [10.0] * 98 + [20.0, 40.0]
        stats = player.pooled_statistics(intervals, 101, 1.0)
        self.assertEqual(stats["p95_ms"], 10.0)
        self.assertEqual(stats["p99_ms"], 20.0)
        self.assertEqual(stats["average_fps"], 101.0)
        self.assertEqual(stats["low_1_percent_fps"], 25.0)  # slowest 1 frame: 40 ms

    def test_score_adds_speed_and_smoothness(self):
        self.assertEqual(player.score(50, 30), 4000)
        self.assertEqual(player.score(0, 0), 0)
        # 12.5 is exact in binary and round() would give the even neighbour 12.
        self.assertEqual(player.score(0.125, 0.125), 13)
        self.assertEqual(player.score(0.004999999999999999, 0.004999999999999999), 1)

    def test_report_lists_scenes_and_pooled_overall(self):
        with tempfile.TemporaryDirectory() as temporary:
            suite = Path(temporary)
            for index, scene in enumerate(SCENES):
                interval = 10.0 * (index + 1)
                self.write_scene(
                    suite,
                    scene,
                    average_fps=100.0 / (index + 1),
                    low_1_percent_fps=1.0,
                    intervals=[interval] * 3,
                    presents=4,
                )
            report = player.build_report(
                suite, definition(), {"Width": 1, "Mode": "current"}, "key", ["c2mp2"]
            )
            self.assertEqual(report["version"], 2)
            self.assertEqual(report["mode"], "current")
            comparison = {"settings": {"Width": 1}, "scene_settings": report["scene_settings"]}
            self.assertEqual(report["settings_sha256"], player.sha256_bytes(
                json.dumps(comparison, sort_keys=True).encode("utf-8")))
            original_hash = report["settings_sha256"]
            summary_path = suite / SCENES[0] / "summary.json"
            summary = json.loads(summary_path.read_text())
            for changed in ({"pom": "high", "packs": summary["settings"]["packs"]},
                            {"pom": "off", "packs": [{"id": "pack", "sha256": "new"}]}):
                summary["settings"] = changed
                summary_path.write_text(json.dumps(summary))
                changed_report = player.build_report(
                    suite, definition(), {"Width": 1, "Mode": "current"}, "key", [])
                self.assertNotEqual(changed_report["settings_sha256"], original_hash)
            self.assertEqual([scene["id"] for scene in report["scenes"]], list(SCENES))
            self.assertEqual(report["scenes"][1]["average_fps"], 50.0)
            self.assertAlmostEqual(report["overall"]["average_fps"], 16 / 120)
            self.assertEqual(report["overall"]["p99_ms"], 40.0)
            self.assertEqual(report["gpu"], "Test GPU")
            self.assertEqual(report["reference_mismatch_scenes"], ["c2mp2"])

    def test_report_averages_weight_each_scene_equally(self):
        with tempfile.TemporaryDirectory() as temporary:
            suite = Path(temporary)
            figures = ((100.0, 60.0), (50.0, 30.0), (30.0, 18.0), (20.0, 12.0))
            for scene, (average_fps, low_1_percent_fps) in zip(SCENES, figures):
                # A different number of frame rows per scene, so the pooled overall
                # figures weight the longer scenes more than these averages do.
                row_count = SCENES.index(scene) + 1
                self.write_scene(
                    suite,
                    scene,
                    average_fps=average_fps,
                    low_1_percent_fps=low_1_percent_fps,
                    intervals=[10.0] * row_count,
                    presents=row_count + 1,
                )
            report = player.build_report(
                suite, definition(), {"Width": 1, "Mode": "current"}, "key", []
            )
            self.assertEqual(report["average_fps"], 50.0)
            self.assertEqual(report["average_low_1_percent_fps"], 30.0)
            self.assertEqual(report["score"], 4000)

    @staticmethod
    def saved_scenes():
        return [{"id": scene, "average_fps": 40, "low_1_percent_fps": 30,
                 "p95_ms": 20, "p99_ms": 25} for scene in SCENES]

    def test_previous_report_skips_incomplete_and_corrupt_runs(self):
        with tempfile.TemporaryDirectory() as temporary:
            results = Path(temporary)
            base = {"version": 2, "scenes": self.saved_scenes(), "reference_key": "k",
                    "settings_sha256": "s", "finished": "good", "overall": {}}
            (results / "0").mkdir()
            (results / "0" / "report.json").write_text(json.dumps(base))
            bad_reports = [{**base, "scenes": []}, {**base, "scenes": base["scenes"][:-1]},
                           {**base, "scenes": list(reversed(base["scenes"]))},
                           {**base, "score": 1e300}]
            for field, value in (("average_fps", None), ("p99_ms", "bad"),
                                 ("low_1_percent_fps", -1), ("p95_ms", float("inf"))):
                scenes = self.saved_scenes()
                scenes[0][field] = value
                bad_reports.append({**base, "scenes": scenes})
            missing = self.saved_scenes()
            del missing[0]["average_fps"]
            bad_reports.append({**base, "scenes": missing})
            for index, bad in enumerate(bad_reports, start=1):
                folder = results / str(index)
                folder.mkdir()
                (folder / "report.json").write_text(json.dumps(bad))
            found = player.previous_report(results, {**base, "mode": "current"})
            self.assertEqual(found["finished"], "good")
            self.assertEqual(found["score"], 3500)

    def test_previous_report_needs_same_logs_and_settings(self):
        with tempfile.TemporaryDirectory() as temporary:
            results = Path(temporary)
            for name, key, settings in (("1", "key", "s"), ("2", "other", "s"), ("3", "key", "t")):
                (results / name).mkdir()
                earlier = {
                    "version": 2,
                    "scenes": self.saved_scenes(),
                    "reference_key": key,
                    "settings_sha256": settings,
                    "mode": "current",
                    "finished": name,
                    "overall": {"average_fps": float(name)},
                    "score": 4000,
                    "average_fps": 40.0,
                    "average_low_1_percent_fps": 30.0,
                }
                (results / name / "report.json").write_text(json.dumps(earlier), encoding="utf-8")
            found = player.previous_report(
                results, {"reference_key": "key", "settings_sha256": "s", "mode": "current"}
            )
            self.assertEqual(found["finished"], "1")
            self.assertEqual(found["score"], 3500)
            self.assertEqual(found["average_fps"], 40.0)
            self.assertEqual(found["average_low_1_percent_fps"], 30.0)

    def test_previous_report_needs_the_same_mode(self):
        base = {"version": 2, "scenes": self.saved_scenes(), "reference_key": "key", "settings_sha256": "s"}
        with tempfile.TemporaryDirectory() as temporary:
            results = Path(temporary)
            for name, mode in (("1", "stock"), ("2", "current")):
                (results / name).mkdir()
                earlier = {**base, "mode": mode, "finished": name, "overall": {}}
                (results / name / "report.json").write_text(json.dumps(earlier), encoding="utf-8")
            current = player.previous_report(results, {**base, "mode": "current"})
            self.assertEqual(current["finished"], "2")
            stock = player.previous_report(results, {**base, "mode": "stock"})
            self.assertEqual(stock["finished"], "1")

    def test_damaged_earlier_report_is_skipped(self):
        with tempfile.TemporaryDirectory() as temporary:
            results = Path(temporary)
            (results / "1").mkdir()
            good = {
                "version": 2,
                "scenes": self.saved_scenes(),
                "reference_key": "k",
                "settings_sha256": "s",
                "mode": "current",
                "finished": "1",
                "overall": {},
            }
            (results / "1" / "report.json").write_text(json.dumps(good), encoding="utf-8")
            (results / "2").mkdir()
            (results / "2" / "report.json").write_text("{truncated", encoding="utf-8")
            found = player.previous_report(
                results, {"reference_key": "k", "settings_sha256": "s", "mode": "current"}
            )
            self.assertEqual(found["finished"], "1")
            # A missing saved score is recomputed from the scenes.
            self.assertEqual(found["score"], 3500)
            self.assertEqual(found["average_fps"], 40)
            self.assertEqual(found["average_low_1_percent_fps"], 30)

    def test_real_version_one_hash_is_not_comparable_without_pack_evidence(self):
        with tempfile.TemporaryDirectory() as temporary:
            suite = Path(temporary) / "suite"
            suite.mkdir()
            for scene in SCENES:
                self.write_scene(suite, scene, average_fps=40, low_1_percent_fps=30,
                                 intervals=[10.0], presents=2)
            settings = {"Width": 1920, "ActivePacks": ["pack"]}
            # Version 1 hashed saved settings alone (75970714), before scene pack digests.
            legacy_hash = player.sha256_bytes(json.dumps(settings, sort_keys=True).encode("utf-8"))
            current = player.build_report(suite, definition(), {**settings, "Mode": "current"}, "k", [])
            self.assertNotEqual(current["settings_sha256"], legacy_hash)
            results = Path(temporary) / "results"
            (results / "1").mkdir(parents=True)
            legacy = {"version": 1, "settings": settings, "settings_sha256": legacy_hash,
                      "scenes": self.saved_scenes(), "reference_key": "k",
                      "finished": "legacy", "overall": {}}
            (results / "1" / "report.json").write_text(json.dumps(legacy))
            self.assertIsNone(player.previous_report(results, current))
            self.assertEqual(player.report_figures(legacy), (40, 30, 3500))

    def test_shared_report_totals_are_recomputed_for_comparison(self):
        fixtures = Path(__file__).resolve().parents[1] / "fixtures" / "report-totals.json"
        for case in json.loads(fixtures.read_text()):
            with self.subTest(case=case["name"]), tempfile.TemporaryDirectory() as temporary:
                report = case["report"]
                self.assertEqual(list(player.report_figures(report)), case["expected"])
                results = Path(temporary)
                (results / "1").mkdir()
                (results / "1" / "report.json").write_text(json.dumps(report))
                found = player.previous_report(results, {**report, "mode": "current"})
                self.assertEqual([found["average_fps"], found["average_low_1_percent_fps"],
                                  found["score"]], case["expected"])

    def test_focus_loss_is_classified(self):
        self.assertEqual(player.classify_failure("benchmark window lost focus"), "focus_lost")
        self.assertEqual(
            player.classify_failure("benchmark window lacks input focus"), "focus_lost"
        )
        self.assertEqual(player.classify_failure("Vulkan swapchain changed"), "failed")

    def test_failure_reason_reads_newest_summary(self):
        with tempfile.TemporaryDirectory() as temporary:
            suite = Path(temporary)
            (suite / "c2mp2").mkdir()
            (suite / "c2mp2" / "summary.json").write_text(
                json.dumps({"failure": {"reason": "benchmark window lost focus"}}),
                encoding="utf-8",
            )
            self.assertEqual(player.failure_reason(suite), ("c2mp2", "benchmark window lost focus"))


if __name__ == "__main__":
    unittest.main()
