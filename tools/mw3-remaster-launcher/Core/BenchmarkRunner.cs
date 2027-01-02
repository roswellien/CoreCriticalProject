using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Text.Json;

namespace MW3RemasterLauncher.Core;

/// <summary>One figure set for a benchmark scene or the whole suite.</summary>
// report.json also holds p95/p99 frame times and pooled overall figures; the card shows
// only these, so the launcher reads only these.
public sealed record BenchmarkFigures(string Name, double AverageFps, double LowOnePercentFps);

/// <summary>
/// What the settings page shows after a finished benchmark: the scene table plus the mode, the
/// averages and the score the coordinator computes. Saved reports are re-read for the history.
/// </summary>
public sealed record BenchmarkReport(
    IReadOnlyList<BenchmarkFigures> Scenes,
    string? Gpu,
    IReadOnlyList<string> ReferenceMismatchScenes,
    string? OutputDirectory,
    string Mode,
    string? Finished,
    double AverageFps,
    double AverageLowOnePercentFps,
    int Score,
    int? PreviousScore);

/// <summary>One line the coordinator printed for the launcher.</summary>
public sealed record BenchmarkEvent(string Kind, string? Stage, string? Scene, string? ErrorKind, string? Message,
    BenchmarkReport? Report);

/// <summary>
/// The benchmark score. The coordinator (tools/benchmark/player.py) computes it for new
/// reports; readers recompute it from scene means so saved totals cannot distort History.
/// </summary>
public static class BenchmarkScore
{
    /// <summary>(average FPS + average 1% low) x 50, halves rounded away from zero like the coordinator.</summary>
    public static int Compute(double averageFps, double averageLowOnePercentFps) =>
        checked((int)Math.Floor((averageFps + averageLowOnePercentFps) * 50 + 0.5));
}

/// <summary>
/// Runs the bundled four-scene arena benchmark (tools/benchmark/player.py) with the planner's
/// Python. The coordinator reads the saved launcher settings and active packs itself through the
/// Play planner, so the current mode uses exactly what Play would launch; the stock mode plays
/// the original look instead.
/// </summary>
public sealed class BenchmarkRunner
{
    public const string BenchmarkFolder = "Benchmark";
    public const string EventPrefix = "BENCHMARK-EVENT ";
    public const string CurrentMode = "current";
    public const string StockMode = "stock";

    private readonly string _basePath;
    private readonly NativeGameRunner _nativeRunner;
    private readonly string _workRoot;
    private readonly string _dataRoot;

    public BenchmarkRunner(string basePath, NativeGameRunner nativeRunner, string? workRoot = null, string? dataRoot = null)
    {
        _basePath = basePath;
        _nativeRunner = nativeRunner;
        _workRoot = workRoot ?? LauncherPaths.BenchmarkRoot;
        _dataRoot = dataRoot ?? LauncherPaths.DataRoot;
    }

    /// <summary>The coordinator script, or null when this install does not ship the benchmark.</summary>
    public string? FindCoordinator()
    {
        var script = Path.Combine(_basePath, BenchmarkFolder, "player.py");
        return File.Exists(script) ? script : null;
    }

    /// <summary>Arguments after the Python executable. -I keeps the user's Python setup out.</summary>
    public static IReadOnlyList<string> BuildArguments(string coordinator, string runtimeRoot, string plannerDirectory,
        string workRoot, string mode) =>
        new[] { "-I", "-B", coordinator, "--runtime", runtimeRoot, "--planner-dir", plannerDirectory, "--work-root", workRoot, "--mode", mode };

    public static Mw3RePlanningOptions PlanningOptions(LauncherSettings settings, Mw3ReRuntimeContract contract,
        IReadOnlyList<string> activePacks, string dataRoot)
    {
        var scenery = new List<string>();
        var (models, environments) = NativeGameRunner.SelectPreviewPacks(activePacks, scenery);
        var play = NativeGameRunner.PlanningOptionsForSettings(settings, contract,
            NativeGameRunner.PreviewDrawDistance(settings.DrawDistance, out _), models, environments,
            Path.Combine(dataRoot, "mw3-re/profiles/native-preview/mw3-headlights.txt"),
            NativeGameRunner.SelectUiPacks(activePacks), NativeGameRunner.SelectSkinPacks(activePacks), scenery);
        // The benchmark measures the game itself, so the monitor stays off whatever Play uses (#1262).
        // Night Visibility and Daytime Lighting stay off too: an extra full-screen pass or different
        // lighting would make results from different players impossible to compare (#1283, #1287).
        // So does upscaling: it draws the world at another resolution, and the game refuses a
        // scored run with it on (#869).
        // Ammo stays at the original counts too: the runtime applies the multiplier only in
        // campaign missions and does not refuse the flag in a benchmark, so the launcher forces
        // "1" and results stay comparable across players (#1446).
        return play with { RenderThread = true, Vsync = false, DiskCache = false,
            Preview = play.Preview! with { PerformanceMonitor = false, NightVisibility = "off",
                DaytimeLighting = false, Upscaler = "off", AmmoMultiplier = "1" } };
    }

    public async Task<BenchmarkEvent> RunAsync(string mode, LauncherSettings settings,
        IReadOnlyList<string> activePacks, Action<BenchmarkEvent> progress, CancellationToken cancellation)
    {
        if (mode != CurrentMode && mode != StockMode)
            throw new ArgumentException("Unknown benchmark mode: " + mode, nameof(mode));
        var coordinator = FindCoordinator() ?? throw new FileNotFoundException(
            "This launcher does not include the benchmark. Update Core Critical.");
        var runtimeRoot = _nativeRunner.RequireBundledMw3Re();
        // Same integrity checks as Play: pinned runtime hashes, no links, a contained executable.
        // The Python probe waits on a child process, so keep both off the UI thread.
        var python = await Task.Run(() =>
        {
            Mw3ReRuntimeContract.ReadStructure(runtimeRoot);
            return _nativeRunner.FindPlannerPython();
        }, cancellation);
        // Hold the update gate for the whole run so no update replaces the runtime or packs mid-suite.
        using var gate = GameUpdateGate.Acquire();
        var planner = Path.Combine(_basePath, NativeGameRunner.PlannerFolder);
        var start = new ProcessStartInfo(python)
        {
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
        };
        foreach (var argument in BuildArguments(coordinator, runtimeRoot, planner, _workRoot, mode))
            start.ArgumentList.Add(argument);
        start.Environment["PYTHONIOENCODING"] = "utf-8";
        if (mode == CurrentMode)
        {
            var contract = Mw3ReRuntimeContract.ReadStructure(runtimeRoot);
            var options = PlanningOptions(settings, contract, activePacks, _dataRoot);
            start.Environment["MW3_BENCHMARK_PLAY_REQUEST"] = Mw3ReLaunchRequest.Create(contract, options,
                settings.GamePath, _dataRoot, "native-preview");
        }

        using var process = Process.Start(start) ?? throw new InvalidOperationException("The benchmark did not start.");
        BenchmarkEvent? final = null;
        var errorTail = new Queue<string>();
        var errorReader = Task.Run(async () =>
        {
            while (await process.StandardError.ReadLineAsync() is { } line)
            {
                lock (errorTail)
                {
                    errorTail.Enqueue(line);
                    if (errorTail.Count > 5) errorTail.Dequeue();
                }
            }
        });
        void KillTree()
        {
            // Cancel runs this on the UI thread; a child exiting at the same moment can make
            // Kill throw, which must not crash the launcher.
            try { process.Kill(entireProcessTree: true); }
            catch (Exception error) when (error is InvalidOperationException or System.ComponentModel.Win32Exception
                                              or AggregateException or NotSupportedException) { }
        }
        using (cancellation.Register(KillTree))
        {
            try
            {
                while (await process.StandardOutput.ReadLineAsync() is { } line)
                {
                    if (ParseEvent(line) is not { } item) continue;
                    if (item.Kind is "result" or "error") final = item;
                    else progress(item);
                }
                await process.WaitForExitAsync(CancellationToken.None);
                await errorReader;
            }
            catch
            {
                // Never leave the coordinator or a game benchmarking after the launcher gives up.
                KillTree();
                throw;
            }
        }
        cancellation.ThrowIfCancellationRequested();
        if (final != null) return final;
        string tail;
        lock (errorTail) tail = string.Join(" ", errorTail);
        return new BenchmarkEvent("error", null, null, "failed",
            $"The benchmark stopped with status {process.ExitCode}. {tail}".Trim(), null);
    }

    /// <summary>
    /// Every saved report under the work root, newest first. One damaged report must not hide
    /// the others, so unreadable or invalid report files are skipped.
    /// </summary>
    public IReadOnlyList<BenchmarkReport> LoadHistory()
    {
        var results = Path.Combine(_workRoot, "results");
        if (!Directory.Exists(results)) return Array.Empty<BenchmarkReport>();
        var reports = new List<BenchmarkReport>();
        // Folder names are UTC timestamps yyyyMMdd-HHmmss, so name order is time order, newest first.
        var folders = Directory.GetDirectories(results).OrderByDescending(folder => folder, StringComparer.Ordinal);
        foreach (var folder in folders)
        {
            if (ReadReport(Path.Combine(folder, "report.json")) is { } report)
                reports.Add(report);
        }
        return reports;
    }

    /// <summary>
    /// Read one saved report.json, with the file's folder as the output directory. Returns null
    /// when the file is missing, unreadable or not a valid report: one damaged report must not
    /// hide the other saved runs.
    /// </summary>
    public static BenchmarkReport? ReadReport(string reportPath)
    {
        try
        {
            using var document = JsonDocument.Parse(File.ReadAllText(reportPath));
            return ParseReport(document.RootElement, Path.GetDirectoryName(reportPath));
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException
                                      or KeyNotFoundException or InvalidOperationException or FormatException or OverflowException)
        {
            return null;
        }
    }

    /// <summary>Parse one coordinator event line; other output is diagnostic text and returns null.</summary>
    public static BenchmarkEvent? ParseEvent(string line)
    {
        // The game shares the coordinator's stdout, so an event can follow its unterminated text.
        var start = line.IndexOf(EventPrefix, StringComparison.Ordinal);
        if (start < 0) return null;
        JsonDocument document;
        try { document = JsonDocument.Parse(line[(start + EventPrefix.Length)..]); }
        catch (JsonException) { return null; } // Child text that happens to share the prefix.
        using var parsed = document;
        var root = document.RootElement;
        if (root.ValueKind != JsonValueKind.Object || Text(root, "event") is not { } kind) return null;
        BenchmarkReport? report = null;
        if (kind == "result")
        {
            try { report = ParseReport(root.GetProperty("report"), Text(root, "output")); }
            catch (Exception error) when (error is JsonException or KeyNotFoundException
                or InvalidOperationException or FormatException or OverflowException)
            {
                return new BenchmarkEvent("error", null, null, "failed", "The benchmark report is incomplete or invalid.", null);
            }
        }
        return new BenchmarkEvent(kind, Text(root, "stage"), Text(root, "scene"), Text(root, "kind"),
            Text(root, "message"), report);
    }

    private static string? Text(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() : null;

    private static double? Number(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) && value.ValueKind != JsonValueKind.Null ? value.GetDouble() : null;

    // Report validation guarantees the complete suite before computing its means.
    private static double MeanOf(IReadOnlyList<BenchmarkFigures> scenes, Func<BenchmarkFigures, double> pick) =>
        scenes.Sum(pick) / scenes.Count;

    private static double ValidNumber(JsonElement element, string name)
    {
        var value = element.GetProperty(name).GetDouble();
        if (!double.IsFinite(value) || value < 0) throw new FormatException("Invalid benchmark figure: " + name);
        return value;
    }

    private static int ValidScore(double value)
    {
        if (!double.IsFinite(value) || value < 0 || value > int.MaxValue || value != Math.Floor(value))
            throw new FormatException("Invalid benchmark score");
        return (int)value;
    }

    private static BenchmarkFigures Figures(string name, JsonElement element) => new(name,
        ValidNumber(element, "average_fps"),
        ValidNumber(element, "low_1_percent_fps"));

    private static BenchmarkReport ParseReport(JsonElement report, string? output)
    {
        if (report.GetProperty("version").GetInt32() is not (1 or 2))
            throw new FormatException("Unknown benchmark report version");
        var expectedScenes = new[] { "c1mp1", "c2mp2", "c3mp1", "c4mp2" };
        foreach (var scene in report.GetProperty("scenes").EnumerateArray())
        {
            ValidNumber(scene, "p95_ms");
            ValidNumber(scene, "p99_ms");
        }
        var scenes = report.GetProperty("scenes").EnumerateArray()
            .Select(scene => Figures(scene.GetProperty("id").GetString()!, scene)).ToList();
        if (!scenes.Select(scene => scene.Name).SequenceEqual(expectedScenes))
            throw new FormatException("Expected the four ordered benchmark scenes");
        // Reports saved before modes existed were all current-settings runs.
        var mode = Text(report, "mode") ?? CurrentMode;
        var finished = Text(report, "finished");
        var averageFps = MeanOf(scenes, scene => scene.AverageFps);
        var averageLowOnePercentFps = MeanOf(scenes, scene => scene.LowOnePercentFps);
        // Validate saved fields for corruption, but derive redundant totals from the scenes.
        foreach (var field in new[] { "average_fps", "average_low_1_percent_fps" })
            if (Number(report, field) is not null) ValidNumber(report, field);
        var scoreNumber = Number(report, "score");
        if (scoreNumber.HasValue) ValidScore(scoreNumber.Value);
        var score = BenchmarkScore.Compute(averageFps, averageLowOnePercentFps);
        int? previousScore = null;
        if (report.TryGetProperty("previous", out var earlier) && earlier.ValueKind == JsonValueKind.Object)
        {
            var earlierScore = Number(earlier, "score");
            if (earlierScore.HasValue) previousScore = ValidScore(earlierScore.Value);
        }
        var mismatches = report.TryGetProperty("reference_mismatch_scenes", out var list)
            ? list.EnumerateArray().Select(item => item.GetString()!).ToList()
            : new List<string>();
        return new BenchmarkReport(scenes, Text(report, "gpu"), mismatches, output,
            mode, finished, averageFps, averageLowOnePercentFps, score, previousScore);
    }

    /// <summary>Plain status text for a progress event.</summary>
    public static string DescribeProgress(BenchmarkEvent item) => item.Stage switch
    {
        "generate" => $"Preparing the {item.Scene} replay from your MechWarrior 3 install (first run only, a few minutes per map)...",
        "play" => "Running the four benchmark scenes. Keep the game window in front until it closes.",
        _ => item.Message ?? "Running the benchmark...",
    };

    /// <summary>A message the player can act on for a failed run.</summary>
    public static string DescribeError(BenchmarkEvent item) => item.ErrorKind switch
    {
        "focus_lost" =>
            $"The benchmark window lost focus{(item.Scene is { } scene ? $" during {scene}" : "")}, so the run was stopped " +
            "and not scored. Keep the game window in front and don't switch apps until the benchmark finishes, then run it again.",
        "unsupported" => item.Message ?? "This game build does not include the benchmark. Update Core Critical.",
        _ => "The benchmark failed: " + (item.Message ?? "unknown error"),
    };
}

/// <summary>
/// Turns a saved report into the text the results card and the history window show, so those
/// texts can be checked without a window.
/// </summary>
public static class BenchmarkDisplay
{
    /// <summary>One row of the per-scene table on the results card.</summary>
    public sealed record BenchmarkSceneRow(string Label, string AverageFps, string LowOnePercentFps);

    /// <summary>One row of the results history window.</summary>
    public sealed record BenchmarkHistoryRow(string Finished, string Mode, string Score, string AverageFps, string AverageLowOnePercentFps);

    public static string ModeLabel(string mode)
    {
        if (mode == BenchmarkRunner.StockMode) return "Stock settings";
        if (mode == BenchmarkRunner.CurrentMode) return "Current launcher settings";
        // A report from a newer coordinator may name a mode this launcher doesn't know;
        // show it as written rather than calling it a current-settings run.
        return mode;
    }

    // The suite always plays its scenes in the same order, so a letter per scene is easier to
    // talk about than the map ids.
    public static string SceneLabel(int index, string sceneId) =>
        "Scene " + (char)('A' + index) + "  " + sceneId;

    public static IReadOnlyList<BenchmarkSceneRow> SceneRows(BenchmarkReport report)
    {
        var culture = CultureInfo.InvariantCulture;
        var rows = new List<BenchmarkSceneRow>();
        for (var index = 0; index < report.Scenes.Count; index++)
        {
            var scene = report.Scenes[index];
            rows.Add(new BenchmarkSceneRow(
                SceneLabel(index, scene.Name),
                scene.AverageFps.ToString("F1", culture),
                scene.LowOnePercentFps.ToString("F1", culture)));
        }
        return rows;
    }

    public static string FinishedText(string? finished)
    {
        // Reports store the finish time as UTC ISO text, but the player reads local time.
        if (DateTimeOffset.TryParse(finished, CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal, out var moment))
            return moment.ToLocalTime().ToString("yyyy-MM-dd HH:mm", CultureInfo.InvariantCulture);
        return "unknown time";
    }

    public static string DetailsText(BenchmarkReport report)
    {
        var parts = new List<string> { ModeLabel(report.Mode), FinishedText(report.Finished) };
        if (!string.IsNullOrEmpty(report.Gpu)) parts.Add(report.Gpu);
        return string.Join(" · ", parts);
    }

    public static string? ChangeText(BenchmarkReport report)
    {
        // Without a positive previous score there is nothing meaningful to compare against.
        if (report.PreviousScore is not { } previousScore || previousScore <= 0)
            return "No comparable previous run with verified effective settings and pack contents.";
        var culture = CultureInfo.InvariantCulture;
        var changePercent = (report.Score - previousScore) / (double)previousScore * 100;
        return "Previous run in this mode with the same settings: score " + previousScore.ToString(culture) +
            " (" + changePercent.ToString("+0.0;-0.0", culture) + "%).";
    }

    public static string? ReferenceNote(BenchmarkReport report)
    {
        if (report.ReferenceMismatchScenes.Count == 0) return null;
        return "Your replays for " + string.Join(", ", report.ReferenceMismatchScenes) +
            " differ from the reference build's, so compare these results only with your own earlier runs.";
    }

    public static IReadOnlyList<BenchmarkHistoryRow> HistoryRows(IReadOnlyList<BenchmarkReport> reports)
    {
        var culture = CultureInfo.InvariantCulture;
        var rows = new List<BenchmarkHistoryRow>();
        foreach (var report in reports)
        {
            rows.Add(new BenchmarkHistoryRow(
                FinishedText(report.Finished),
                ModeLabel(report.Mode),
                report.Score.ToString("0", culture),
                report.AverageFps.ToString("F1", culture),
                report.AverageLowOnePercentFps.ToString("F1", culture)));
        }
        return rows;
    }
}
