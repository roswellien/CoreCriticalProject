using System.Diagnostics;
using System.IO;
using System.Text;

namespace MW3RemasterLauncher.Core;

public sealed record PackCampaignEntry(string Id, string Name);
public sealed record PackEntryTick(PackCampaignEntry Entry, bool IsTicked);
public sealed record PackEntryWarning(string EntryId, string Reason)
{
    public override string ToString() => EntryId + ": " + Reason;
}

/// <summary>
/// Reads the runtime's campaigns/&lt;entry&gt;/mods.txt directly. Only exact mod= lines
/// are interpreted; all other bytes belong to the runtime or the player.
/// </summary>
public sealed class PackEntryTicks
{
    private sealed class EntryRefusedException(string message) : InvalidOperationException(message);
    private const string Marker = "mw3-campaign.txt";
    private readonly string dataRoot;
    private readonly Func<bool> gameIsRunning;
    public string WriteDirectory { get; }

    public PackEntryTicks(string dataRoot, string? writeDirectory = null, Func<bool>? gameIsRunning = null)
    {
        this.dataRoot = Path.GetFullPath(dataRoot);
        // This is NativeGameRunner's standard profile. Legacy modular content profiles
        // use a different write directory and are not part of this pack-tick path.
        WriteDirectory = Path.GetFullPath(writeDirectory ?? NativeGameRunner.StandardWriteDirectory(dataRoot));
        this.gameIsRunning = gameIsRunning ?? (() => AnyGameRunning(GamePrograms));
    }

    private static readonly string[] GamePrograms =
        ["entry_commandline", "Mech3", "MW3RemasterNative", "mw3", "mw3pm"];

    /// <summary>Whether a program with one of these names is open as a game, not just reading files.</summary>
    public static bool AnyGameRunning(IEnumerable<string> programNames)
    {
        foreach (var name in programNames)
        {
            var processes = Process.GetProcessesByName(name);
            try { if (NativeGameSession.AnyIsGame(processes)) return true; }
            finally { foreach (var process in processes) process.Dispose(); }
        }
        return false;
    }

    public void RequireGameClosed()
    {
        if (gameIsRunning())
            throw new InvalidOperationException("Close the game before changing gameplay pack ticks.");
    }

    public bool GameIsRunning => gameIsRunning();

    private string EntryDirectory(string id)
    {
        PackStorage.ValidatePath(id);
        if (id.Contains('/')) throw new InvalidDataException("An entry ID must be one folder name.");
        var directory = PackStorage.Resolve(WriteDirectory, "campaigns/" + id);
        PackStorage.EnsureNoLinks(directory);
        return directory;
    }

    private string TickPath(string id)
    {
        var directory = EntryDirectory(id);
        PackStorage.EnsureNoLinks(Path.Combine(directory, Marker));
        var path = Path.Combine(directory, "mods.txt");
        PackStorage.EnsureNoLinks(path);
        return path;
    }

    internal static bool IsDiscoveryFailure(Exception error) => error is InvalidDataException or
        IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException or
        System.Text.Json.JsonException or System.Security.SecurityException;

    private bool TryTickPath(string id, out string path, out string reason)
    {
        try
        {
            path = TickPath(id);
            if (File.Exists(Path.GetDirectoryName(path)))
                throw new EntryRefusedException("The entry path is a file rather than a folder.");
            if (Directory.Exists(path) || Directory.Exists(Path.Combine(Path.GetDirectoryName(path)!, Marker)))
                throw new EntryRefusedException("The tick file or ownership marker is a folder.");
            reason = "";
            return true;
        }
        catch (Exception error) when (IsDiscoveryFailure(error) || error is EntryRefusedException)
        {
            // One unusable folder or campaign row must not block the other entries.
            path = "";
            reason = error is InvalidDataException && error.Message.Contains("Links")
                ? "The entry, marker or tick file is a link; no tick files were changed."
                : error.Message;
            return false;
        }
    }

    private static void Warn(ICollection<PackEntryWarning>? warnings, string id, string reason)
    {
        var warning = new PackEntryWarning(id, reason);
        if (warnings != null && !warnings.Contains(warning)) warnings.Add(warning);
    }

    private bool TryCampaignsDirectory(ICollection<PackEntryWarning>? warnings, out string directory)
    {
        directory = Path.Combine(WriteDirectory, "campaigns");
        try
        {
            PackStorage.EnsureNoLinks(directory);
            for (var parent = WriteDirectory; parent != null; parent = Path.GetDirectoryName(parent))
                if (File.Exists(parent))
                    throw new EntryRefusedException("The write directory or a parent is a file rather than a folder.");
            if (File.Exists(directory))
                throw new EntryRefusedException("The campaigns path is a file rather than a folder.");
            return true;
        }
        catch (Exception error) when (IsDiscoveryFailure(error) || error is EntryRefusedException)
        {
            var reason = error is InvalidDataException && error.Message.Contains("Links")
                ? "The campaigns folder or a parent is a link. Gameplay entries are unavailable; no tick files were changed."
                : "Gameplay entries are unavailable: " + error.Message;
            Warn(warnings, "All gameplay entries", reason);
            return false;
        }
    }

    private static string[] ReadDirectories(string directory, string source,
        ICollection<PackEntryWarning>? warnings)
    {
        try
        {
            if (File.Exists(directory)) throw new IOException("The source path is a file rather than a folder.");
            return Directory.Exists(directory) ? Directory.GetDirectories(directory) : [];
        }
        catch (Exception error) when (IsDiscoveryFailure(error))
        {
            Warn(warnings, source, "Cannot list entries here: " + error.Message);
            return [];
        }
    }

    /// <summary>
    /// Mirrors campaign_entries.cpp's names, including unplayed campaigns and saved copies.
    /// This only locates entries; pack validity and content reporting remain separate.
    /// </summary>
    public IReadOnlyList<PackCampaignEntry> Entries(IEnumerable<PackManifest> installedPacks,
        ICollection<PackEntryWarning>? warnings = null)
    {
        if (!TryCampaignsDirectory(warnings, out var campaigns)) return [];
        var entries = new Dictionary<string, PackCampaignEntry>(StringComparer.OrdinalIgnoreCase);
        void Add(string id, string name)
        {
            if (TryTickPath(id, out _, out var reason)) entries.TryAdd(id, new(id, name));
            else Warn(warnings, id, reason);
        }
        Add("mw3", "MechWarrior 3");
        Add("ia", "Instant Action");
        Add("mp", "Multiplayer");

        var mods = Path.Combine(WriteDirectory, "mods");
        var playerModDirectories = ReadDirectories(mods, "Player mods", warnings);
        var playerModNames = playerModDirectories.Select(Path.GetFileName)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        // Player-mod discovery is read-only. Like the runtime, it follows redirected mods folders.
        foreach (var directory in playerModDirectories.OrderBy(path => path, StringComparer.Ordinal))
            AddModEntries(directory, Path.GetFileName(directory), Add, warnings);
        foreach (var pack in installedPacks.Where(pack => pack.HasGameplay))
        {
            // find_pack_mods reserves every player folder name, even without mod.txt.
            try
            {
                if (playerModNames.Contains(pack.Id)) continue;
                AddModEntries(PackStorage.Resolve(pack.DirectoryPath, pack.Gameplay!.Root), pack.Id, Add, warnings);
            }
            catch (Exception error) when (IsDiscoveryFailure(error))
            {
                Warn(warnings, pack.Id, "Cannot read this pack's campaign entries: " + error.Message);
            }
        }

        foreach (var directory in ReadDirectories(campaigns, "Saved campaigns", warnings)
            .OrderBy(path => path, StringComparer.Ordinal))
        {
            var id = Path.GetFileName(directory);
            if (!TryTickPath(id, out _, out var reason))
            {
                Warn(warnings, id, reason);
                continue;
            }
            if (File.Exists(Path.Combine(directory, Marker))) Add(id, id);
        }
        return entries.Values.ToList();
    }

    private static void AddModEntries(string directory, string modId, Action<string, string> add,
        ICollection<PackEntryWarning>? warnings)
    {
        try { ReadModEntries(directory, modId, add, warnings); }
        catch (Exception error) when (IsDiscoveryFailure(error))
        {
            Warn(warnings, modId, "Cannot read this mod's campaign entries: " + error.Message);
        }
    }

    private static void ReadModEntries(string directory, string modId, Action<string, string> add,
        ICollection<PackEntryWarning>? warnings)
    {
        var path = Path.Combine(directory, "mod.txt");
        if (!File.Exists(path)) return;
        var fields = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var campaigns = new List<string>();
        foreach (var raw in File.ReadLines(path))
        {
            var line = raw.Trim();
            if (line.StartsWith('#')) continue;
            var equals = line.IndexOf('=');
            if (equals < 0) continue;
            var key = line[..equals].Trim();
            var value = line[(equals + 1)..].Trim();
            fields[key] = value;
            if (key.Equals("campaign", StringComparison.OrdinalIgnoreCase) && value.Length > 0)
                campaigns.Add(value);
        }
        fields.TryGetValue("name", out var name);
        fields.TryGetValue("kind", out var kind);
        fields.TryGetValue("base", out var baseEntry);
        fields.TryGetValue("for", out var game);
        if (string.IsNullOrEmpty(name) || (!string.IsNullOrEmpty(game) &&
            !game.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries)[0]
                .Equals("mw3", StringComparison.OrdinalIgnoreCase))) return;
        if (string.Equals(kind, "assets", StringComparison.OrdinalIgnoreCase)) return;
        if (campaigns.Count == 0)
        {
            if (string.Equals(kind, "campaign", StringComparison.OrdinalIgnoreCase) || !string.IsNullOrEmpty(baseEntry))
                add(modId, name);
            return;
        }
        foreach (var campaign in campaigns)
        {
            // campaign_load takes the filename without .txt, never an authored title, as the ID.
            var filename = Path.GetFileName(campaign.Replace('\\', '/'));
            var id = filename.EndsWith(".txt", StringComparison.OrdinalIgnoreCase) ? filename[..^4] : filename;
            var entryId = modId + "~" + id;
            var shownName = name;
            try
            {
                // Validate the relative path without rejecting a read-only mods junction.
                var relative = campaign.Replace('\\', '/');
                PackStorage.ValidatePath(relative);
                string? campaignName = null;
                var repeatedName = false;
                var hasMission = false;
                foreach (var raw in File.ReadLines(Path.Combine(directory,
                    relative.Replace('/', Path.DirectorySeparatorChar))))
                {
                    var line = raw.Trim();
                    if (line.StartsWith('#')) continue;
                    var equals = line.IndexOf('=');
                    if (equals < 0) continue;
                    var key = line[..equals].Trim();
                    var value = line[(equals + 1)..].Trim();
                    if (key.Equals("name", StringComparison.OrdinalIgnoreCase))
                    {
                        if (campaignName != null) repeatedName = true;
                        campaignName = value;
                    }
                    if (key.Equals("mission", StringComparison.OrdinalIgnoreCase) && value.Length > 0) hasMission = true;
                }
                // campaign_parse refuses repeated names and files with no missions.
                // This is temporary entry discovery; the runtime report remains authoritative.
                if (!repeatedName && hasMission && !string.IsNullOrEmpty(campaignName)) shownName = campaignName;
                else Warn(warnings, entryId, "The campaign has no unique name or no missions; using the mod name.");
            }
            catch (Exception error) when (IsDiscoveryFailure(error))
            {
                Warn(warnings, entryId, "Cannot read the campaign title; using the mod name. " + error.Message);
            }
            add(entryId, shownName);
        }
    }

    public IReadOnlyList<PackEntryTick> Read(PackManifest pack, IEnumerable<PackManifest> installedPacks,
        ICollection<PackEntryWarning>? warnings = null)
    {
        if (!pack.HasGameplay) return Array.Empty<PackEntryTick>();
        var ticks = new List<PackEntryTick>();
        foreach (var entry in Entries(installedPacks, warnings))
        {
            try { ticks.Add(new(entry, ContainsTick(ReadBytes(TickPath(entry.Id)), pack.Id))); }
            catch (Exception error) when (IsDiscoveryFailure(error))
            {
                Warn(warnings, entry.Id, "Cannot read this entry's ticks: " + error.Message);
            }
        }
        return ticks;
    }

    public IReadOnlyList<PackEntryTick> ReadReported(PackManifest pack, ContentReport report,
        ICollection<PackEntryWarning> warnings)
    {
        if (!pack.HasGameplay || !TryCampaignsDirectory(warnings, out _)) return [];
        var source = report.Sources.FirstOrDefault(source => !source.IsPlayerMod && source.Id == pack.Id);
        var ticks = new List<PackEntryTick>();
        foreach (var entry in report.Entries())
        {
            if (TryTickPath(entry.Id, out _, out var reason))
                ticks.Add(new(entry, source?.TickedFor.Contains(entry.Id, StringComparer.OrdinalIgnoreCase) == true));
            else Warn(warnings, entry.Id, reason);
        }
        return ticks;
    }

    private static byte[] ReadBytes(string path)
    {
        try { return File.ReadAllBytes(path); }
        catch (FileNotFoundException) { return []; }
        catch (DirectoryNotFoundException) { return []; }
    }

    private static IEnumerable<(int Start, int ContentEnd, int End)> Lines(byte[] bytes)
    {
        for (var start = 0; start < bytes.Length;)
        {
            var newline = Array.IndexOf(bytes, (byte)'\n', start);
            var end = newline < 0 ? bytes.Length : newline + 1;
            var contentEnd = newline < 0 ? end : newline;
            if (contentEnd > start && bytes[contentEnd - 1] == '\r') contentEnd--;
            yield return (start, contentEnd, end);
            start = end;
        }
    }

    private static bool Matches(byte[] bytes, int start, int end, string id) =>
        bytes.AsSpan(start, end - start).SequenceEqual(Encoding.ASCII.GetBytes("mod=" + id));

    private static bool ContainsTick(byte[] bytes, string id) =>
        Lines(bytes).Any(line => Matches(bytes, line.Start, line.ContentEnd, id));

    private static byte[] Change(byte[] bytes, string id, bool ticked)
    {
        if (ticked)
        {
            if (ContainsTick(bytes, id)) return bytes;
            var newline = bytes.AsSpan().IndexOf("\r\n"u8) >= 0 ? "\r\n" : "\n";
            var separator = bytes.Length > 0 && bytes[^1] != '\n' ? newline : "";
            return bytes.Concat(Encoding.ASCII.GetBytes(separator + "mod=" + id + newline)).ToArray();
        }
        using var output = new MemoryStream();
        foreach (var line in Lines(bytes))
            if (!Matches(bytes, line.Start, line.ContentEnd, id))
                output.Write(bytes, line.Start, line.End - line.Start);
        return output.ToArray();
    }

    private void Replace(string path, byte[] bytes)
    {
        RequireGameClosed();
        PackStorage.EnsureNoLinks(path);
        var temporary = path + ".launcher-" + Guid.NewGuid().ToString("N") + ".new";
        try
        {
            using (var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                stream.Write(bytes);
                stream.Flush(flushToDisk: true);
            }
            RequireGameClosed();
            File.Move(temporary, path, overwrite: true);
        }
        finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }

    private static void CheckEntryOwnership(PackCampaignEntry entry, string directory)
    {
        try
        {
            var marker = Path.Combine(directory, Marker);
            if (Directory.Exists(directory) && !File.Exists(marker) &&
                Directory.EnumerateFileSystemEntries(directory).Any())
                throw new EntryRefusedException("Cannot change gameplay ticks for " + entry.Id +
                    ": this folder holds files the game did not put there.");
        }
        catch (Exception error) when (IsDiscoveryFailure(error))
        {
            // This is still inspection, before any edit. Defaults can skip the entry
            // when its ownership cannot be checked, just as when ownership is refused.
            throw new EntryRefusedException("Cannot inspect the entry folder for " + entry.Id + ": " + error.Message);
        }
    }

    private void EnsureEntry(PackCampaignEntry entry, string directory,
        List<string>? createdFiles, List<string>? createdDirectories)
    {
        RequireGameClosed();
        CheckEntryOwnership(entry, directory);
        var marker = Path.Combine(directory, Marker);
        var missing = new Stack<string>();
        for (var parent = directory; parent != null && !Directory.Exists(parent);
            parent = Path.GetDirectoryName(parent))
            missing.Push(parent);
        foreach (var path in missing)
        {
            RequireGameClosed();
            Directory.CreateDirectory(path);
            createdDirectories?.Add(path);
        }
        if (!File.Exists(marker))
        {
            RequireGameClosed();
            using var stream = new FileStream(marker, FileMode.CreateNew, FileAccess.Write, FileShare.None);
            createdFiles?.Add(marker);
            var text = $"\"{entry.Name}\" ({entry.Id}): its mods, pilots and saves, made by the game. " +
                "Deleting this folder deletes them." + Environment.NewLine;
            stream.Write(Encoding.UTF8.GetBytes(text));
        }
        // Tick editing needs only the marker. The runtime's entry_ensure creates
        // pilots/games and configs when it prepares this entry for play.
    }

    private void WriteTick(PackCampaignEntry entry, string packId, bool ticked,
        List<string>? createdFiles = null, List<string>? createdDirectories = null)
    {
        if (!TryTickPath(entry.Id, out var path, out var reason))
            throw new EntryRefusedException("Cannot change gameplay ticks for " + entry.Id + ": " + reason);
        EnsureEntry(entry, Path.GetDirectoryName(path)!, createdFiles, createdDirectories);
        var before = ReadBytes(path);
        var after = Change(before, PackStorage.ValidateId(packId), ticked);
        if (!before.AsSpan().SequenceEqual(after)) Replace(path, after);
    }

    public void SetTick(PackManifest pack, PackCampaignEntry entry, bool ticked)
    {
        if (!pack.HasGameplay) throw new InvalidOperationException("Visual-only packs have no gameplay ticks.");
        RequireGameClosed();
        using var gate = GameUpdateGate.Acquire(dataRoot);
        RequireGameClosed();
        WriteTick(entry, pack.Id, ticked);
    }

    // The caller holds GameUpdateGate throughout installation/uninstallation.
    internal IReadOnlyList<PackEntryWarning> InstallDefaults(PackManifest pack,
        IEnumerable<PackManifest> installedPacks, Action? completeInstall = null)
    {
        if (!pack.HasGameplay) return [];
        var warnings = new List<PackEntryWarning>();
        var sources = installedPacks.Append(pack).DistinctBy(source => source.Id);
        var entries = Entries(sources, warnings).Where(entry => entry.Id != "mw3").ToList();
        var originals = new List<(string Path, bool Existed, byte[] Bytes)>();
        var createdFiles = new List<string>();
        var createdDirectories = new List<string>();
        try
        {
            foreach (var entry in entries)
            {
                try
                {
                    if (!TryTickPath(entry.Id, out var path, out var reason))
                        throw new EntryRefusedException(reason);
                    CheckEntryOwnership(entry, Path.GetDirectoryName(path)!);
                    originals.Add((path, File.Exists(path), ReadBytes(path)));
                    WriteTick(entry, pack.Id, true, createdFiles, createdDirectories);
                }
                catch (Exception refusal) when (refusal is EntryRefusedException || IsDiscoveryFailure(refusal))
                {
                    Warn(warnings, entry.Id, refusal.Message);
                }
            }
            // Include the visuals selection in the tick journal's commit boundary.
            completeInstall?.Invoke();
            return warnings;
        }
        catch (Exception failure)
        {
            IReadOnlyList<PackEntryWarning> KeepInstalled()
            {
                // Deleting the payload would strand ticks which cannot safely be restored
                // while the game reads them. Finish registration and surface a recovery step.
                var missing = new List<string>();
                foreach (var entry in entries)
                {
                    try
                    {
                        if (!TryTickPath(entry.Id, out var path, out _) ||
                            !ContainsTick(ReadBytes(path), pack.Id)) missing.Add(entry.Id);
                    }
                    catch (Exception error) when (IsDiscoveryFailure(error))
                    {
                        missing.Add(entry.Id);
                    }
                }
                var message = "The pack remains installed with its gameplay ticks as written";
                message += pack.HasVisuals
                    ? " and visuals off. Close the game, then turn visuals on."
                    : ". Close the game before changing gameplay ticks.";
                message += missing.Count > 0
                    ? " Default gameplay entries left unticked or unreadable: " +
                        string.Join(", ", missing) + ". After closing the game, tick them in " +
                        "Gameplay entries."
                    : " No default gameplay entries were left unticked.";
                warnings.Add(new("Pack installation", message));
                return warnings;
            }
            // A global failure (for example, the game starting) still rolls back the install.
            // Ordinary per-entry I/O failures above only skip that entry with a warning.
            var failures = new List<Exception> { failure };
            var unrestoredTicks = false;
            foreach (var original in originals.AsEnumerable().Reverse())
            {
                try
                {
                    if (File.Exists(original.Path) == original.Existed &&
                        ReadBytes(original.Path).AsSpan().SequenceEqual(original.Bytes)) continue;
                    RequireGameClosed();
                    PackStorage.EnsureNoLinks(original.Path);
                    if (original.Existed) Replace(original.Path, original.Bytes);
                    else File.Delete(original.Path);
                }
                catch (Exception restoreFailure)
                {
                    if (GameIsRunning) return KeepInstalled();
                    unrestoredTicks = true;
                    failures.Add(restoreFailure);
                }
            }
            // The journal records successful creations, including a partially written
            // marker. Nonrecursive deletion preserves any unrelated content added later.
            foreach (var marker in createdFiles.AsEnumerable().Reverse())
            {
                try
                {
                    RequireGameClosed();
                    PackStorage.EnsureNoLinks(marker);
                    File.Delete(marker);
                }
                catch (Exception restoreFailure)
                {
                    if (unrestoredTicks && GameIsRunning) return KeepInstalled();
                    failures.Add(restoreFailure);
                }
            }
            foreach (var directory in createdDirectories.AsEnumerable().Reverse())
            {
                try
                {
                    RequireGameClosed();
                    PackStorage.EnsureNoLinks(directory);
                    Directory.Delete(directory, recursive: false);
                }
                catch (Exception restoreFailure)
                {
                    if (unrestoredTicks && GameIsRunning) return KeepInstalled();
                    failures.Add(restoreFailure);
                }
            }
            if (failures.Count > 1)
                throw new AggregateException(
                    "Default gameplay ticks failed; some installation cleanup " +
                        "could not be completed.",
                    failures);
            throw;
        }
    }

    internal IReadOnlyList<PackEntryWarning> RemovePack(string packId)
    {
        RequireGameClosed();
        var warnings = new List<PackEntryWarning>();
        if (!TryCampaignsDirectory(warnings, out var campaigns)) return warnings;
        foreach (var directory in ReadDirectories(campaigns, "Saved campaigns", warnings))
        {
            var id = Path.GetFileName(directory);
            if (!TryTickPath(id, out var path, out var reason))
            {
                Warn(warnings, id, reason);
                continue;
            }
            var official = new[] { "mw3", "ia", "mp" }.Contains(id, StringComparer.OrdinalIgnoreCase);
            if (!official && !File.Exists(Path.Combine(directory, Marker))) continue;
            if (!File.Exists(path)) continue;
            // entry_ticks reads the three built-ins even without a marker. Cleanup
            // only edits their existing ticks; it must not adopt these folders.
            try
            {
                var before = ReadBytes(path);
                var after = Change(before, PackStorage.ValidateId(packId), false);
                if (!before.AsSpan().SequenceEqual(after)) Replace(path, after);
            }
            catch (Exception error) when (IsDiscoveryFailure(error))
            {
                Warn(warnings, id, "Cannot remove this pack's tick; the entry was skipped. " + error.Message);
            }
        }
        return warnings;
    }
}
