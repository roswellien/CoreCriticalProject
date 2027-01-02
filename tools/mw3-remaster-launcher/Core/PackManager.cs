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
        // Internal so the launcher window can show the same refusal before calling the manager.
        internal const string UnavailableMessage =
            "The pack folder is not available. Choose a folder on the MODS & PACKS tab.";
        private readonly PackVisualsList? _visuals;
        public PackEntryTicks EntryTicks { get; }
        public PackVisualsList Visuals
        {
            get
            {
                RequireLibrary();
                return _visuals!;
            }
        }
        public bool IsAvailable { get; }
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
            if (!IsAvailable)
            {
                SuspendContentReport(UnavailableMessage);
                return;
            }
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
            RequireLibrary();
            EntryTicks.RequireGameClosed();
            using (var gate = GameUpdateGate.Acquire(_dataRoot))
            using (var storageLock = PackStorage.Lock(_modsRoot))
            {
                // Unticking remains possible when a previously discovered development
                // pack has lost its receipt. Enabling must admit the current on-disk bytes.
                if (ticked)
                {
                    var knownDevelopment = pack.IsLocalStudioDevelopment
                        || PackCheck.IsReservedEngineVersion(pack.MinEngineVersion);
                    try
                    {
                        LocalStudioDevelopment.ReadAdmittedManifest(_modsRoot, pack.DirectoryPath,
                            knownDevelopment: knownDevelopment);
                    }
                    catch (Exception error) when (!knownDevelopment
                        && PackEntryTicks.IsDiscoveryFailure(error)
                        && !(error is InvalidDataException refusal && LocalStudioDevelopment.IsDevelopmentRefusal(refusal)))
                    {
                        // Ordinary rows always allowed tick edits without reopening optional metadata.
                        // Known development failures are converted to admission refusals by the reader.
                    }
                }
                EntryTicks.SetTickUnderGate(pack, entry, ticked);
            }
            _ = RefreshContentReportAsync();
        }

        public PackManager(string basePath, string gameId = GameCatalog.Mw3,
            PackEntryTicks? entryTicks = null, string? packLibraryRoot = null)
            : this(basePath, gameId, entryTicks, packLibraryRoot, isAvailable: true)
        {
        }

        public static PackManager CreateUnavailable(string basePath, string gameId = GameCatalog.Mw3)
        {
            return new PackManager(basePath, gameId, null, null, isAvailable: false);
        }

        private PackManager(string basePath, string gameId, PackEntryTicks? entryTicks,
            string? packLibraryRoot, bool isAvailable)
        {
            _dataRoot = Path.GetFullPath(basePath);
            EntryTicks = entryTicks ?? new PackEntryTicks(basePath);
            GameId = GameCatalog.Get(gameId).Id;
            IsAvailable = isAvailable;
            if (!IsAvailable)
            {
                _modsRoot = string.Empty;
                // Visuals access is refused rather than constructing a list with an empty root.
                SuspendContentReport(UnavailableMessage);
                return;
            }
            _modsRoot = PackLibrary.ModsRoot(packLibraryRoot ?? basePath, GameId);
            _visuals = new PackVisualsList(_modsRoot, EntryTicks);
            PackStorage.EnsureNoLinks(_modsRoot);
            if (!Directory.Exists(_modsRoot))
            {
                Directory.CreateDirectory(_modsRoot);
            }
        }

        private void RequireLibrary()
        {
            if (!IsAvailable) throw new InvalidOperationException(UnavailableMessage);
        }

        /// <summary>
        /// Reads an installed pack's manifest. A reserved development pack (0.0.0) is admitted
        /// only through a valid local Mod Studio development receipt; otherwise it is refused.
        /// </summary>
        internal static PackManifest ReadDiscoveredManifest(string modsRoot, string directory)
            => LocalStudioDevelopment.ReadAdmittedManifest(modsRoot, directory);

        /// <summary>Rescan directories/archives, then restore the requested enabled order.</summary>
        /// <remarks>Null and an empty list both start stock; existing explicit choices persist.</remarks>
        public void RefreshPacks(List<string>? activeOrder = null)
        {
            _packs.Clear();
            DiscoveryErrors.Clear();
            if (!IsAvailable || !Directory.Exists(_modsRoot)) return;

            using var storageLock = PackStorage.Lock(_modsRoot);
            try
            {
                PackStorage.Recover(_modsRoot);
                // Loose archives require an explicit import. Startup never overwrites installed content.
                LocalStudioDevelopment.CleanPending(_modsRoot);
            }
            catch (Exception error) when (PackEntryTicks.IsDiscoveryFailure(error))
            {
                // Recovery damage must not switch off every pack: record it and scan anyway;
                // each pack's own reader below is isolated like any other discovery failure.
                DiscoveryErrors.Add("pack recovery: " + error.Message);
            }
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
                        var manifest = ReadDiscoveredManifest(_modsRoot, dir);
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
                    p.IsEnabled = p.SchemaVersion != 3 && activeOrder.Contains(p.Id);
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

            if (GameId == GameCatalog.Mw3)
                discovered = OrderVisualSlots(discovered, ReadVisualsSelection(discovered));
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
            RequireLibrary();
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
            RequireLibrary();
            var manifest = await System.Threading.Tasks.Task.Run(() => InstallStoredPack(archivePath, progress));
            return RegisterInstalled(manifest, archivePath, false);
        }

        /// <summary>
        /// Installs a local Mod Studio development pack (reserved min_engine_version 0.0.0)
        /// with its verified receipt evidence. Ordinary InstallPack/InstallPackAsync and every
        /// import, download or update refuse the reserved value instead.
        /// </summary>
        public async System.Threading.Tasks.Task<PackManifest> InstallLocalModStudioDevelopmentAsync(
            string archivePath, LocalStudioDevelopmentRequest development,
            IProgress<PackInstallProgress>? progress = null)
        {
            RequireLibrary();
            if (!File.Exists(archivePath))
            {
                throw new FileNotFoundException("Asset pack file not found", archivePath);
            }
            development.Validate();
            var manifest = await System.Threading.Tasks.Task.Run(
                () => InstallStoredPack(archivePath, progress, development));
            return RegisterInstalled(manifest, archivePath, false);
        }

        private PackManifest InstallStoredPack(string archivePath, IProgress<PackInstallProgress>? progress,
            LocalStudioDevelopmentRequest? development = null)
        {
            EntryTicks.RequireGameClosed();
            using var gate = GameUpdateGate.Acquire(_dataRoot);
            EntryTicks.RequireGameClosed();
            try
            {
                return PackStorage.Install(_modsRoot, archivePath, GameId, progress,
                    development: development,
                    activated: (pack, replacing) =>
                    {
                        if (replacing || !pack.HasGameplay)
                        {
                            UpdateInstalledVisuals(pack, replacing);
                            return;
                        }
                        var sourceWarnings = new List<PackEntryWarning>();
                        var skipped = EntryTicks.InstallDefaults(pack,
                            InstalledGameplayPacks(sourceWarnings),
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
            catch (InvalidDataException error) when (development is null && error.Message.StartsWith(
                PackCheck.ReservedEngineVersionCode + ":", StringComparison.Ordinal))
            {
                // Plain guidance for the person holding a local test build.
                throw new InvalidDataException(error.Message +
                    " This is a local Mod Studio test build, not a released pack: ask for a released pack, " +
                    "or build and test the pack in your own Mod Studio.", error);
            }
        }

        private static List<PackManifest> OrderVisualSlots(IEnumerable<PackManifest> packs,
            IReadOnlyList<string> ids)
        {
            var ordered = packs.ToList();
            var enabled = ids.ToHashSet(StringComparer.Ordinal);
            var byId = ordered.Where(pack => pack.HasVisuals && enabled.Contains(pack.Id))
                .ToDictionary(pack => pack.Id, StringComparer.Ordinal);
            var selected = new Queue<PackManifest>(
                ids.Where(byId.ContainsKey).Select(id => byId[id]));
            for (var index = 0; index < ordered.Count; index++)
            {
                if (ordered[index].HasVisuals && enabled.Contains(ordered[index].Id))
                    ordered[index] = selected.Dequeue();
            }
            return ordered;
        }

        private void ApplyPackOrder(IReadOnlyList<PackManifest> ordered)
        {
            for (var index = 0; index < ordered.Count; index++)
            {
                var current = _packs.IndexOf(ordered[index]);
                if (current != index) _packs.Move(current, index);
                ordered[index].Priority = index;
            }
        }

        private void WriteVisualsSelection(IEnumerable<PackManifest> installed,
            IReadOnlyList<string> ids)
        {
            var byId = installed.ToDictionary(pack => pack.Id, StringComparer.Ordinal);
            Visuals.Write(ids.Where(byId.ContainsKey).Select(id => byId[id]), ids);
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
            if (!IsAvailable || GameId != GameCatalog.Mw3) return;
            ApplyPackOrder(OrderVisualSlots(_packs, ReadVisualsSelection(_packs)));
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
                    var pack = ReadDiscoveredManifest(_modsRoot, directory);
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
            WriteVisualsSelection(installed, enabled);
        }

        public void SetVisualsEnabled(PackManifest pack, bool enabled)
        {
            RequireLibrary();
            if (GameId != GameCatalog.Mw3 || !_packs.Contains(pack) || !pack.HasVisuals)
                throw new InvalidOperationException("This installed pack has no visuals section.");
            Visuals.RequireGameClosed();
            using var gate = GameUpdateGate.Acquire(_dataRoot);
            using var storageLock = PackStorage.Lock(_modsRoot);
            var installed = InstalledVisualPacks();
            if (!installed.Any(item => item.Id == pack.Id && item.HasVisuals))
                throw new InvalidOperationException("This installed pack has no visuals section.");
            // A reserved development pack is revalidated before its visuals are turned on or off.
            LocalStudioDevelopment.ReadAdmittedManifest(_modsRoot, pack.DirectoryPath);
            var selected = Visuals.Read(installed).ToList();
            if (enabled && !selected.Contains(pack.Id, StringComparer.Ordinal))
                selected.Add(pack.Id);
            if (!enabled) selected.RemoveAll(id => id == pack.Id);
            WriteVisualsSelection(installed, selected);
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
                    manifest = ReadDiscoveredManifest(_modsRoot, directory);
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
            if (!IsAvailable) return [];
            return ReadEntryTicks(pack, EntryWarnings);
        }

        private IReadOnlyList<PackEntryTick> ReadEntryTicks(PackManifest pack,
            ICollection<PackEntryWarning> warnings)
        {
            if (ContentReportState.Report is { } report)
                return EntryTicks.ReadReported(pack, report, warnings);
            // Temporary compatibility fallback until all supported runtimes implement contract 3.
            warnings.Add(new("Gameplay entries",
                "Using temporary local discovery; the list may be incomplete. " +
                    ContentReportState.Status));
            return EntryTicks.Read(pack, InstalledGameplayPacks(warnings), warnings);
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
            if (manifest.SchemaVersion == 3) manifest.IsEnabled = false;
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
            RequireLibrary();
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
                PackStorage.Recover(_modsRoot);
                List<PackManifest>? installed = null;
                List<string>? enabled = null;
                if (GameId == GameCatalog.Mw3 && Visuals.Exists)
                {
                    // Refuse unsafe paths before deleting anything; publish only after removal.
                    installed = InstalledVisualPacks();
                    enabled = Visuals.Read(installed).Where(id => id != pack.Id).ToList();
                }
                // Only a gameplay pack ever owned tick lines. For any other pack a mod= line with
                // its ID is a player mod of the same name, which uninstall must leave alone.
                if (GameId == GameCatalog.Mw3 && pack.HasGameplay)
                {
                    PackStorage.FaultStep("uninstall-ticks");
                    EntryWarnings.AddRange(EntryTicks.RemovePack(pack.Id));
                }
                var previous = PackStorage.Resolve(_modsRoot, ".rollback-" + pack.Id);
                var transaction = LocalStudioDevelopment.Transaction.Begin(_modsRoot, "uninstall", pack.Id);
                if (transaction is not null)
                {
                    LocalStudioDevelopment.DeleteAll(_modsRoot, pack.Id);
                    PackStorage.TransactionBoundary("uninstall-authorization-revoked");
                }
                PackStorage.FaultStep("uninstall-delete-rollback");
                if (transaction is not null) transaction.DetachForDeletion(_modsRoot, previous, "rollback");
                else if (Directory.Exists(previous)) PackStorage.DeleteOwnedTree(previous);
                if (transaction is not null) PackStorage.TransactionBoundary("uninstall-rollback-deleted");
                PackStorage.FaultStep("uninstall-delete-target");
                if (transaction is not null) transaction.DetachForDeletion(_modsRoot, target, "active");
                else if (Directory.Exists(target)) PackStorage.DeleteOwnedTree(target);
                if (transaction is not null) PackStorage.TransactionBoundary("uninstall-target-deleted");
                // The receipt leaves with the pack, in the same transaction.
                PackStorage.FaultStep("uninstall-receipt");
                LocalStudioDevelopment.TryCleanup(() => LocalStudioDevelopment.DeleteAll(_modsRoot, pack.Id));
                _packs.Remove(pack);
                for (int i = 0; i < _packs.Count; i++) _packs[i].Priority = i;
                // Skipped tick cleanup retains the prior selection. A stale visual line is a
                // safe unknown-pack warning, while rewriting after a failed tick step is not.
                if (installed != null && enabled != null && EntryWarnings.Count == 0)
                    WriteVisualsSelection(installed, enabled);
                if (transaction is not null) LocalStudioDevelopment.Transaction.Complete(_modsRoot, transaction);
            }

            _ = RefreshContentReportAsync();
            return true;
        }

        /// <summary>Swap with the retained previous version without changing enabled order.</summary>
        public void RollbackPack(PackManifest pack)
        {
            RequireLibrary();
            EntryTicks.RequireGameClosed();
            using var gate = GameUpdateGate.Acquire(_dataRoot);
            EntryTicks.RequireGameClosed();
            using var storageLock = PackStorage.Lock(_modsRoot);
            PackStorage.Recover(_modsRoot);
            var target = PackStorage.Resolve(_modsRoot, PackStorage.ValidateId(pack.Id));
            var previous = PackStorage.Resolve(_modsRoot, ".rollback-" + pack.Id);
            if (!Directory.Exists(previous)) throw new InvalidOperationException("No previous version is available.");
            // The previous version may itself be a local development pack, so read its
            // manifest in the development context when the reserved value refuses it.
            PackManifest restored;
            var previousManifest = Path.Combine(previous, "pack.json");
            try
            {
                restored = PackStorage.ReadManifest(previousManifest);
            }
            catch (InvalidDataException error) when (error.Message.StartsWith(
                PackCheck.ReservedEngineVersionCode + ":", StringComparison.Ordinal))
            {
                restored = PackStorage.ReadManifest(previousManifest, LocalModStudioDevelopment.Development);
            }
            GameCatalog.RequirePackTarget(restored.GameId, GameId);
            if (restored.Id != pack.Id) throw new InvalidDataException("Rollback identity mismatch.");
            bool restoredIsReserved = PackCheck.IsReservedEngineVersion(restored.MinEngineVersion);
            // Keep the previous directory until it has been activated; a failed move restores it.
            var swap = PackStorage.Resolve(_modsRoot, ".staging-" + Guid.NewGuid().ToString("N"));
            var transaction = LocalStudioDevelopment.Transaction.Begin(_modsRoot, "rollback", pack.Id, swap);
            bool receiptsSwapped = false;
            try
            {
                PackStorage.FaultStep("rollback-swap-out");
                Directory.Move(target, swap);
                PackStorage.TransactionBoundary("rollback-active-held");
                // Both versions stay on disk after a rollback, so each keeps its own receipt.
                // A release has none, and the exchange leaves its slot empty.
                PackStorage.FaultStep("rollback-receipt-swap");
                if (transaction is not null)
                {
                    LocalStudioDevelopment.SwapReceiptsForRollback(_modsRoot, pack.Id);
                    receiptsSwapped = true;
                }
                else LocalStudioDevelopment.TryCleanup(() => LocalStudioDevelopment.DeleteAll(_modsRoot, pack.Id));
                PackStorage.FaultStep("rollback-swap-in");
                Directory.Move(previous, target);
                PackStorage.TransactionBoundary("rollback-previous-activated");
                try
                {
                    // Check while both moves can still be undone.
                    if (restoredIsReserved)
                        LocalStudioDevelopment.RequireAdmitted(_modsRoot, target, pack.Id);
                    UpdateInstalledVisuals(restored, replacing: true);
                }
                catch
                {
                    Directory.Move(target, previous);
                    throw;
                }
                if (transaction is not null) transaction.Commit(_modsRoot);
            }
            catch
            {
                if (transaction is not null)
                {
                    if (!transaction.Committed) transaction.Abort(_modsRoot);
                    throw;
                }
                if (Directory.Exists(swap)) Directory.Move(swap, target);
                if (receiptsSwapped)
                    LocalStudioDevelopment.SwapReceiptsForRollback(_modsRoot, pack.Id);
                throw;
            }
            PackStorage.FaultStep("rollback-finish");
            Directory.Move(swap, previous);
            PackStorage.TransactionBoundary("rollback-held-retained");
            if (transaction is not null) LocalStudioDevelopment.Transaction.Complete(_modsRoot, transaction);
            restored.DirectoryPath = target;
            restored.IsEnabled = pack.IsEnabled;
            restored.Priority = pack.Priority;
            restored.IsLocalStudioDevelopment = restoredIsReserved;
            _packs[_packs.IndexOf(pack)] = restored;
            RefreshVisualsSelection();
            _ = RefreshContentReportAsync();
        }

        /// <summary>Move a discovered pack by an index offset and renumber display priorities.</summary>
        public void MovePriority(PackManifest pack, int direction)
        {
            RequireLibrary();
            if (!_packs.Contains(pack)) return;
            if (GameId != GameCatalog.Mw3)
            {
                var oldIndex = _packs.IndexOf(pack);
                var newIndex = oldIndex + direction;
                if (newIndex < 0 || newIndex >= _packs.Count) return;
                _packs.Move(oldIndex, newIndex);
                for (var index = 0; index < _packs.Count; index++) _packs[index].Priority = index;
                _ = RefreshContentReportAsync();
                return;
            }

            bool ApplyPriorityMove(bool writeSelection)
            {
                using var storageLock = PackStorage.Lock(_modsRoot);
                var installed = InstalledVisualPacks();
                var enabled = Visuals.Read(installed);
                // External edits take effect before interpreting a move. Keep the old collection
                // untouched until a required write succeeds, so refusals cannot half-apply it.
                var reordered = OrderVisualSlots(_packs, enabled);
                var from = reordered.IndexOf(pack);
                var to = from + direction;
                if (to < 0 || to >= reordered.Count) return true;
                var selected = enabled.ToHashSet(StringComparer.Ordinal);
                var before = reordered.Where(item => item.HasVisuals && selected.Contains(item.Id))
                    .Select(item => item.Id).ToList();
                reordered.RemoveAt(from);
                reordered.Insert(to, pack);
                var priority = reordered.Where(item =>
                    item.HasVisuals && selected.Contains(item.Id))
                    .Select(item => item.Id).ToList();
                if (!priority.SequenceEqual(before))
                {
                    if (!writeSelection) return false;
                    // Preserve slots for installed siblings absent from this UI snapshot.
                    var participating = priority.ToHashSet(StringComparer.Ordinal);
                    var replacements = new Queue<string>(priority);
                    var updated = enabled.Select(id => participating.Contains(id)
                        ? replacements.Dequeue() : id).ToList();
                    WriteVisualsSelection(installed, updated);
                }
                ApplyPackOrder(reordered);
                ReadVisualsSelection(_packs);
                return true;
            }
            // A session holds this gate for its lifetime. Acquire it only for an actual write,
            // before reacquiring storage, and read the file again after the lock transition.
            if (!ApplyPriorityMove(writeSelection: false))
            {
                using var gate = GameUpdateGate.Acquire(_dataRoot);
                ApplyPriorityMove(writeSelection: true);
            }
            _ = RefreshContentReportAsync();
        }

        /// <summary>Schema 3 activation lives in visuals.txt and the runtime's entry
        /// ticks.</summary>
        public bool IsPackActive(PackManifest pack)
        {
            if (!IsAvailable) return false;
            if (pack.SchemaVersion != 3) return pack.IsEnabled;
            return pack.VisualsEnabled || (pack.HasGameplay &&
                ReadEntryTicks(pack, new List<PackEntryWarning>()).Any(tick => tick.IsTicked));
        }

        /// <summary>Report duplicate relative paths; do not copy or merge their contents.</summary>
        public List<PackConflict> InspectConflicts()
        {
            var conflicts = new List<PackConflict>();
            if (!IsAvailable) return conflicts;
            RefreshVisualsSelection();
            var activePacks = _packs.Where(IsPackActive).ToList();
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
            return _packs.Where(p => p.SchemaVersion != 3 && p.IsEnabled)
                .Select(p => p.Id).ToList();
        }

        /// <summary>Snapshot enabled local directories without validating or composing their payloads.</summary>
        public List<string> GetActivePackDirectories()
        {
            return _packs.Where(p => p.IsEnabled).Select(p => p.DirectoryPath).ToList();
        }
    }
}
