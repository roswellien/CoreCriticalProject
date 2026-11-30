using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text.Json;

namespace MW3RemasterLauncher.Core
{
    /// <summary>One duplicate relative filename and the precedence claimed by active packs.</summary>
    public class PackConflict
    {
        public string RelativePath { get; set; } = string.Empty;
        public string WinningPackName { get; set; } = string.Empty;
        public string OverriddenPackName { get; set; } = string.Empty;
    }

    /// <summary>Maintain the launcher's discovered packs and user-selected priority order.</summary>
    /// <remarks>
    /// Collection order is precedence order; InspectConflicts reports the first claim.
    /// PackStorage validates and stages imported files. Publisher authentication and
    /// host compatibility are separate from archive integrity.
    /// </remarks>
    public class PackManager
    {
        private readonly string _modsRoot;
        private readonly string _dataRoot;
        public PackEntryTicks EntryTicks { get; }
        public PackVisualsList Visuals { get; }
        public string VisualsStatus { get; private set; } = "";
        public string GameId { get; }
        private readonly ObservableCollection<PackManifest> _packs = new();

        public ObservableCollection<PackManifest> Packs => _packs;
        public string ModsRoot => _modsRoot;
        public List<string> DiscoveryErrors { get; } = new();
        public List<PackEntryWarning> EntryWarnings { get; } = new();
        public ContentReportResult ContentReportState { get; private set; } = new(null, "It has not been read yet.");
        public event Action? ContentReportChanged;
        private Func<System.Threading.CancellationToken, System.Threading.Tasks.Task<ContentReportResult>>? reportReader;
        private System.Threading.CancellationTokenSource? reportCancellation;
        private int reportGeneration;

        public void ConfigureContentReport(
            Func<System.Threading.CancellationToken, System.Threading.Tasks.Task<ContentReportResult>> reader) => reportReader = reader;

        public void SuspendContentReport(string reason)
        {
            reportGeneration++;
            var previous = reportCancellation;
            reportCancellation = null;
            try { previous?.Cancel(); }
            catch (Exception) { reason += " The previous report could not be cancelled."; }
            ContentReportState = new(null, reason);
            NotifyContentReportChanged();
        }

        public async System.Threading.Tasks.Task RefreshContentReportAsync()
        {
            var generation = reportGeneration;
            System.Threading.CancellationTokenSource? cancellation = null;
            ContentReportResult result;
            try
            {
                // Cancel older work without discarding the report still being displayed.
                // A completed failure replaces it with the visible unavailable reason below.
                reportGeneration++;
                generation = reportGeneration;
                reportCancellation?.Cancel();
                cancellation = new System.Threading.CancellationTokenSource();
                reportCancellation = cancellation;
                if (EntryTicks.GameIsRunning) result = new(null, "Close the game to refresh the report.");
                else if (reportReader == null) result = new(null, "This runtime has no report reader.");
                // Command setup may inspect runtime metadata. It must never hold up the UI or
                // pack mutations, even when the adapter fails to observe cancellation.
                else result = await System.Threading.Tasks.Task.Run(() => reportReader(cancellation.Token))
                    .WaitAsync(TimeSpan.FromSeconds(6), cancellation.Token);
            }
            catch (OperationCanceledException) when (cancellation?.IsCancellationRequested == true) { return; }
            catch (TimeoutException)
            {
                var reason = "The report command timed out.";
                try { cancellation?.Cancel(); }
                catch (Exception) { reason += " The previous report could not be cancelled."; }
                result = new(null, reason);
            }
            catch (Exception) { result = new(null, "The report command failed."); }
            finally
            {
                if (ReferenceEquals(reportCancellation, cancellation)) reportCancellation = null;
                cancellation?.Dispose();
            }
            if (generation != reportGeneration) return;
            ContentReportState = result;
            NotifyContentReportChanged();
        }

        private void NotifyContentReportChanged()
        {
            var subscribers = ContentReportChanged?.GetInvocationList();
            if (subscribers == null) return;
            foreach (Action subscriber in subscribers)
            {
                try { subscriber(); }
                catch (Exception)
                {
                    // A display adapter must not break pack operations or async UI handlers.
                    // Keep the failure visible without exposing arbitrary exception paths.
                    ContentReportState = ContentReportState with { Reason = "A content report subscriber failed." };
                }
            }
        }

        public void SetEntryTick(PackManifest pack, PackCampaignEntry entry, bool ticked)
        {
            EntryTicks.SetTick(pack, entry, ticked);
            _ = RefreshContentReportAsync();
        }

        public PackManager(string basePath, string gameId = GameCatalog.Mw3, PackEntryTicks? entryTicks = null)
        {
            _dataRoot = Path.GetFullPath(basePath);
            EntryTicks = entryTicks ?? new PackEntryTicks(basePath);
            GameId = GameCatalog.Get(gameId).Id;
            _modsRoot = Path.GetFullPath(Path.Combine(GameCatalog.PackBase(basePath, GameId), "mods"));
            Visuals = new PackVisualsList(_modsRoot, EntryTicks);
            PackStorage.EnsureNoLinks(_modsRoot);
            if (!Directory.Exists(_modsRoot))
            {
                Directory.CreateDirectory(_modsRoot);
            }
        }

        /// <summary>Rescan directories/archives, then restore the requested enabled order.</summary>
        /// <remarks>Null and an empty list both start stock; existing explicit choices persist.</remarks>
        public void RefreshPacks(List<string>? activeOrder = null)
        {
            _packs.Clear();
            DiscoveryErrors.Clear();
            if (!Directory.Exists(_modsRoot)) return;

            using var storageLock = PackStorage.Lock(_modsRoot);
            PackStorage.Recover(_modsRoot);
            // Loose archives require an explicit import. Startup never overwrites installed content.
            var discovered = new List<PackManifest>();

            // 1. Scan subdirectories under mods/
            foreach (var dir in Directory.GetDirectories(_modsRoot))
            {
                if (Path.GetFileName(dir).StartsWith('.')) continue;
                var manifestFile = Path.Combine(dir, "pack.json");
                if (File.Exists(manifestFile))
                {
                    try
                    {
                        var manifest = PackStorage.ReadManifest(manifestFile);
                        GameCatalog.RequirePackTarget(manifest.GameId, GameId);
                        if (!string.Equals(Path.GetFileName(dir), manifest.Id, StringComparison.Ordinal))
                            throw new InvalidDataException("Installed directory and pack ID disagree.");
                        if (manifest != null && !string.IsNullOrWhiteSpace(manifest.Id))
                        {
                            manifest.DirectoryPath = dir;
                            var preview = Path.Combine(dir, "preview.png");
                            if (File.Exists(preview))
                            {
                                manifest.PreviewImagePath = preview;
                            }
                            manifest.IsOfficial = false; // IDs are not authenticated publisher identities.
                            discovered.Add(manifest);
                        }
                    }
                    catch (Exception ex)
                    {
                        DiscoveryErrors.Add(Path.GetFileName(dir) + ": " + ex.Message);
                    }
                }
            }

            // 3. Apply activeOrder if provided, otherwise default to official packs first
            if (activeOrder != null)
            {
                var orderMap = activeOrder.Select((id, index) => new { id, index }).ToDictionary(x => x.id, x => x.index);
                discovered = discovered
                    .OrderBy(p => orderMap.TryGetValue(p.Id, out var idx) ? idx : int.MaxValue)
                    .ThenBy(p => p.IsOfficial ? 0 : 1)
                    .ThenBy(p => p.Name)
                    .ToList();

                foreach (var p in discovered)
                {
                    p.IsEnabled = activeOrder.Contains(p.Id);
                }
            }
            else
            {
                discovered = discovered
                    .OrderBy(p => p.IsOfficial ? 0 : 1)
                    .ThenBy(p => p.Name)
                    .ToList();
                foreach (var p in discovered) p.IsEnabled = false;
            }

            discovered = OrderVisualsFirst(discovered, ReadVisualsSelection(discovered));
            for (int i = 0; i < discovered.Count; i++)
            {
                discovered[i].Priority = i;
                _packs.Add(discovered[i]);
            }
        }

        /// <summary>Read pack metadata and replace its extracted local directory.</summary>
        /// <remarks>
        /// Verification completes in staging before activation. A previous version is
        /// retained for rollback; manifest hashes do not authenticate the publisher.
        /// </remarks>
        public PackManifest InstallPack(string archivePath, bool autoDeleteSource = false,
            IProgress<PackInstallProgress>? progress = null)
        {
            if (!File.Exists(archivePath))
            {
                throw new FileNotFoundException("Asset pack file not found", archivePath);
            }

            var manifest = InstallStoredPack(archivePath, progress);
            return RegisterInstalled(manifest, archivePath, autoDeleteSource);
        }

        public async System.Threading.Tasks.Task<PackManifest> InstallPackAsync(string archivePath,
            IProgress<PackInstallProgress>? progress = null)
        {
            var manifest = await System.Threading.Tasks.Task.Run(() => InstallStoredPack(archivePath, progress));
            return RegisterInstalled(manifest, archivePath, false);
        }

        private PackManifest InstallStoredPack(string archivePath, IProgress<PackInstallProgress>? progress)
        {
            EntryTicks.RequireGameClosed();
            using var gate = GameUpdateGate.Acquire(_dataRoot);
            EntryTicks.RequireGameClosed();
            return PackStorage.Install(_modsRoot, archivePath, GameId, progress,
                activated: (pack, replacing) =>
                {
                    if (replacing || !pack.HasGameplay)
                    {
                        UpdateInstalledVisuals(pack, replacing);
                        return;
                    }
                    var sourceWarnings = new List<PackEntryWarning>();
                    var skipped = EntryTicks.InstallDefaults(pack, InstalledGameplayPacks(sourceWarnings),
                        () => UpdateInstalledVisuals(pack, replacing));
                    // One entry may fail discovery and tick editing for different reasons.
                    // Show it once after install while keeping every explanation.
                    pack.DefaultTickWarnings = sourceWarnings.Concat(skipped)
                        .GroupBy(warning => warning.EntryId, StringComparer.OrdinalIgnoreCase)
                        .Select(entry => new PackEntryWarning(entry.Key,
                            string.Join(" ", entry.Select(warning => warning.Reason).Distinct())))
                        .ToArray();
                });
        }

        private static List<PackManifest> OrderVisualsFirst(IEnumerable<PackManifest> packs,
            IReadOnlyList<string> ids)
        {
            var rank = ids.Select((id, index) => (id, index))
                .ToDictionary(item => item.id, item => item.index, StringComparer.Ordinal);
            return packs.OrderBy(pack => rank.GetValueOrDefault(pack.Id, int.MaxValue)).ToList();
        }

        private IReadOnlyList<string> ReadVisualsSelection(IEnumerable<PackManifest> packs)
        {
            var installed = packs.ToList();
            IReadOnlyList<string> ids;
            try
            {
                ids = Visuals.Read(installed);
                VisualsStatus = "";
            }
            catch (Exception error) when (PackEntryTicks.IsDiscoveryFailure(error))
            {
                ids = [];
                VisualsStatus = "Cannot read pack visuals: " + error.Message;
            }
            var enabled = ids.ToHashSet(StringComparer.Ordinal);
            foreach (var pack in installed) pack.VisualsEnabled = enabled.Contains(pack.Id);
            return ids;
        }

        public void RefreshVisualsSelection()
        {
            var ordered = OrderVisualsFirst(_packs, ReadVisualsSelection(_packs));
            for (var index = 0; index < ordered.Count; index++)
            {
                var current = _packs.IndexOf(ordered[index]);
                if (current != index) _packs.Move(current, index);
                ordered[index].Priority = index;
            }
        }

        // Installation runs before the observable collection is updated. Read the activated
        // directories rather than a potentially stale UI collection, ignoring broken siblings.
        private List<PackManifest> InstalledVisualPacks()
        {
            var installed = new List<PackManifest>();
            foreach (var directory in Directory.GetDirectories(_modsRoot))
            {
                if (Path.GetFileName(directory).StartsWith('.')) continue;
                try
                {
                    var pack = PackStorage.ReadManifest(Path.Combine(directory, "pack.json"));
                    GameCatalog.RequirePackTarget(pack.GameId, GameId);
                    if (pack.Id != Path.GetFileName(directory)) continue;
                    pack.DirectoryPath = directory;
                    installed.Add(pack);
                }
                catch (Exception error) when (PackEntryTicks.IsDiscoveryFailure(error)) { }
            }
            return installed;
        }

        private void UpdateInstalledVisuals(PackManifest pack, bool replacing)
        {
            if (GameId != GameCatalog.Mw3 || (!pack.HasVisuals && !Visuals.Exists)) return;
            var installed = InstalledVisualPacks();
            var enabled = Visuals.Read(installed).ToList();
            if (!replacing && pack.HasVisuals)
            {
                // A formerly unknown line must not let a fresh install outrank existing choices.
                enabled.RemoveAll(id => id == pack.Id);
                enabled.Add(pack.Id);
            }
            Visuals.Write(OrderVisualsFirst(installed, enabled), enabled);
        }

        public void SetVisualsEnabled(PackManifest pack, bool enabled)
        {
            if (!_packs.Contains(pack) || !pack.HasVisuals)
                throw new InvalidOperationException("This installed pack has no visuals section.");
            Visuals.RequireGameClosed();
            using var gate = GameUpdateGate.Acquire(_dataRoot);
            using var storageLock = PackStorage.Lock(_modsRoot);
            var selected = Visuals.Read(_packs).ToHashSet(StringComparer.Ordinal);
            if (enabled) selected.Add(pack.Id);
            else selected.Remove(pack.Id);
            Visuals.Write(_packs, selected);
            RefreshVisualsSelection();
            _ = RefreshContentReportAsync();
        }

        private IEnumerable<PackManifest> InstalledGameplayPacks(ICollection<PackEntryWarning> warnings)
        {
            foreach (var directory in Directory.GetDirectories(_modsRoot))
            {
                if (Path.GetFileName(directory).StartsWith('.')) continue;
                PackManifest manifest;
                try
                {
                    var path = Path.Combine(directory, "pack.json");
                    if (!File.Exists(path)) continue;
                    manifest = PackStorage.ReadManifest(path);
                    GameCatalog.RequirePackTarget(manifest.GameId, GameId);
                    if (Path.GetFileName(directory) != manifest.Id)
                        throw new InvalidDataException("Installed directory and pack ID disagree.");
                    if (!manifest.HasGameplay) continue;
                    var gameplay = PackStorage.Resolve(directory, manifest.Gameplay!.Root);
                    if (!Directory.Exists(gameplay))
                        throw new InvalidDataException("The gameplay root is missing or is not a folder.");
                    manifest.DirectoryPath = directory;
                }
                catch (Exception error)
                {
                    // Like RefreshPacks, isolate every sibling's reader/validation failure.
                    // This block only reads; it must never abort another pack's installation.
                    warnings.Add(new(Path.GetFileName(directory), "Ignoring this installed pack: " + error.Message));
                    continue;
                }
                yield return manifest;
            }
        }

        public IReadOnlyList<PackEntryTick> ReadEntryTicks(PackManifest pack)
        {
            EntryWarnings.Clear();
            if (ContentReportState.Report is { } report)
                return EntryTicks.ReadReported(pack, report, EntryWarnings);
            // Temporary compatibility fallback until all supported runtimes implement contract 3.
            EntryWarnings.Add(new("Gameplay entries", "Using temporary local discovery; the list may be incomplete. " +
                ContentReportState.Status));
            return EntryTicks.Read(pack, InstalledGameplayPacks(EntryWarnings), EntryWarnings);
        }

        private PackManifest RegisterInstalled(PackManifest manifest, string archivePath, bool autoDeleteSource)
        {
            var preview = Path.Combine(manifest.DirectoryPath, "preview.png");
            if (File.Exists(preview)) manifest.PreviewImagePath = preview;
            // Remove existing entry with same ID if present
            var existing = _packs.FirstOrDefault(p => p.Id == manifest.Id);
            if (existing != null)
            {
                manifest.IsEnabled = existing.IsEnabled;
                var index = _packs.IndexOf(existing);
                _packs[index] = manifest;
            }
            else if (manifest.SchemaVersion == 3) _packs.Add(manifest);
            else _packs.Insert(0, manifest);
            RefreshVisualsSelection();
            for (int i = 0; i < _packs.Count; i++) _packs[i].Priority = i;

            if (autoDeleteSource && Path.GetDirectoryName(archivePath) == _modsRoot)
            {
                try { File.Delete(archivePath); } catch { }
            }

            _ = RefreshContentReportAsync();
            return manifest;
        }

        /// <summary>Delete the discovered directory and remove its collection entry.</summary>
        /// <remarks>Only launcher-owned discovered state is intended; caller paths are not validated here.</remarks>
        public bool UninstallPack(PackManifest pack)
        {
            if (pack == null) return false;
            EntryWarnings.Clear();

            EntryTicks.RequireGameClosed();
            using var gate = GameUpdateGate.Acquire(_dataRoot);
            EntryTicks.RequireGameClosed();

            var target = PackStorage.Resolve(_modsRoot, PackStorage.ValidateId(pack.Id));
            if (!string.Equals(Path.GetFullPath(pack.DirectoryPath), target, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Cannot uninstall content outside its owned pack directory.");
            using (var storageLock = PackStorage.Lock(_modsRoot))
            {
                if (GameId == GameCatalog.Mw3 && Visuals.Exists)
                {
                    var installed = InstalledVisualPacks();
                    var enabled = Visuals.Read(installed).Where(id => id != pack.Id).ToList();
                    Visuals.Write(OrderVisualsFirst(installed, enabled), enabled);
                }
                // Only a gameplay pack ever owned tick lines. For any other pack a mod= line with
                // its ID is a player mod of the same name, which uninstall must leave alone.
                if (GameId == GameCatalog.Mw3 && pack.HasGameplay)
                    EntryWarnings.AddRange(EntryTicks.RemovePack(pack.Id));
                var previous = PackStorage.Resolve(_modsRoot, ".rollback-" + pack.Id);
                if (Directory.Exists(previous)) PackStorage.DeleteOwnedTree(previous);
                if (Directory.Exists(target)) PackStorage.DeleteOwnedTree(target);
            }

            _packs.Remove(pack);
            for (int i = 0; i < _packs.Count; i++) _packs[i].Priority = i;
            _ = RefreshContentReportAsync();
            return true;
        }

        /// <summary>Swap with the retained previous version without changing enabled order.</summary>
        public void RollbackPack(PackManifest pack)
        {
            EntryTicks.RequireGameClosed();
            using var gate = GameUpdateGate.Acquire(_dataRoot);
            EntryTicks.RequireGameClosed();
            using var storageLock = PackStorage.Lock(_modsRoot);
            var target = PackStorage.Resolve(_modsRoot, PackStorage.ValidateId(pack.Id));
            var previous = PackStorage.Resolve(_modsRoot, ".rollback-" + pack.Id);
            if (!Directory.Exists(previous)) throw new InvalidOperationException("No previous version is available.");
            var restored = PackStorage.ReadManifest(Path.Combine(previous, "pack.json"));
            GameCatalog.RequirePackTarget(restored.GameId, GameId);
            if (restored.Id != pack.Id) throw new InvalidDataException("Rollback identity mismatch.");
            // Keep the previous directory until it has been activated; a failed move restores it.
            var swap = PackStorage.Resolve(_modsRoot, ".staging-" + Guid.NewGuid().ToString("N"));
            Directory.Move(target, swap);
            try
            {
                Directory.Move(previous, target);
                try { UpdateInstalledVisuals(restored, replacing: true); }
                catch
                {
                    Directory.Move(target, previous);
                    throw;
                }
            }
            catch { Directory.Move(swap, target); throw; }
            Directory.Move(swap, previous);
            restored.DirectoryPath = target;
            restored.IsEnabled = pack.IsEnabled;
            restored.Priority = pack.Priority;
            _packs[_packs.IndexOf(pack)] = restored;
            RefreshVisualsSelection();
            _ = RefreshContentReportAsync();
        }

        /// <summary>Move a discovered pack by an index offset and renumber display priorities.</summary>
        public void MovePriority(PackManifest pack, int direction)
        {
            int oldIndex = _packs.IndexOf(pack);
            if (oldIndex < 0) return;

            int newIndex = oldIndex + direction;
            if (newIndex < 0 || newIndex >= _packs.Count) return;

            if (_packs.Any(item => item.HasVisuals))
            {
                Visuals.RequireGameClosed();
                using var gate = GameUpdateGate.Acquire(_dataRoot);
                using var storageLock = PackStorage.Lock(_modsRoot);
                var enabled = Visuals.Read(_packs);
                var reordered = _packs.ToList();
                reordered.RemoveAt(oldIndex);
                reordered.Insert(newIndex, pack);
                Visuals.Write(reordered, enabled);
            }
            _packs.Move(oldIndex, newIndex);
            for (int i = 0; i < _packs.Count; i++) _packs[i].Priority = i;
            _ = RefreshContentReportAsync();
        }

        /// <summary>Report duplicate relative paths; do not copy or merge their contents.</summary>
        public List<PackConflict> InspectConflicts()
        {
            var conflicts = new List<PackConflict>();
            var activePacks = _packs.Where(p => p.IsEnabled).ToList();
            var claimedFiles = new Dictionary<string, PackManifest>(StringComparer.OrdinalIgnoreCase);

            foreach (var pack in activePacks)
            {
                if (!Directory.Exists(pack.DirectoryPath)) continue;

                if (pack.SchemaVersion == 2)
                {
                    if (pack.NativePayload?.Profile == SkinPack.Profile)
                        foreach (var skin in SkinPack.Read(pack.DirectoryPath, pack))
                        {
                            var key = "skin/" + skin.Id;
                            if (claimedFiles.TryGetValue(key, out var winner))
                                conflicts.Add(new PackConflict { RelativePath = key, WinningPackName = winner.Name, OverriddenPackName = pack.Name });
                            else claimedFiles[key] = pack;
                        }
                    if (pack.NativePayload?.Profile == CinematicPack.Profile)
                        foreach (var clip in CinematicPack.Read(pack.DirectoryPath, pack).Where(c => c.Replaces != null))
                        {
                            var key = "cinematic/" + clip.Replaces;
                            if (claimedFiles.TryGetValue(key, out var winner))
                                conflicts.Add(new PackConflict { RelativePath = key, WinningPackName = winner.Name, OverriddenPackName = pack.Name });
                            else claimedFiles[key] = pack;
                        }
                    if (pack.NativePayload?.Profile == UiPack.Profile)
                    {
                        var key = "ui/" + UiPack.Read(pack.DirectoryPath, pack).Kind;
                        if (claimedFiles.TryGetValue(key, out var winner))
                            conflicts.Add(new PackConflict { RelativePath = key, WinningPackName = winner.Name, OverriddenPackName = pack.Name });
                        else claimedFiles[key] = pack;
                    }
                    if (pack.NativePayload?.Profile == MusicPack.Profile)
                    {
                        const string key = "music/cd-soundtrack";
                        if (claimedFiles.TryGetValue(key, out var winner))
                            conflicts.Add(new PackConflict { RelativePath = key, WinningPackName = winner.Name, OverriddenPackName = pack.Name });
                        else claimedFiles[key] = pack;
                    }
                    foreach (var id in pack.Provides?.Mechs ?? new List<string>())
                    {
                        var key = "chassis/" + id;
                        if (claimedFiles.TryGetValue(key, out var winner))
                            conflicts.Add(new PackConflict { RelativePath = key, WinningPackName = winner.Name, OverriddenPackName = pack.Name });
                        else claimedFiles[key] = pack;
                    }
                    continue;
                }
                var files = Directory.GetFiles(pack.DirectoryPath, "*.*", SearchOption.AllDirectories);
                foreach (var file in files)
                {
                    var rel = Path.GetRelativePath(pack.DirectoryPath, file);
                    if (rel.Equals("pack.json", StringComparison.OrdinalIgnoreCase) ||
                        rel.Equals("preview.png", StringComparison.OrdinalIgnoreCase))
                    {
                        continue;
                    }

                    if (claimedFiles.TryGetValue(rel, out var winningPack))
                    {
                        conflicts.Add(new PackConflict
                        {
                            RelativePath = rel,
                            WinningPackName = winningPack.Name,
                            OverriddenPackName = pack.Name
                        });
                    }
                    else
                    {
                        claimedFiles[rel] = pack;
                    }
                }
            }

            return conflicts;
        }

        /// <summary>Snapshot enabled IDs in precedence order for settings persistence.</summary>
        public List<string> GetActivePackIds()
        {
            return _packs.Where(p => p.IsEnabled).Select(p => p.Id).ToList();
        }

        /// <summary>Snapshot enabled local directories without validating or composing their payloads.</summary>
        public List<string> GetActivePackDirectories()
        {
            return _packs.Where(p => p.IsEnabled).Select(p => p.DirectoryPath).ToList();
        }
    }
}
