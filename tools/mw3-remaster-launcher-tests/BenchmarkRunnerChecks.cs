using System.IO;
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
        ",\"scenes\":[" + SceneJson("c1mp1", "10", "6") + "]" +
        ",\"overall\":{\"average_fps\":10,\"low_1_percent_fps\":6,\"p95_ms\":10,\"p99_ms\":12}}";

    private static void WriteSavedReport(string results, string folder, string reportJson)
    {
        var directory = Path.Combine(results, folder);
        Directory.CreateDirectory(directory);
        File.WriteAllText(Path.Combine(directory, "report.json"), reportJson);
    }

    public static void Run()
    {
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

        const string Result = "BENCHMARK-EVENT {\"event\":\"result\",\"output\":\"C:/results/1\",\"report\":{" +
            "\"gpu\":\"Test GPU\",\"reference_mismatch_scenes\":[\"c4mp2\"]," +
            "\"scenes\":[{\"id\":\"c1mp1\",\"average_fps\":64.93,\"low_1_percent_fps\":41.2,\"p95_ms\":19.5,\"p99_ms\":24.25}]," +
            "\"overall\":{\"average_fps\":60,\"low_1_percent_fps\":40,\"p95_ms\":20,\"p99_ms\":25}," +
            "\"previous\":{\"finished\":\"2026-11-25T10:00:00Z\",\"overall\":{\"average_fps\":50,\"low_1_percent_fps\":35,\"p95_ms\":22,\"p99_ms\":28}}}}";
        var result = BenchmarkRunner.ParseEvent(Result)!;
        var report = result.Report!;
        Check(report.Scenes.Count == 1 && report.Scenes[0].Name == "c1mp1" && report.Scenes[0].P99Ms == 24.25, "scene figures");
        Check(report.Overall.AverageFps == 60 && report.Previous!.AverageFps == 50, "overall and previous figures");
        Check(report.OutputDirectory == "C:/results/1" && report.Gpu == "Test GPU", "report metadata");
        var table = BenchmarkRunner.FormatReport(report);
        Check(table.Contains("Avg FPS") && table.Contains("1% low") && table.Contains("p95 ms") && table.Contains("p99 ms"),
            "table header");
        Check(table.Contains("c1mp1          64.9      41.2     19.50     24.25"), "scene row layout:\n" + table);
        Check(table.Contains("Overall") && table.Contains("+20.0%"), "overall row or previous-run change:\n" + table);
        Check(table.Contains("c4mp2") && table.Contains("your own earlier runs"), "reference mismatch note");
        Check(report.Mode == "current", "version 1 report counts as current mode");
        Check(report.AverageFps == 64.93 && report.AverageLowOnePercentFps == 41.2,
            "version 1 averages fall back to the scene mean");
        Check(report.Score == BenchmarkScore.Compute(64.93, 41.2), "version 1 score is computed from the averages");
        Check(report.PreviousScore == null, "version 1 previous block carries no score");

        Check(BenchmarkScore.Compute(50, 30) == 4000, "score adds speed and smoothness");
        Check(BenchmarkScore.Compute(0, 0) == 0, "an empty run scores zero");
        // 12.5 is exact in binary and must round up like the coordinator does.
        Check(BenchmarkScore.Compute(0.125, 0.125) == 13, "halves round away from zero");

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

        // tools/benchmark/tests/test_player.py pins the same numbers for the coordinator.
        var sharedV1 = BenchmarkRunner.ParseEvent("BENCHMARK-EVENT {\"event\":\"result\",\"output\":\"C:/results/3\",\"report\":{" +
            "\"scenes\":[" + sharedScenes + "]," +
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
