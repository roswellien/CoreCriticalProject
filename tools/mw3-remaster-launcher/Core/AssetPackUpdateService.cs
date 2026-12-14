using System.IO;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace MW3RemasterLauncher.Core;

/// <summary>
/// Checks signed asset metadata, downloads the signed archive for an installed pack's update and
/// installs it. A manually saved archive can still be installed through the same checks.
/// </summary>
public sealed class AssetPackUpdateService : IDisposable
{
    public const string ConfigurationFile = "asset-pack-updates.json";
    private readonly string _application;
    private readonly string _dataRoot;
    private readonly string _modsRoot;
    private readonly string _game;
    private readonly OnlineUpdateConfiguration _config;
    private readonly RuntimeUpdateTrust _trust;
    private readonly OnlineUpdateDownloader _downloader;
    private readonly string _watermark;
    private VerifiedAssetPackCatalog? _catalog;

    private sealed record CatalogWatermark(long Sequence, string Sha256);
    private sealed record PackRuntime(Version? LegacyVersion, Mw3ReRuntimeContract? Bundled);

    public AssetPackUpdateService(string application, string dataRoot, PackManager manager,
        HttpMessageHandler? handler = null)
    {
        _application = application;
        _dataRoot = dataRoot;
        _modsRoot = manager.ModsRoot;
        _game = manager.GameId;
        _config = OnlineUpdateConfiguration.Read(application, ConfigurationFile);
        _trust = RuntimeUpdates.ReadTrust(application);
        _downloader = new OnlineUpdateDownloader(application, _config, dataRoot, handler: handler);
        _watermark = PackStorage.Resolve(_downloader.Store, "asset-packs/" + _config.Channel + "/watermark.json");
    }

    public static bool IsConfigured(string application) =>
        File.Exists(Path.Combine(application, ConfigurationFile));

    public async Task<IReadOnlyList<AssetPackRelease>> CheckAsync(CancellationToken cancellation = default)
    {
        _catalog = null;
        var envelope = await _downloader.FetchCatalogAsync(cancellation);
        var directory = Path.GetDirectoryName(_watermark)!;
        PackStorage.EnsureNoLinks(directory);
        Directory.CreateDirectory(directory);
        using (PackStorage.Lock(directory))
        {
            var seen = ReadWatermark();
            var verified = AssetPackUpdateCatalog.Verify(envelope, _trust, _config,
                DateTimeOffset.UtcNow, seen?.Sequence ?? 0, seen?.Sha256);
            if (seen == null || seen.Sequence != verified.Document.Sequence)
            {
                WriteWatermark(new(verified.Document.Sequence, verified.PayloadSha256));
            }
            _catalog = verified;
        }

        var runtime = ReadSelectedRuntime();
        if (runtime == null) return Array.Empty<AssetPackRelease>();
        return AssetPackUpdateCatalog.Plan(_catalog, ReadInstalled(), _game,
            runtime.LegacyVersion, OfferCapabilities(runtime));
    }

    /// <summary>
    /// Downloads the signed archive for one planned update, then installs it. Callers that show
    /// the two steps separately use <see cref="DownloadAsync"/> and
    /// <see cref="InstallDownloadedUpdate"/> instead.
    /// </summary>
    public async Task<PackManifest> DownloadAndInstallAsync(string id,
        IProgress<UpdateTransferProgress>? download = null,
        IProgress<PackInstallProgress>? install = null, CancellationToken cancellation = default)
    {
        var archive = await DownloadAsync(id, download, cancellation).ConfigureAwait(false);
        cancellation.ThrowIfCancellationRequested();
        return InstallDownloadedUpdate(id, archive, install);
    }

    /// <summary>
    /// Downloads and verifies the signed archive for one planned update and returns its path.
    /// The archive is fetched outside the game gate so a long download never blocks launching;
    /// an interrupted or cancelled download keeps its partial file and resumes next time. The
    /// size and SHA-256 are checked against the signed catalog before the path is returned.
    /// </summary>
    public async Task<string> DownloadAsync(string id,
        IProgress<UpdateTransferProgress>? download = null, CancellationToken cancellation = default)
    {
        var catalog = _catalog ?? throw new InvalidOperationException("Check for asset pack updates first.");
        RequireFreshCatalog(catalog);
        // Check applicability before a multi-GB transfer; InstallDownloaded checks it again under
        // the game gate, because the installed packs or runtime may change during the download.
        var runtime = ReadSelectedRuntime()
            ?? throw new InvalidDataException("The selected runtime does not support managed asset pack updates.");
        var release = PlannedRelease(catalog, runtime, id);

        // The cache folder is already keyed by the archive SHA-256. Re-signing the catalog bumps
        // its sequence, so a fixed sequence keeps a multi-GB partial download resumable across
        // catalog refreshes instead of starting over.
        const long ContentAddressedSequence = 1;
        // The downloader reports every 80 KB chunk, which is tens of thousands of reports for a
        // pack; pass on at most a few per second plus every phase change.
        var throttled = download == null ? null : new ThrottledTransferProgress(download);
        return await _downloader.DownloadAsync(id, ContentAddressedSequence, release.Archive,
            throttled, cancellation, AssetPackUpdateCatalog.MaximumArchiveBytes).ConfigureAwait(false);
    }

    /// <summary>
    /// Installs an archive returned by <see cref="DownloadAsync"/>, then deletes it from the
    /// download cache. Installing is not cancellable: PackStorage.Install stages and swaps
    /// atomically, and stopping halfway would only waste the verified download.
    /// </summary>
    public PackManifest InstallDownloadedUpdate(string id, string archive,
        IProgress<PackInstallProgress>? install = null)
    {
        var manifest = InstallDownloaded(id, archive, install);
        DeleteCachedArchive(archive);
        return manifest;
    }

    private sealed class ThrottledTransferProgress(IProgress<UpdateTransferProgress> inner)
        : IProgress<UpdateTransferProgress>
    {
        private readonly System.Diagnostics.Stopwatch _clock = System.Diagnostics.Stopwatch.StartNew();
        private string? _lastPhase;
        private long _lastReportMilliseconds = long.MinValue / 2;

        public void Report(UpdateTransferProgress value)
        {
            var now = _clock.ElapsedMilliseconds;
            var phaseChanged = value.Phase != _lastPhase;
            if (!phaseChanged && now - _lastReportMilliseconds < 200) return;
            _lastPhase = value.Phase;
            _lastReportMilliseconds = now;
            inner.Report(value);
        }
    }

    /// <summary>
    /// Removes a downloaded archive once it is installed. Pack archives are several gigabytes, and
    /// the installed copy plus its rollback already hold everything needed.
    /// </summary>
    private static void DeleteCachedArchive(string archive)
    {
        try
        {
            File.Delete(archive);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            // A leftover cache file only costs disk space; the install already succeeded.
            System.Diagnostics.Trace.TraceWarning(
                "Could not remove downloaded asset pack: " + error.Message);
        }
    }

    public PackManifest InstallDownloaded(string id, string archive,
        IProgress<PackInstallProgress>? progress = null)
    {
        var catalog = _catalog ?? throw new InvalidOperationException("Check for asset pack updates first.");
        RequireFreshCatalog(catalog);

        using var gameGate = GameUpdateGate.Acquire(_dataRoot);
        var runtime = ReadSelectedRuntime()
            ?? throw new InvalidDataException("The selected runtime does not support managed asset pack updates.");
        var release = PlannedRelease(catalog, runtime, id);
        using (PackStorage.Lock(Path.GetDirectoryName(_watermark)!))
        {
            var latest = ReadWatermark();
            if (latest == null || latest.Sequence != catalog.Document.Sequence ||
                latest.Sha256 != catalog.PayloadSha256)
            {
                throw new InvalidDataException("The asset pack catalog changed. Check for updates again.");
            }
            var native = runtime.Bundled is { } bundled
                ? PackStorageProfile(bundled) : ReadLegacyPackStorageProfile();
            return PackStorage.Install(_modsRoot, archive, _game, progress,
                new(release.Id, release.Version, release.InstalledManifestSha256s, release.Archive, native));
        }
    }

    private static void RequireFreshCatalog(VerifiedAssetPackCatalog catalog)
    {
        if (catalog.Document.ExpiresUtc <= DateTimeOffset.UtcNow)
        {
            throw new InvalidDataException("The asset pack catalog expired. Check for updates again.");
        }
    }

    private AssetPackRelease PlannedRelease(VerifiedAssetPackCatalog catalog, PackRuntime runtime,
        string id) =>
        AssetPackUpdateCatalog.Plan(catalog, ReadInstalled(), _game,
            runtime.LegacyVersion, OfferCapabilities(runtime))
            .SingleOrDefault(item => item.Id == id)
        ?? throw new InvalidDataException("This asset pack update is no longer applicable.");

    // The bundled path of Plan compares capabilities only, so the launcher adds its own
    // capabilities (such as the store pack container) to the runtime's. The legacy path
    // stays null and keeps using the runtime version.
    private static IReadOnlyDictionary<string, IReadOnlyList<int>>? OfferCapabilities(
        PackRuntime runtime) =>
        runtime.Bundled is { } bundled
            ? AssetPackUpdateCatalog.WithLauncherCapabilities(bundled.Capabilities)
            : null;

    private PackRuntime? ReadSelectedRuntime()
    {
        if (NativeGameRunner.UsesBundledMw3Re(_application))
        {
            var root = new NativeGameRunner(_application, _dataRoot).FindRuntimeRoot();
            return root == null ? null : new(null, Mw3ReRuntimeContract.ReadStructure(root));
        }

        var version = OnlineUpdateService.InstalledRuntimeVersion(_application, _dataRoot);
        return Version.TryParse(version, out var numeric) && numeric.Build >= 0 ? new(numeric, null) : null;
    }

    private JsonObject ReadLegacyPackStorageProfile()
    {
        var root = RuntimeUpdates.SelectedRoot(_application, _dataRoot) ?? Path.Combine(_application, "Runtime");
        var profile = PackStorage.Resolve(root, "profile.json");
        return JsonNode.Parse(LauncherUpdates.ReadMetadata(profile))?["native"] as JsonObject
            ?? throw new InvalidDataException("The selected runtime does not advertise asset pack support.");
    }

    private static JsonObject PackStorageProfile(Mw3ReRuntimeContract bundled)
    {
        // Keep the archive compatibility check identical for both engines.
        JsonArray Formats(string name) => bundled.Capabilities.TryGetValue(name, out var versions)
            ? new JsonArray(versions.Select(version => (JsonNode?)JsonValue.Create(version)).ToArray())
            : new JsonArray();
        return new JsonObject
        {
            ["content_capabilities"] = JsonSerializer.SerializeToNode(bundled.Capabilities),
            ["mesh_payload_versions"] = Formats("mesh-payload"),
            ["normal_map_formats"] = Formats("normal-map")
        };
    }

    private List<InstalledAssetPack> ReadInstalled()
    {
        var snapshot = new List<InstalledAssetPack>();
        using var storageLock = PackStorage.Lock(_modsRoot);
        foreach (var directory in Directory.EnumerateDirectories(_modsRoot))
        {
            var id = Path.GetFileName(directory);
            if (id.StartsWith('.')) continue;
            try
            {
                var path = PackStorage.Resolve(_modsRoot, PackStorage.ValidateId(id) + "/pack.json");
                var manifest = PackStorage.ReadManifest(path);
                if (manifest.Id == id && manifest.GameId == _game && manifest.SchemaVersion == 2)
                {
                    using var stream = File.OpenRead(path);
                    var hash = Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
                    snapshot.Add(new(manifest.Id, manifest.GameId, manifest.Version, hash));
                }
            }
            catch (Exception error) when (error is IOException or InvalidDataException or JsonException or UnauthorizedAccessException)
            {
                // Manual packs with missing or invalid metadata are ineligible.
            }
        }
        return snapshot;
    }

    private CatalogWatermark? ReadWatermark()
    {
        PackStorage.EnsureNoLinks(_watermark);
        if (!File.Exists(_watermark)) return null;
        if (new FileInfo(_watermark).Length > 4096) throw new InvalidDataException("Invalid asset catalog history.");
        var value = JsonSerializer.Deserialize<CatalogWatermark>(File.ReadAllBytes(_watermark), RuntimeUpdates.Json);
        if (value == null || value.Sequence < 1 || value.Sha256 == null ||
            value.Sha256.Length != 64 || !value.Sha256.All(Uri.IsHexDigit))
        {
            throw new InvalidDataException("Invalid asset catalog history.");
        }
        return value;
    }

    private void WriteWatermark(CatalogWatermark value)
    {
        var temp = _watermark + "." + Guid.NewGuid().ToString("N");
        try
        {
            using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                JsonSerializer.Serialize(stream, value, RuntimeUpdates.Json);
                stream.Flush(flushToDisk: true);
            }
            File.Move(temp, _watermark, overwrite: true);
        }
        finally
        {
            if (File.Exists(temp)) File.Delete(temp);
        }
    }

    public void Dispose() => _downloader.Dispose();
}
