using System.Diagnostics;
using System.IO;
using System.Net.Http;
using System.Text.Json;

namespace MW3RemasterLauncher.Core;

public sealed record PendingOnlineUpdates(int SchemaVersion, string Application, string Channel,
    string CatalogEnvelope, string[] Products, string? LauncherJob);

/// <summary>Coordinates discovery/downloads and separate launcher/runtime transactions, including restart continuation.</summary>
public sealed class OnlineUpdateService : IDisposable
{
    private sealed record CatalogWatermark(long Sequence, string Hash);
    private readonly string _application;
    private readonly string _game;
    private readonly string _dataRoot;
    private readonly OnlineUpdateConfiguration _config;
    private readonly OnlineUpdateConfiguration _activeConfig;
    private readonly bool _isMw3Re;
    private readonly bool _usesMw3ReFeed;
    private readonly RuntimeUpdateTrust _trust;
    private readonly OnlineUpdateDownloader _downloader;
    private readonly string _workflow;
    public VerifiedReleaseCatalog? Catalog { get; private set; }
    public IReadOnlyList<PlannedOnlineUpdate> Available { get; private set; } = Array.Empty<PlannedOnlineUpdate>();
    public string Channel => _config.Channel;
    public string ActiveCatalogUrl => _activeConfig.CatalogUrl;
    public string PendingFile => Path.Combine(_workflow, "pending.json");

    public OnlineUpdateService(string application, string game, string? dataRoot = null,
        HttpMessageHandler? handler = null)
    {
        _application = Path.TrimEndingDirectorySeparator(Path.GetFullPath(application));
        _game = game;
        _dataRoot = dataRoot ?? LauncherPaths.DataRoot;
        _config = OnlineUpdateConfiguration.Read(_application);
        _isMw3Re = NativeGameRunner.UsesBundledMw3Re(_application);
        _usesMw3ReFeed = _isMw3Re && _config.Mw3ReCatalogUrl != null &&
            Mw3ReUpdateLayout.CanUseRuntimeUpdates(_application);
        _activeConfig = _usesMw3ReFeed ? _config with { CatalogUrl = _config.Mw3ReCatalogUrl! } : _config;
        _trust = RuntimeUpdates.ReadTrust(_application);
        _downloader = new(_application, _activeConfig, _dataRoot, handler: handler);
        _workflow = Path.Combine(_downloader.Store, _config.Channel);
        PackStorage.EnsureNoLinks(_workflow);
        Directory.CreateDirectory(_workflow);
        ReconcileCompletedLauncherUpdate();
    }

    /// <summary>Runs local restart cleanup independently of automatic network checks.</summary>
    public static Task ReconcileAtStartupAsync(string application, string game,
        string? dataRoot = null) => Task.Run(() =>
    {
        try
        {
            if (!File.Exists(Path.Combine(application, "online-updates.json")))
            {
                return;
            }
            using var service = new OnlineUpdateService(application, game, dataRoot);
        }
        catch (Exception error) when
            (error is not (OutOfMemoryException or StackOverflowException or
                AccessViolationException))
        {
            Trace.TraceWarning("Startup update reconciliation: " + error);
        }
    });

    private void ReconcileCompletedLauncherUpdate()
    {
        try
        {
            if (!HasPending)
            {
                return;
            }
            using var operation = Lock();
            if (!HasPending)
            {
                return;
            }
            var pending = Pending();
            ReconcileLauncherProduct(pending, requireCompletionProof: false);
        }
        catch (Exception error) when
            (error is not (OutOfMemoryException or StackOverflowException or
                AccessViolationException))
        {
            // Reconciliation is best-effort; retain the saved plan for retry or repair.
            Trace.TraceWarning("Launcher update reconciliation: " + error);
        }
    }

    // Caller owns the workflow lock. Both restart cleanup and installation require this proof.
    private PendingOnlineUpdates? ReconcileLauncherProduct(PendingOnlineUpdates pending,
        bool requireCompletionProof)
    {
        if (!pending.Products.Contains(GameCatalog.LauncherId))
        {
            return pending;
        }
        var envelope = Convert.FromBase64String(pending.CatalogEnvelope);
        var verified = ReleaseCatalog.VerifyForReconciliation(envelope, _trust, _config);
        var release = verified.Document.Releases.SingleOrDefault(
            item => item.ProductId == GameCatalog.LauncherId)
            ?? throw new InvalidDataException("The saved catalog has no launcher release.");
        var currentVersion = typeof(OnlineUpdateService).Assembly.GetName().Version;
        var numericVersionValid = Version.TryParse(release.NumericVersion, out var releaseVersion);
        if (currentVersion == null || !numericVersionValid)
        {
            throw new InvalidDataException("The launcher version could not be verified.");
        }
        var launcherAlreadyCurrent = currentVersion >= releaseVersion;
        if (!launcherAlreadyCurrent)
        {
            return pending;
        }
        var updates = new LauncherUpdates(_application, _trust, _dataRoot);
        var sequenceInstalled = updates.InstalledSequence >= release.Sequence;
        var hasHelperJob = !string.IsNullOrWhiteSpace(pending.LauncherJob);
        if (!sequenceInstalled || !hasHelperJob)
        {
            if (requireCompletionProof)
            {
                throw new InvalidDataException(
                    "The launcher update has no verified completion proof. " +
                    "After repairing with the signed installer, use " +
                    "Discard saved launcher update to cancel the stale attempt.");
            }
            return pending;
        }
        VerifyHelperResult(pending.LauncherJob!, release);
        return RemoveLauncherProduct(pending);
    }

    // Preserve all other products and evidence when removing a selection.
    private PendingOnlineUpdates? RemoveLauncherProduct(PendingOnlineUpdates pending)
    {
        var remaining = pending.Products.Where(product => product != GameCatalog.LauncherId)
            .ToArray();
        if (remaining.Length == 0)
        {
            File.Delete(PendingFile);
            return null;
        }
        var updated = pending with { Products = remaining, LauncherJob = null };
        Write(PendingFile, updated);
        return updated;
    }

    /// <summary>Checks whether the running launcher already satisfies the signed saved update.</summary>
    public bool CanDiscardLauncherUpdate()
    {
        try
        {
            if (!HasPending)
            {
                return false;
            }
            ReadDiscardableLauncherUpdate();
            return true;
        }
        catch (Exception error) when
            (error is not (OutOfMemoryException or StackOverflowException or
                AccessViolationException))
        {
            return false;
        }
    }

    private PendingOnlineUpdates ReadDiscardableLauncherUpdate()
    {
        var pending = Pending();
        if (!pending.Products.Contains(GameCatalog.LauncherId))
        {
            throw new InvalidDataException("The saved plan has no launcher update to discard.");
        }
        var envelope = Convert.FromBase64String(pending.CatalogEnvelope);
        var verified = ReleaseCatalog.VerifyForReconciliation(envelope, _trust, _config);
        var release = verified.Document.Releases.SingleOrDefault(
            item => item.ProductId == GameCatalog.LauncherId)
            ?? throw new InvalidDataException("The saved catalog has no launcher release.");
        var currentVersion = typeof(OnlineUpdateService).Assembly.GetName().Version;
        var numericVersionValid = Version.TryParse(release.NumericVersion, out var releaseVersion);
        if (currentVersion == null || !numericVersionValid)
        {
            throw new InvalidDataException("The launcher version could not be verified.");
        }
        if (currentVersion < releaseVersion)
        {
            throw new InvalidDataException(
                "The running launcher still needs the saved update. " +
                "Repair with the signed installer before discarding it.");
        }
        return pending;
    }

    /// <summary>Cancels a repaired launcher's saved selection without recording update success.</summary>
    public bool DiscardPendingLauncherUpdate()
    {
        using var operation = Lock();
        if (!HasPending)
        {
            return false;
        }
        var pending = ReadDiscardableLauncherUpdate();
        RemoveLauncherProduct(pending);
        return true;
    }

    // FileShare.None fails immediately on contention; there is no workflow-lock wait or retry.
    private FileStream Lock() => new(Path.Combine(_workflow, ".workflow-lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
    private static T Read<T>(string path)
    {
        PackStorage.EnsureNoLinks(path);
        if (new FileInfo(path).Length > 3 * 1024 * 1024) throw new InvalidDataException("Saved update state is too large.");
        return JsonSerializer.Deserialize<T>(File.ReadAllBytes(path), RuntimeUpdates.Json) ?? throw new InvalidDataException("Empty saved update state.");
    }
    private static void Write<T>(string path, T value)
    {
        PackStorage.EnsureNoLinks(path);
        var temporary = path + "." + Guid.NewGuid().ToString("N");
        using (var output = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        { JsonSerializer.Serialize(output, value, RuntimeUpdates.Json); output.Flush(true); }
        File.Move(temporary, path, true);
    }

    public static string InstalledRuntimeVersion(string application, string? dataRoot = null, bool bundled = false)
    {
        if (NativeGameRunner.UsesBundledMw3Re(application))
        {
            if (bundled)
            {
                var bundledRuntime = Mw3ReUpdateLayout.TryReadBundled(application);
                return bundledRuntime == null
                    ? "MW3-RE missing (repair the installation)"
                    : bundledRuntime.Version?.ToString()
                        ?? "MW3-RE (bundled; full installer required for updates)";
            }
            var resolved = Mw3ReUpdateLayout.ResolveRuntime(application, dataRoot, gateHeld: false, allowRetire: false);
            return resolved == null
                ? "MW3-RE missing (repair the installation)"
                : resolved.Version?.ToString()
                    ?? "MW3-RE (bundled; full installer required for updates)";
        }

        var root = bundled ? Path.Combine(application, "Runtime") :
            RuntimeUpdates.SelectedRoot(application, dataRoot) ?? Path.Combine(application, "Runtime");
        var path = Path.Combine(root, "runtime.json");
        if (!File.Exists(path)) return "not installed";
        using var doc = JsonDocument.Parse(LauncherUpdates.ReadMetadata(path));
        return doc.RootElement.TryGetProperty("version", out var version) ? version.GetString() ?? "unknown" : "unknown";
    }

    private IReadOnlyList<InstalledUpdateProduct> Installed()
    {
        var launcher = new LauncherUpdates(_application, _trust, _dataRoot);
        var products = new List<InstalledUpdateProduct> { new(GameCatalog.LauncherId,
            typeof(OnlineUpdateService).Assembly.GetName().Version!.ToString(3), launcher.InstalledSequence) };
        if (!GameValidator.Validate(_game).IsValid) return products;
        if (_isMw3Re)
        {
            if (!_usesMw3ReFeed) return products;
            var reRuntime = InstalledRuntimeVersion(_application, _dataRoot);
            if (!Mw3ReUpdateLayout.TryParseStrictVersion(reRuntime, out _)) return products;
            products.Add(new(GameCatalog.Mw3, reRuntime,
                new RuntimeUpdates(_application, _trust, _dataRoot).State().HighestSequence,
                Mw3ReUpdateLayout.PreparationContract));
            return products;
        }
        var runtime = InstalledRuntimeVersion(_application, _dataRoot);
        if (runtime == "not installed") runtime = "0.0.0";
        products.Add(new(GameCatalog.Mw3, runtime,
            new RuntimeUpdates(_application, _trust, _dataRoot).State().HighestSequence,
            "mw3-local-runtime-v1"));
        return products;
    }

    public async Task CheckAsync(CancellationToken cancellation = default)
    {
        using var operation = Lock();
        await CheckCoreAsync(cancellation);
    }

    private async Task CheckCoreAsync(CancellationToken cancellation)
    {
        Catalog = null; Available = Array.Empty<PlannedOnlineUpdate>();
        var path = Path.Combine(_workflow, "catalog-watermark.json");
        var watermark = File.Exists(path) ? Read<CatalogWatermark>(path) : new(0, "");
        var envelope = await _downloader.FetchCatalogAsync(cancellation);
        var catalog = ReleaseCatalog.Verify(envelope, _trust, _activeConfig, DateTimeOffset.UtcNow, watermark.Sequence, watermark.Hash);
        var plan = OnlineUpdatePlanner.Plan(catalog, typeof(OnlineUpdateService).Assembly.GetName().Version!, Installed());
        Write(path, new CatalogWatermark(catalog.Document.Sequence, catalog.PayloadSha256));
        Catalog = catalog; Available = plan;
    }

    public bool HasPending => File.Exists(PendingFile);

    private PendingOnlineUpdates Pending()
    {
        var plan = Read<PendingOnlineUpdates>(PendingFile);
        if (plan.SchemaVersion != 1 || plan.Application != _application || plan.Channel != _config.Channel ||
            plan.Products == null || plan.Products.Length is < 1 or > 6 || plan.Products.Distinct().Count() != plan.Products.Length)
            throw new InvalidDataException("Saved update plan belongs to a different installation or channel.");
        return plan;
    }

    private void ClearStaleRuntimeProduct(PendingOnlineUpdates plan)
    {
        var remaining = plan.Products.Where(product => product != GameCatalog.Mw3).ToArray();
        if (remaining.Length == 0) File.Delete(PendingFile);
        else Write(PendingFile, plan with { Products = remaining });
    }

    private OnlineRelease[] RevalidatePending(PendingOnlineUpdates plan)
    {
        if (Catalog == null) throw new InvalidOperationException("Check for updates before continuing.");
        var saved = ReleaseCatalog.Verify(Convert.FromBase64String(plan.CatalogEnvelope), _trust, _activeConfig, DateTimeOffset.UtcNow);
        var releases = new List<OnlineRelease>();
        foreach (var product in plan.Products.OrderBy(p => p == GameCatalog.LauncherId ? 0 : 1))
        {
            var old = saved.Document.Releases.SingleOrDefault(r => r.ProductId == product);
            var current = Catalog.Document.Releases.SingleOrDefault(r => r.ProductId == product);
            if (product == GameCatalog.LauncherId)
            {
                if (old == null || current == null || current.Contract != old.Contract ||
                    current.Version != old.Version || current.Sequence != old.Sequence ||
                    current.Metadata != old.Metadata || current.Payload != old.Payload)
                    throw new InvalidDataException("This saved update is no longer the promoted release. Check for updates and select the current release.");
                releases.Add(current);
                continue;
            }
            var expectedContract = ReleaseCatalog.RuntimeContractFor(_isMw3Re);
            var runningLauncher = typeof(OnlineUpdateService).Assembly.GetName().Version!;
            var plannedLauncher = releases.SingleOrDefault(r => r.ProductId == GameCatalog.LauncherId);
            var effectiveLauncher = plannedLauncher != null && Version.Parse(plannedLauncher.NumericVersion) > runningLauncher
                ? Version.Parse(plannedLauncher.NumericVersion) : runningLauncher;
            var matchesFeed = (!_isMw3Re || _usesMw3ReFeed) && old != null && current != null &&
                old.Contract == expectedContract && current.Contract == expectedContract &&
                current.Sequence == old.Sequence && current.Version == old.Version &&
                current.NumericVersion == old.NumericVersion &&
                current.MinimumLauncherVersion == old.MinimumLauncherVersion &&
                current.Metadata == old.Metadata && current.Payload == old.Payload &&
                OnlineUpdatePlanner.RequiredLauncherVersion(current) <= effectiveLauncher;
            if (!matchesFeed)
            {
                ClearStaleRuntimeProduct(plan);
                throw new InvalidDataException("The saved runtime update no longer matches the current update feed or engine and was cleared. Check for updates to select a current release.");
            }
            releases.Add(current!);
        }
        return releases.ToArray();
    }

    public async Task DownloadAsync(string[]? products, IProgress<UpdateTransferProgress>? progress, CancellationToken cancellation)
    {
        using var operation = Lock();
        await CheckCoreAsync(cancellation);
        PendingOnlineUpdates pending;
        if (products == null) pending = Pending();
        else
        {
            if (products.Length == 0 || products.Distinct().Count() != products.Length ||
                products.Any(id => !Available.Any(p => p.Release.ProductId == id && p.BlockedReason == null)))
                throw new InvalidDataException("Select an available compatible update first.");
            // Include a required launcher transaction if the user selected its dependent runtime.
            var selected = Available.Where(p => products.Contains(p.Release.ProductId)).ToList();
            if (selected.Any(p => OnlineUpdatePlanner.RequiredLauncherVersion(p.Release) > typeof(OnlineUpdateService).Assembly.GetName().Version))
            {
                var launcher = Available.SingleOrDefault(p => p.Release.ProductId == GameCatalog.LauncherId && p.BlockedReason == null)
                    ?? throw new InvalidDataException("Install the current full launcher installer first.");
                if (!selected.Contains(launcher)) selected.Insert(0, launcher);
            }
            pending = new(1, _application, Channel, Convert.ToBase64String(Catalog!.Envelope), selected.Select(p => p.Release.ProductId).ToArray(), null);
            Write(PendingFile, pending);
        }
        foreach (var release in RevalidatePending(pending))
        {
            await _downloader.DownloadAsync(release.ProductId, release.Sequence, release.Metadata, progress, cancellation);
            await _downloader.DownloadAsync(release.ProductId, release.Sequence, release.Payload, progress, cancellation);
        }
    }

    /// <returns>True only when a launcher helper started and the calling launcher must close.</returns>
    public async Task<bool> InstallAsync(IProgress<string>? progress, CancellationToken cancellation)
    {
        using var operation = Lock();
        cancellation.ThrowIfCancellationRequested();
        // Completed local work needs no network or live catalog TTL. An already-current
        // launcher without the same signed proof used at startup must never be skipped.
        var pending = ReconcileLauncherProduct(Pending(), requireCompletionProof: true);
        if (pending == null)
        {
            progress?.Report("The launcher update is already complete.");
            return false;
        }
        await CheckCoreAsync(cancellation); // An offline/stale check cannot advance an interrupted transaction.
        var releases = RevalidatePending(pending);
        foreach (var release in releases)
        {
            if (release.ProductId != GameCatalog.LauncherId)
            {
                var runtimeState = new RuntimeUpdates(_application, _trust, _dataRoot).State();
                if (runtimeState.Active == release.Version && runtimeState.HighestSequence >= release.Sequence) continue;
            }
            // Cache hits are fully rehashed; missing artifacts can finish downloading before taking any install gate.
            var metadata = await _downloader.DownloadAsync(release.ProductId, release.Sequence, release.Metadata, cancellation: cancellation);
            var payload = await _downloader.DownloadAsync(release.ProductId, release.Sequence, release.Payload, cancellation: cancellation);
            if (release.ProductId == GameCatalog.LauncherId)
            {
                progress?.Report("Verifying launcher installer and preparing restart…");
                var updates = new LauncherUpdates(_application, _trust, _dataRoot);
                var candidate = ReleaseCatalog.VerifyLauncherPackage(release, LauncherUpdates.ReadMetadata(metadata), updates);
                var job = updates.Stage(candidate, payload);
                Write(PendingFile, pending with { LauncherJob = job });
                LauncherUpdates.StartHelper(job);
                return true;
            }
            else
            {
                LauncherUpdates.RequireGamesClosed();
                var updates = new RuntimeUpdates(_application, _trust, _dataRoot);
                var candidate = ReleaseCatalog.VerifyRuntimePackage(release, LauncherUpdates.ReadMetadata(metadata), updates);
                await updates.PrepareAsync(candidate, _game, payload, progress, cancellation);
            }
        }
        File.Delete(PendingFile);
        progress?.Report("Updates complete. Your selected runtime is ready to play.");
        return false;
    }

    private void VerifyHelperResult(string job, OnlineRelease release)
    {
        var store = new LauncherUpdates(_application, _trust, _dataRoot).Store;
        var stage = Path.GetDirectoryName(Path.GetFullPath(job))!;
        if (Path.GetDirectoryName(stage) != store || Path.GetFileName(job) != "job.json")
            throw new InvalidDataException("Saved launcher result is outside the owned update store.");
        var result = Path.Combine(stage, "result.txt");
        PackStorage.EnsureNoLinks(result);
        if (!File.Exists(result) || new FileInfo(result).Length > 4096 ||
            File.ReadAllText(result) != "Core Critical updated to " + release.NumericVersion)
            throw new InvalidDataException(
                "The launcher helper did not confirm a successful update. " +
                "Repair using the signed installer, then use Discard saved launcher update " +
                "to cancel the stale attempt.");
        ReleaseCatalog.VerifyArtifact(Path.Combine(stage, "update.ccupdate"), release.Metadata);
    }

    public void Dispose() => _downloader.Dispose();
}
