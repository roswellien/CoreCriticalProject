using System.Diagnostics;
using System.IO;
using System.Security.Cryptography;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>The admitted install transaction; implementations must finish even if the UI cancels.</summary>
public interface IStudioPackInstaller
{
    void Refresh(List<string> activePacks);
    IReadOnlyList<string> ActiveDirectories { get; }
    Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress);

    /// <summary>
    /// Installs a checked export. A non-null development request installs a local Mod Studio
    /// development pack through the launcher's receipt transaction; null installs ordinarily.
    /// The default keeps simple installers working: they never take the development path.
    /// </summary>
    Task<PackManifest> InstallAsync(ExportRun export, LocalStudioDevelopmentRequest? development,
        IProgress<PackInstallProgress>? progress) =>
        development is null
            ? InstallAsync(export.Archive, progress)
            : throw new InvalidDataException(
                "This installer cannot install a local Mod Studio development pack.");
}

public sealed record StudioLaunch(Process Process, Task<int>? SessionCompletion);

public sealed record InstallAndTestResult(PackManifest InstalledPack, bool Launched,
    bool Cancelled, string Message, string? LaunchFailure, Task? SessionObservation)
{
    public IReadOnlyList<PackEntryWarning> Warnings => InstalledPack.DefaultTickWarnings;
}

/// <summary>
/// Admits a checked export before creating launcher storage, then installs and starts Instant Action.
/// Settings stay detached. Once started, session observation owns the process independently of UI cancellation.
/// </summary>
public sealed class InstallAndTest
{
    private readonly string dataRoot;
    private readonly BridgeClient bridge;
    private readonly Func<LauncherInputs> loadInputs;
    private readonly Func<IReadOnlyList<int>> runningGames;
    private readonly Func<string, string, IStudioPackInstaller> createInstaller;
    private readonly Func<LauncherSettings, IReadOnlyList<string>, Action<string>?,
        IReadOnlyList<string>, StudioLaunch> launch;
    private readonly Func<Process, Task<int>> waitForCompletion;

    public InstallAndTest(ModStudioLayout layout, string dataRoot, BridgeClient bridge,
        Func<LauncherInputs>? loadInputs = null,
        Func<IReadOnlyList<int>>? runningGames = null,
        Func<string, string, IStudioPackInstaller>? createInstaller = null,
        Func<LauncherSettings, IReadOnlyList<string>, Action<string>?, IReadOnlyList<string>, StudioLaunch>? launch = null,
        Func<Process, Task<int>>? waitForCompletion = null)
    {
        PackLibrary.RequireOrdinaryPath(dataRoot);
        if (!Path.IsPathFullyQualified(dataRoot))
            throw new ArgumentException("The launcher data root must be an absolute path.", nameof(dataRoot));
        this.dataRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(dataRoot));
        PackLibrary.RequireOrdinaryPath(this.dataRoot);
        this.bridge = bridge;
        this.loadInputs = loadInputs ?? (() => LauncherSettingsSnapshot.Resolve(layout, this.dataRoot));
        this.runningGames = runningGames ?? (() => NativeGameRunner.RunningGamesOrNone(this.dataRoot, null));
        this.createInstaller = createInstaller ?? ((data, library) =>
            new LauncherPackInstaller(new PackManager(data, packLibraryRoot: library)));
        this.launch = launch ?? ((settings, directories, log, arguments) =>
        {
            var runner = new NativeGameRunner(layout.InstallRoot, this.dataRoot);
            var process = runner.Launch(settings, directories, log, extraArguments: arguments);
            return new StudioLaunch(process, runner.LastSessionCompletion);
        });
        this.waitForCompletion = waitForCompletion ?? GameRunner.WaitForCompletionAsync;
    }

    public async Task<InstallAndTestResult> InstallAsync(ExportRun export,
        IProgress<PackInstallProgress>? progress = null, Action<string>? log = null,
        CancellationToken cancellation = default)
    {
        cancellation.ThrowIfCancellationRequested();
        var inputs = loadInputs();
        var settings = inputs.Settings;
        var library = PackLibrary.Resolve(settings, dataRoot);
        if (!library.IsAvailable)
            throw new IOException("The pack folder is not available. Choose a folder on the MODS & PACKS tab.");
        RequireWritableRootOutsideStock(dataRoot, inputs.StockRoot);
        RequireWritableRootOutsideStock(PackLibrary.ModsRoot(library.Root, GameCatalog.Mw3), inputs.StockRoot);
        if (!string.IsNullOrWhiteSpace(settings.ModularContentProfile))
            throw new InvalidOperationException(NativeGameRunner.ModularExtraArgumentsRefusal);
        RequireGameClosed();
        RequireCheckedBytes(export);
        var developmentBuild = export.LocalModStudioDevelopment ? export.RequireDevelopment(inputs) : null;
        if (developmentBuild is not null)
            await bridge.CheckDevelopmentPackAsync(export.Archive, inputs, developmentBuild, cancellation);
        else
            await bridge.CheckPackAsync(export.Archive, inputs.RuntimeExecutable, inputs.StockRoot, cancellation);
        // Keep the bytes stable from the final hash check through the installer read.
        using var archiveGuard = new FileStream(export.Archive, FileMode.Open, FileAccess.Read, FileShare.Read);
        RequireCheckedBytes(export);
        cancellation.ThrowIfCancellationRequested();
        // A local Mod Studio development export carries its evidence into the launcher's
        // receipt transaction; the archive digest is re-verified against the checked bytes.
        developmentBuild?.RequireCurrent(inputs, export);
        var development = developmentBuild is not null ? BuildDevelopmentRequest(export, inputs) : null;

        // Both construction and Refresh create coordination/storage files. They belong strictly
        // after the read-only guards and final cancellation check.
        var installer = createInstaller(dataRoot, library.Root);
        var activePacks = (settings.ActivePacks ?? new()).Where(id => !string.IsNullOrWhiteSpace(id))
            .Distinct(StringComparer.Ordinal).ToList();
        installer.Refresh(new List<string>(activePacks));
        var activeDirectories = installer.ActiveDirectories.ToArray();
        cancellation.ThrowIfCancellationRequested();
        developmentBuild?.RequireCurrent(inputs, export);
        var installed = await installer.InstallAsync(export, development, progress);
        foreach (var warning in installed.DefaultTickWarnings)
            Log(log, warning.EntryId + ": " + warning.Reason);
        var installedMessage = "Pack installed at " + installed.DirectoryPath
            + ". Refresh or restart the launcher to list it.";
        if (cancellation.IsCancellationRequested)
            return new InstallAndTestResult(installed, false, true,
                installedMessage + " Installation completed; launch cancelled.", null, null);

        try
        {
            RequireGameClosed();
            if (cancellation.IsCancellationRequested)
                return new InstallAndTestResult(installed, false, true,
                    installedMessage + " Installation completed; launch cancelled.", null, null);
            var installedDirectory = Path.GetFullPath(installed.DirectoryPath);
            var directories = activeDirectories.Where(directory => !Path.GetFullPath(directory)
                .Equals(installedDirectory, StringComparison.OrdinalIgnoreCase)).ToList();
            directories.Add(installed.DirectoryPath);
            var started = launch(settings, directories, log, ["--open-ia"]);
            // Capture completion at launch, before a later launch could replace a runner's property.
            var observation = ObserveSessionAsync(started, log);
            return new InstallAndTestResult(installed, true, false, installedMessage,
                null, observation);
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            return new InstallAndTestResult(installed, false, true,
                installedMessage + " Installation completed; launch cancelled.", null, null);
        }
        catch (Exception error)
        {
            Log(log, "Pack installed; launch failed. " + error.Message);
            return new InstallAndTestResult(installed, false, false,
                installedMessage + " Pack installed; launch failed. " + error.Message,
                error.Message, null);
        }
    }

    private void RequireGameClosed()
    {
        var running = runningGames();
        if (running.Count > 0) throw new GameAlreadyRunningException(running);
    }

    private static void RequireCheckedBytes(ExportRun export)
    {
        if (!PackExports.HashArchive(export.Archive).Equals(export.Sha256, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The checked pack changed. Export again before installing.");
    }

    /// <summary>
    /// The verified evidence for a local Mod Studio development install: the checked archive's
    /// digest, the verified preparation directory, and the digest and version of the
    /// runtime that the export was checked against. The process-owned export evidence
    /// retains the preparation report's exact path and digest.
    /// </summary>
    private static LocalStudioDevelopmentRequest BuildDevelopmentRequest(ExportRun export, LauncherInputs inputs)
    {
        // HashArchive refuses a non-archive or linked path and re-reads the bytes, so the
        // digest below is of exactly the checked file.
        var archiveSha256 = PackExports.HashArchive(export.Archive);
        if (!archiveSha256.Equals(export.Sha256, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The checked pack changed. Export again before installing.");
        var runtime = Path.GetFullPath(inputs.RuntimeExecutable);
        PackLibrary.RequireOrdinaryPath(runtime);
        if (!Path.IsPathFullyQualified(runtime))
            throw new InvalidDataException("The tested runtime must be an absolute local path.");
        ExportSource.RequireUnlinkedPath(runtime);
        string runtimeSha256;
        using (var stream = File.OpenRead(runtime))
            runtimeSha256 = Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
        var versionInfo = FileVersionInfo.GetVersionInfo(runtime);
        var runtimeVersion = (versionInfo.ProductVersion ?? versionInfo.FileVersion ?? "")
            .Split('+')[0].Trim();
        if (runtimeVersion.Length == 0 || runtimeVersion.Length > 80)
            throw new InvalidDataException("The tested runtime does not report a usable version.");
        return new LocalStudioDevelopmentRequest(archiveSha256,
            export.RequireDevelopment(inputs).Preparation.Directory, runtimeSha256, runtimeVersion);
    }

    private static void RequireWritableRootOutsideStock(string writable, string stock)
    {
        PackLibrary.RequireOrdinaryPath(writable);
        PackLibrary.RequireOrdinaryPath(stock);
        var root = Path.TrimEndingDirectorySeparator(Path.GetFullPath(writable));
        var stockRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(stock));
        PackLibrary.RequireOrdinaryPath(root);
        PackLibrary.RequireOrdinaryPath(stockRoot);
        ExportSource.RequireUnlinkedPath(root, allowMissing: true);
        ExportSource.RequireUnlinkedPath(stockRoot);
        if (PackLibrary.IsAtOrInside(root, stockRoot) || PackLibrary.IsAtOrInside(stockRoot, root))
            throw new IOException("The launcher data or pack storage folder overlaps the stock installation.");
    }

    private async Task ObserveSessionAsync(StudioLaunch started, Action<string>? log)
    {
        try
        {
            if (started.SessionCompletion is not null) await started.SessionCompletion.ConfigureAwait(false);
            else await waitForCompletion(started.Process).ConfigureAwait(false);
        }
        catch (Exception error) { Log(log, "Could not read game exit status: " + error.Message); }
        finally { started.Process.Dispose(); }
    }

    private static void Log(Action<string>? log, string message)
    {
        try { log?.Invoke(message); }
        catch (Exception error) { Debug.WriteLine("Studio log callback failed: " + error.Message); }
    }

    public sealed class LauncherPackInstaller(PackManager manager) : IStudioPackInstaller
    {
        public void Refresh(List<string> activePacks) => manager.RefreshPacks(activePacks);
        public IReadOnlyList<string> ActiveDirectories => manager.GetActivePackDirectories();
        public Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress) =>
            manager.InstallPackAsync(archive, progress);
        public Task<PackManifest> InstallAsync(ExportRun export, LocalStudioDevelopmentRequest? development,
            IProgress<PackInstallProgress>? progress) =>
            development is null
                ? manager.InstallPackAsync(export.Archive, progress)
                : manager.InstallLocalModStudioDevelopmentAsync(export.Archive, development, progress);
    }
}
