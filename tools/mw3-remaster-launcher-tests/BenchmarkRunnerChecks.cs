using System.Globalization;
using System.IO;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

/// <summary>Asset-free checks for the settings page's Run benchmark button.</summary>
internal static class BenchmarkRunnerChecks
{
    private static void Check(bool value, string message)
    {
        if (!value) throw new Exception("Benchmark: " + message);
    }

    // One scene entry in a report JSON. Figures are passed as text so no culture touches the JSON.
    private static string SceneJson(string id, string averageFps, string lowOnePercentFps) =>
        "{\"id\":\"" + id + "\",\"average_fps\":" + averageFps + ",\"low_1_percent_fps\":" + lowOnePercentFps +
        ",\"p95_ms\":10.5,\"p99_ms\":12.25}";

    // A small valid version 2 report carrying the given score.
    private static string SavedReportJson(int score) =>
        "{\"version\":2,\"mode\":\"current\",\"score\":" + score +
        ",\"scenes\":[" + string.Join(",", new[] { "c1mp1", "c2mp2", "c3mp1", "c4mp2" }.Select(id => SceneJson(id, (score / 100.0).ToString(CultureInfo.InvariantCulture), (score / 100.0).ToString(CultureInfo.InvariantCulture)))) + "]" +
        ",\"overall\":{\"average_fps\":10,\"low_1_percent_fps\":6,\"p95_ms\":10,\"p99_ms\":12}}";

    private static void WriteSavedReport(string results, string folder, string reportJson)
    {
        var directory = Path.Combine(results, folder);
        Directory.CreateDirectory(directory);
        File.WriteAllText(Path.Combine(directory, "report.json"), reportJson);
    }

    private static void CheckPlayRequestParity(string root)
    {
        var runtime = Path.Combine(root, "runtime");
        Directory.CreateDirectory(Path.Combine(runtime, "bin"));
        File.Copy(Path.Combine(AppContext.BaseDirectory, "LauncherChecks.exe"), Path.Combine(runtime, "bin/mw3.exe"));
        File.WriteAllText(Path.Combine(runtime, "profile.json"), "{}");
        var pins = new JsonObject();
        foreach (var relative in new[] { "bin/mw3.exe", "profile.json" })
        {
            var bytes = File.ReadAllBytes(Path.Combine(runtime, relative));
            pins[relative] = new JsonObject { ["bytes"] = bytes.Length,
                ["sha256"] = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(bytes)) };
        }
        var descriptor = new JsonObject
        {
            ["schema_version"] = 2, ["engine"] = "mw3-re",
            ["roles"] = new JsonObject { ["executable"] = "bin/mw3.exe", ["profile"] = "profile.json" },
            ["dependencies"] = new JsonArray(), ["files"] = pins,
            ["provenance"] = new JsonObject { ["source_commit"] = new string('a', 40),
                ["build_id"] = "authored-build", ["builder"] = "fixture" },
            ["capabilities"] = new JsonObject { ["mech-normal-maps"] = new JsonArray(1),
                ["missile-exhaust"] = new JsonArray(1), ["performance-monitor"] = new JsonArray(1),
                ["fsr-upscaling"] = new JsonArray(1) }
        };
        File.WriteAllText(Path.Combine(runtime, "runtime.json"), descriptor.ToJsonString());
        var contract = Mw3ReRuntimeContract.ReadStructure(runtime);
        var ui = Path.Combine(root, "ui");
        Directory.CreateDirectory(ui);
        File.WriteAllText(Path.Combine(ui, "pack.json"), new JsonObject
        {
            ["schema_version"] = 2, ["game_id"] = "mw3", ["id"] = "fixture-ui",
            ["files"] = new JsonObject { ["ui/ui.json"] = new JsonObject
                { ["bytes"] = 0, ["sha256"] = new string('a', 64) } },
            ["native_payload"] = new JsonObject { ["profile"] = "prepared-ui-v1",
                ["registry"] = "ui/ui.json", ["path_base"] = "pack-root" }
        }.ToJsonString());
        foreach (var packs in new[] { Array.Empty<string>(), new[] { ui } })
        foreach (var fog in new[] { 0, 1100, 3200 })
        {
            var settings = new LauncherSettings { FogDistance = fog, DrawDistance = 1600,
                PomQuality = "high", MechNormalMaps = "ultra", RenderThread = false, Vsync = true,
                PerformanceMonitor = true, NightVisibility = "high", DynamicLighting = true,
                DaytimeLighting = true, AmmoMultiplier = "3",
                Upscaler = "fsr", UpscaleMode = "performance" };
            var play = NativeGameRunner.PlanningOptionsForSettings(settings, contract, 1600,
                Array.Empty<string>(), Array.Empty<string>(),
                Path.Combine(root, "mw3-re/profiles/native-preview/mw3-headlights.txt"), packs);
            var benchmark = BenchmarkRunner.PlanningOptions(settings, contract, packs, root);
            var expected = Mw3ReLaunchRequest.Create(contract,
                play with { RenderThread = true, Vsync = false, DiskCache = false,
                    Preview = play.Preview! with { PerformanceMonitor = false,
                        NightVisibility = "off",
                        DaytimeLighting = false,
                        Upscaler = "off", AmmoMultiplier = "1" } },
                root, root, "native-preview");
            var actual = Mw3ReLaunchRequest.Create(contract, benchmark, root, root, "native-preview");
            Check(JsonNode.DeepEquals(JsonNode.Parse(expected), JsonNode.Parse(actual)), "Current request differs from Play");
            var preview = JsonNode.Parse(actual)!["preview"]!.AsObject();
            Check(!preview.ContainsKey("fog_distance"), "legacy fog setting reached Current mode");
            Check(packs.Length == 0 ? preview["hud_text"] == null : preview["hud_text"]!.GetValue<bool>(),
                "UI packs must preserve Play HUD text");
            Check(preview["missile_exhaust"]!.GetValue<bool>(), "Current mode lost Play's missile exhaust choice");
            Check(!preview["performance_monitor"]!.GetValue<bool>(), "The benchmark would show the performance monitor");
            // The request leaves the level out when it is Off and the runtime lacks the feature.
            var nightVisibility = preview["night_visibility"]?.GetValue<string>() ?? "off";
            Check(nightVisibility == "off", "The benchmark would measure the Night Visibility pass");
            // #1446: the runtime does not refuse the flag in a benchmark, so the launcher forces
            // the original counts; the field is left out when it is "1" and the runtime lacks it.
            var ammoMultiplier = preview["ammo_multiplier"]?.GetValue<string>() ?? "1";
            Check(ammoMultiplier == "1", "The benchmark would measure a scaled ammo count");
            Check(preview["daytime_lighting"]?.GetValue<bool>() != true, "The benchmark would run in Daytime Lighting");
            // #869: this runtime has FSR and Play uses it, but the game refuses a scored
            // run with it.
            Check(play.Preview!.Upscaler == "fsr" &&
                  preview["supports_fsr_upscaling"]!.GetValue<bool>() &&
                  preview["upscaler"]!.GetValue<string>() == "off",
                "The benchmark would run with FSR upscaling");
        }
    }

    public static void Run()
    {
        foreach (var fixture in JsonNode.Parse(File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "report-totals.json")))!.AsArray())
        {
            var parsed = BenchmarkRunner.ParseEvent("BENCHMARK-EVENT {\"event\":\"result\",\"report\":" + fixture!["report"]!.ToJsonString() + "}")!.Report!;
            var expected = fixture["expected"]!;
            Check(parsed.AverageFps == expected[0]!.GetValue<double>() &&
                  parsed.AverageLowOnePercentFps == expected[1]!.GetValue<double>() &&
                  parsed.Score == expected[2]!.GetValue<int>(), "shared totals fixture: " + fixture["name"]);
        }

        // Diagnostic output from the planner and the game is not an event.
        Check(BenchmarkRunner.ParseEvent("{\"Width\": 1920}") == null, "plain JSON output parsed as an event");
        Check(BenchmarkRunner.ParseEvent("mw3: benchmark invalid") == null, "game text parsed as an event");
        Check(BenchmarkRunner.ParseEvent("BENCHMARK-EVENT not json") == null, "malformed event line threw");
        Check(BenchmarkRunner.ParseEvent("mw3: partial textBENCHMARK-EVENT {\"event\":\"error\",\"kind\":\"failed\"}")?.Kind == "error",
            "event after unterminated child text was lost");
        Check(BenchmarkRunner.ParseEvent("BENCHMARK-EVENT {\"no\":1}") == null, "event without a kind accepted");

        var progress = BenchmarkRunner.ParseEvent("BENCHMARK-EVENT {\"event\":\"progress\",\"stage\":\"generate\",\"scene\":\"c2mp2\"}")!;
        Check(progress.Kind == "progress" && progress.Scene == "c2mp2", "progress event fields");
        Check(BenchmarkRunner.DescribeProgress(progress).Contains("c2mp2"), "generation progress names the map");

        var focus = BenchmarkRunner.ParseEvent(
            "BENCHMARK-EVENT {\"event\":\"error\",\"kind\":\"focus_lost\",\"scene\":\"c3mp1\",\"message\":\"benchmark window lost focus\"}")!;
        var focusText = BenchmarkRunner.DescribeError(focus);
        Check(focusText.Contains("lost focus during c3mp1") && focusText.Contains("Keep the game window in front"),
            "focus loss message is not actionable: " + focusText);
        var unsupported = BenchmarkRunner.ParseEvent(
            "BENCHMARK-EVENT {\"event\":\"error\",\"kind\":\"unsupported\",\"message\":\"Update Core Critical.\"}")!;
        Check(BenchmarkRunner.DescribeError(unsupported) == "Update Core Critical.", "unsupported build message");

        var Result = "BENCHMARK-EVENT {\"event\":\"result\",\"output\":\"C:/results/1\",\"report\":{" +
            "\"version\":1,\"gpu\":\"Test GPU\",\"reference_mismatch_scenes\":[\"c4mp2\"]," +
            "\"scenes\":[" + string.Join(",", new[] { "c1mp1", "c2mp2", "c3mp1", "c4mp2" }.Select(id => SceneJson(id, "64.93", "41.2"))) + "]," +
            "\"overall\":{\"average_fps\":60,\"low_1_percent_fps\":40,\"p95_ms\":20,\"p99_ms\":25}," +
            "\"previous\":{\"finished\":\"2026-11-25T10:00:00Z\",\"overall\":{\"average_fps\":50,\"low_1_percent_fps\":35,\"p95_ms\":22,\"p99_ms\":28}}}}";
        var result = BenchmarkRunner.ParseEvent(Result)!;
        var report = result.Report!;
        Check(report.Scenes.Count == 4 && report.Scenes[0].Name == "c1mp1" && report.Scenes[0].LowOnePercentFps == 41.2,
            "scene figures");
        Check(report.OutputDirectory == "C:/results/1" && report.Gpu == "Test GPU", "report metadata");
        Check(report.Mode == "current", "version 1 report counts as current mode");
        Check(report.AverageFps == 64.93 && report.AverageLowOnePercentFps == 41.2,
            "version 1 averages fall back to the scene mean");
        Check(report.Score == BenchmarkScore.Compute(64.93, 41.2), "version 1 score is computed from the averages");
        Check(report.PreviousScore == null, "version 1 previous block carries no score");

        Check(BenchmarkScore.Compute(50, 30) == 4000, "score adds speed and smoothness");
        Check(BenchmarkScore.Compute(0, 0) == 0, "an empty run scores zero");
        // 12.5 is exact in binary and must round up like the coordinator does.
        Check(BenchmarkScore.Compute(0.125, 0.125) == 13, "halves round away from zero");

        Check(BenchmarkScore.Compute(0.004999999999999999, 0.004999999999999999) == 1,
            "floor expression matches Python at the floating point halfway boundary");

        // The four scenes tools/benchmark/tests/test_player.py pins for the coordinator.
        var sharedScenes = string.Join(",",
            SceneJson("c1mp1", "100", "60"), SceneJson("c2mp2", "50", "30"),
            SceneJson("c3mp1", "30", "18"), SceneJson("c4mp2", "20", "12"));

        var stockResult = BenchmarkRunner.ParseEvent("BENCHMARK-EVENT {\"event\":\"result\",\"output\":\"C:/results/2\",\"report\":{" +
            "\"version\":2,\"mode\":\"stock\",\"finished\":\"2026-11-28T10:00:00Z\"," +
            "\"average_fps\":50,\"average_low_1_percent_fps\":30,\"score\":4000," +
            "\"scenes\":[" + sharedScenes + "]," +
            "\"overall\":{\"average_fps\":45,\"low_1_percent_fps\":27,\"p95_ms\":20,\"p99_ms\":25}," +
            "\"previous\":{\"finished\":\"2026-11-27T10:00:00Z\",\"score\":3900," +
            "\"overall\":{\"average_fps\":49,\"low_1_percent_fps\":29,\"p95_ms\":21,\"p99_ms\":26}}}}")!.Report!;
        Check(stockResult.Mode == BenchmarkRunner.StockMode, "version 2 report keeps its mode");
        Check(stockResult.Finished == "2026-11-28T10:00:00Z", "version 2 report keeps its finished time");
        Check(stockResult.AverageFps == 50 && stockResult.AverageLowOnePercentFps == 30,
            "version 2 averages come from the report");
        Check(stockResult.Score == 4000, "version 2 score comes from the report");
        Check(stockResult.PreviousScore == 3900, "previous score comes from the previous block");

        // The results card's and history window's text decisions, checked without a window.
        Check(BenchmarkDisplay.ModeLabel(BenchmarkRunner.CurrentMode) == "Current launcher settings", "current mode label");
        Check(BenchmarkDisplay.ModeLabel(BenchmarkRunner.StockMode) == "Stock settings", "stock mode label");
        Check(BenchmarkDisplay.ModeLabel("future") == "future", "an unknown mode is shown as written");
        Check(BenchmarkDisplay.SceneLabel(0, "c1mp1") == "Scene A  c1mp1", "first scene gets letter A");
        Check(BenchmarkDisplay.SceneLabel(3, "c4mp2") == "Scene D  c4mp2", "fourth scene gets letter D");
        var sceneRows = BenchmarkDisplay.SceneRows(report);
        Check(sceneRows.Count == 4 && sceneRows[0].Label == "Scene A  c1mp1" &&
            sceneRows[0].AverageFps == "64.9" && sceneRows[0].LowOnePercentFps == "41.2",
            "scene rows format the figures with one decimal");
        Check(BenchmarkDisplay.ChangeText(report)!.Contains("No comparable previous run"), "legacy comparison absence is explicit");
        var changeText = BenchmarkDisplay.ChangeText(stockResult);
        Check(changeText != null && changeText.Contains("3900") && changeText.Contains("+2.6%"),
            "comparison names the previous score and the signed change:\n" + changeText);
        var referenceNote = BenchmarkDisplay.ReferenceNote(report);
        Check(referenceNote != null && referenceNote.Contains("c4mp2") && referenceNote.Contains("your own earlier runs"),
            "reference mismatch note");
        Check(BenchmarkDisplay.ReferenceNote(stockResult) == null, "no mismatched scenes means no note");
        Check(BenchmarkDisplay.FinishedText(null) == "unknown time", "missing finish time reads as unknown");
        Check(BenchmarkDisplay.FinishedText("not a date") == "unknown time", "unparseable finish time reads as unknown");
        Check(BenchmarkDisplay.FinishedText("2026-11-28T10:00:00Z") ==
            new DateTimeOffset(2026, 11, 28, 10, 0, 0, TimeSpan.Zero).ToLocalTime().ToString("yyyy-MM-dd HH:mm", CultureInfo.InvariantCulture),
            "finish time is shown in local time");
        var historyRows = BenchmarkDisplay.HistoryRows(new[] { stockResult, report });
        Check(historyRows.Count == 2 && historyRows[0].Mode == "Stock settings" && historyRows[1].Mode == "Current launcher settings",
            "history keeps the report order");
        Check(historyRows[0].Score == "4000" && historyRows[0].AverageFps == "50.0" && historyRows[0].AverageLowOnePercentFps == "30.0",
            "history formats the score as a whole number and the averages with one decimal");

        // tools/benchmark/tests/test_player.py pins the same numbers for the coordinator.
        var sharedV1 = BenchmarkRunner.ParseEvent("BENCHMARK-EVENT {\"event\":\"result\",\"output\":\"C:/results/3\",\"report\":{" +
            "\"version\":1,\"scenes\":[" + sharedScenes + "]," +
            "\"overall\":{\"average_fps\":45,\"low_1_percent_fps\":27,\"p95_ms\":20,\"p99_ms\":25}}}")!.Report!;
        Check(sharedV1.AverageFps == 50 && sharedV1.AverageLowOnePercentFps == 30,
            "version 1 report averages match the coordinator's pinned means");
        Check(sharedV1.Score == 4000, "version 1 report score matches the coordinator's pinned score");

        // The installed layout: bundled Python runs the coordinator isolated, with the planner
        // folder, and the mode is the last argument.
        var arguments = BenchmarkRunner.BuildArguments("B/player.py", "NativePreview", "Planner", "W", BenchmarkRunner.StockMode);
        var workRootSwitch = -1;
        for (var index = 0; index < arguments.Count; index++)
        {
            if (arguments[index] == "--work-root") workRootSwitch = index;
        }
        Check(arguments[0] == "-I" && arguments.Contains("--planner-dir"), "coordinator arguments");
        Check(workRootSwitch >= 0 && arguments[workRootSwitch + 1] == "W", "work root follows --work-root");
        Check(arguments[^2] == "--mode" && arguments[^1] == BenchmarkRunner.StockMode, "mode argument comes last");

        var root = Path.Combine(Path.GetTempPath(), "MW3 benchmark fixture " + Guid.NewGuid().ToString("N"));
        try
        {
            Directory.CreateDirectory(root);
            CheckPlayRequestParity(root);
            var work = Path.Combine(root, "work");
            var runner = new BenchmarkRunner(root, new NativeGameRunner(root, root), work);
            Check(runner.FindCoordinator() == null, "missing coordinator was reported as present");
            Directory.CreateDirectory(Path.Combine(root, BenchmarkRunner.BenchmarkFolder));
            File.WriteAllText(Path.Combine(root, BenchmarkRunner.BenchmarkFolder, "player.py"), "");
            Check(runner.FindCoordinator() != null, "bundled coordinator not found");

            // History: a missing results folder is empty, and damaged or empty folders are skipped.
            Check(runner.LoadHistory().Count == 0, "missing results folder is not an empty history");
            var results = Path.Combine(work, "results");
            WriteSavedReport(results, "20261128-100000", SavedReportJson(100));
            WriteSavedReport(results, "20261128-120000", SavedReportJson(300));
            var damaged = Path.Combine(results, "20261128-110000");
            Directory.CreateDirectory(damaged);
            File.WriteAllText(Path.Combine(damaged, "report.json"), "{\"version\": 2, \"scenes\": [");
            Directory.CreateDirectory(Path.Combine(results, "20261128-130000"));
            Check(BenchmarkRunner.ReadReport(Path.Combine(results, "20261128-130000", "report.json")) == null,
                "missing report file reads as null");
            var invalidReports = new List<string>
            {
                "{\"version\":2,\"scenes\":[]}",
                SavedReportJson(1).Replace("\"score\":1", "\"score\":1e300"),
                SavedReportJson(1).Replace("\"score\":1", "\"score\":-1"),
                SavedReportJson(1).Replace("\"score\":1", "\"score\":0.5"),
                SavedReportJson(1).Replace("\"score\":1", "\"score\":\"bad\""),
            };
            foreach (var field in new[] { "id", "average_fps", "low_1_percent_fps", "p95_ms", "p99_ms" })
            {
                var missing = JsonNode.Parse(SavedReportJson(1))!;
                missing["scenes"]![0]!.AsObject().Remove(field);
                invalidReports.Add(missing.ToJsonString());
            }
            foreach (var value in new[] { -1.0, double.MaxValue })
            {
                var corrupt = JsonNode.Parse(SavedReportJson(1))!;
                corrupt["scenes"]![0]!["average_fps"] = value;
                invalidReports.Add(corrupt.ToJsonString());
            }
            var reordered = JsonNode.Parse(SavedReportJson(1))!;
            reordered["scenes"]![0]!["id"] = "c2mp2";
            invalidReports.Add(reordered.ToJsonString());
            for (var index = 0; index < invalidReports.Count; index++)
            {
                WriteSavedReport(results, "20261129-" + index, invalidReports[index]);
                var invalidEvent = BenchmarkRunner.ParseEvent("BENCHMARK-EVENT {\"event\":\"result\",\"report\":" + invalidReports[index] + "}");
                Check(invalidEvent?.Kind == "error" && invalidEvent.Report == null,
                    "incomplete or corrupt live report must fail without replacing the card");
            }
            var history = runner.LoadHistory();
            Check(history.Count == 2, "damaged and empty result folders are skipped");
            Check(history[0].Score == 300 && history[1].Score == 100, "history is newest first");
            Check(history[0].OutputDirectory == Path.Combine(results, "20261128-120000"),
                "newest report keeps its own folder");
            Check(history[1].OutputDirectory == Path.Combine(results, "20261128-100000"),
                "oldest report keeps its own folder");
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
        Check(!LauncherPaths.BenchmarkRoot.StartsWith(LauncherPaths.DataRoot + Path.DirectorySeparatorChar,
            StringComparison.OrdinalIgnoreCase), "benchmark output must stay outside the read-only launcher data");
        Console.WriteLine("Benchmark runner checks passed.");
    }
}
