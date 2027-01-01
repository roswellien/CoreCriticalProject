using System.Globalization;
using System.IO;
using System.Text;
using System.Text.Json;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>Chooses how to start a map that was just installed.</summary>
public static class MapPlay
{
    public const string InstantAction = "ia";
    private static readonly TimeSpan ReportTimeout = TimeSpan.FromSeconds(30);

    public static IReadOnlyList<string> Arguments(MapPackMission mission) =>
        ["--entry", InstantAction, "--entry-mission", mission.World,
            mission.Number.ToString(CultureInfo.InvariantCulture)];

    /// <summary>Asks the game itself which mission of an installed map it would start.</summary>
    /// <param name="modsRoot">The folder that directly holds the installed packs.</param>
    public static async Task<MapPackMission> AskGameAsync(LauncherInputs inputs, string modsRoot,
        string dataRoot, MapBuildResult built, CancellationToken cancellation)
    {
        ArgumentNullException.ThrowIfNull(inputs);
        var answer = await new ContentReportReader(timeout: ReportTimeout).ReadAsync(
            () => NativeGameRunner.CreateContentReportCommand(inputs.RuntimeExecutable,
                inputs.StockRoot, NativeGameRunner.StandardWriteDirectory(dataRoot), modsRoot),
            () => NativeGameRunner.RunningGamesOrNone(dataRoot, null).Count > 0, cancellation);
        return answer.Report is null ? throw new InvalidOperationException(answer.Reason)
            : FindMission(answer.Report, built);
    }

    /// <summary>
    /// Makes sure that the game would start this pack's own map, and no other with the same name.
    /// Throws with what the player can do about it.
    /// </summary>
    public static MapPackMission FindMission(ContentReport report, MapBuildResult built)
    {
        ArgumentNullException.ThrowIfNull(report);
        ArgumentNullException.ThrowIfNull(built);
        var source = report.Sources.FirstOrDefault(entry => !entry.IsPlayerMod
            && entry.Id.Equals(built.PackId, StringComparison.OrdinalIgnoreCase));
        if (source is null || !source.Used)
            throw new InvalidOperationException($"The game doesn't use the pack {built.PackId}. "
                + "Look at it on the launcher's MODS & PACKS tab.");
        if (!IsTicked(source))
            throw new InvalidOperationException($"{built.Title} isn't ticked for Instant Action. "
                + "Tick it on the launcher's MODS & PACKS tab, then play again.");

        var listed = NamesOf(source, "missions", kind: null)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        var missions = built.Missions.Where(
            mission => listed.Contains($"{mission.World}/{mission.Number}")).ToList();
        if (missions.Count != 1)
            throw new InvalidOperationException(missions.Count == 0
                ? "The game doesn't list this map's mission. This needs a newer game version."
                : "The pack holds several missions, and Studio can only start one.");

        var mission = missions[0];
        var rival = report.Sources.FirstOrDefault(other => other.Used && IsTicked(other)
            && !other.Id.Equals(source.Id, StringComparison.OrdinalIgnoreCase)
            && NamesOf(other, "maps", "world").Contains(
                mission.World, StringComparer.OrdinalIgnoreCase));
        if (rival is not null)
            throw new InvalidOperationException($"{rival.Name} also adds a map named "
                + $"{mission.World}, so the game could start that one. Untick it for Instant Action.");
        return mission;
    }

    private static bool IsTicked(ContentSource source) =>
        source.TickedFor.Contains(InstantAction, StringComparer.OrdinalIgnoreCase);

    private static IEnumerable<string> NamesOf(ContentSource source, string category, string? kind)
    {
        if (!source.Document.GetProperty("adds").TryGetProperty(category, out var items)) yield break;
        foreach (var item in items.EnumerateArray())
        {
            if (item.TryGetProperty("used", out var used) && used.ValueKind == JsonValueKind.False)
                continue;
            if (kind is not null && (!item.TryGetProperty("kind", out var found)
                || found.GetString() != kind)) continue;
            yield return item.GetProperty("name").GetString()!;
        }
    }
}

/// <summary>
/// Follows the log of a game that was just started. A map counts as running only when the log shows
/// that its pack was mounted, its world was added and its mission finished loading, in that order.
/// </summary>
public sealed class MapLaunchLog
{
    private const int MaxLogBytes = 16 * 1024 * 1024;
    private const string NotStarted = "the game started its log";
    private readonly string file;
    private readonly (DateTime Written, long Length) before;
    private readonly byte[] earlier;
    private readonly (string Name, string Text)[] steps;

    // The game ends its loading phase in the log after a failure too, so these lines are looked
    // for as well. They come from app_mission.cpp and app_engine.h.
    private static readonly (string Line, string Meaning)[] Failures =
    [
        ("mw3: the mission load failed", "The game couldn't load the map."),
        ("mw3: Not enough video memory to load this mission",
            "The game hasn't enough video memory for the map.")
    ];

    /// <summary>Call this before the game starts, so an older log can't count.</summary>
    public MapLaunchLog(string writeFolder, string packId, string world)
    {
        file = Path.Combine(writeFolder, "mw3.log");
        before = Stamp();
        earlier = File.Exists(file) ? ReadBytes() : [];
        // The game writes these lines. Each name is followed by what comes after it there, so
        // that one map can't count for another whose name starts with the same letters.
        steps =
        [
            ("the pack was mounted", $"mw3: mod {packId} ("),
            ("the map was added", $"mw3:   world {world} added"),
            ("the map started to load", $"Loading [ {world} ]"),
            ("the mission finished loading", "mw3: phase end mission-load")
        ];
    }

    /// <summary>
    /// The first thing the log doesn't show yet, or null when the map is running. Throws when the
    /// log shows that the map failed to load.
    /// </summary>
    public string? FindMissing()
    {
        string text;
        try
        {
            if (!File.Exists(file) || Stamp() == before) return NotStarted;
            text = ReadLog();
        }
        // A starting game moves the last log away, which can happen between any two lines here.
        catch (Exception error) when (error is FileNotFoundException or DirectoryNotFoundException)
        {
            return NotStarted;
        }

        int from = 0;
        foreach (var (name, expected) in steps)
        {
            int found = text.IndexOf(expected, from, StringComparison.OrdinalIgnoreCase);
            if (found < 0) return name;
            from = found + expected.Length;
        }
        foreach (var (line, meaning) in Failures)
            if (text.Contains(line, StringComparison.Ordinal))
                throw new InvalidOperationException($"{meaning} Its log says more: {file}");
        return null;
    }

    /// <summary>
    /// Waits until the map runs. Cancelling stops the waiting, not the game. Throws when the game
    /// ends first or takes too long, and says what the log didn't show.
    /// </summary>
    public async Task WaitAsync(Task? gameEnded, TimeSpan limit, TimeSpan interval,
        CancellationToken cancellation)
    {
        var deadline = DateTime.UtcNow + limit;
        while (true)
        {
            cancellation.ThrowIfCancellationRequested();
            // Asked before the log is read, because a game can write its last lines and end
            // between the two.
            bool hasEnded = gameEnded?.IsCompleted == true;
            if (FindMissing() is not { } missing) return;
            if (hasEnded)
                throw new InvalidOperationException(
                    $"The game closed too early. Its log doesn't show that {missing}: {file}");
            if (DateTime.UtcNow >= deadline)
                throw new TimeoutException("The map hasn't started after "
                    + $"{limit.TotalMinutes:0} minutes. The log doesn't show that {missing}: {file}");
            await Task.Delay(interval, cancellation);
        }
    }

    private (DateTime Written, long Length) Stamp()
    {
        var info = new FileInfo(file);
        return info.Exists ? (info.LastWriteTimeUtc, info.Length) : default;
    }

    private string ReadLog()
    {
        // The game normally starts a new log. When it can't move the last one away, it writes
        // below the old lines, and those must not count for this start.
        var bytes = ReadBytes();
        int start = earlier.Length > 0 && bytes.AsSpan().StartsWith(earlier) ? earlier.Length : 0;
        return Encoding.UTF8.GetString(bytes, start, bytes.Length - start);
    }

    private byte[] ReadBytes()
    {
        // The game keeps the file open while it runs.
        using var stream = new FileStream(
            file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        var bytes = new byte[Math.Min(stream.Length, MaxLogBytes)];
        int count = stream.ReadAtLeast(bytes, bytes.Length, throwOnEndOfStream: false);
        return bytes[..count];
    }
}
