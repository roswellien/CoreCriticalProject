using System.Diagnostics;
using System.IO;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>The admitted install transaction; implementations must finish even if the UI cancels.</summary>
public interface IStudioPackInstaller
{
    void Refresh(List<string> activePacks);
    IReadOnlyList<string> ActiveDirectories { get; }
    Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress);
}

/// <summary>
/// The Studio's pack installer over the launcher's PackManager. <paramref name="starting"/> runs
/// when the transaction begins writing, from which point a cancel can no longer undo it.
/// </summary>
public sealed class WindowPackInstaller(PackManager manager, Action starting) : IStudioPackInstaller
{
    public void Refresh(List<string> activePacks) => manager.RefreshPacks(activePacks);
    public IReadOnlyList<string> ActiveDirectories => manager.GetActivePackDirectories();
    public Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress)
    {
        starting();
        return manager.InstallPackAsync(archive, progress);
    }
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
    internal const string UnavailableLibraryMessage =
        "The pack folder is not available. Choose a folder on the MODS & PACKS tab.";

    private readonly string dataRoot;
    private readonly BridgeClient bridge;
    private readonly Func<LauncherInputs> loadInputs;
    private readonly Func<IReadOnlyList<int>> runningGames;
    private readonly Func<string, string, IStudioPackInstaller> createInstaller;
    private readonly Func<LauncherSettings, IReadOnlyList<string>, Action<string>?,
        IReadOnlyList<string>, StudioLaunch> launch;
    private readonly Func<Process, Task<int>> waitForCompletion;
    private readonly Func<ExportRun, LauncherInputs, string, CancellationToken, Task> checkPack;
    private readonly IReadOnlyList<string> launchArguments;

    /// <summary>Where the pack went, for a section's details.</summary>
    public static string InstalledDetails(PackManifest installed) =>
        "Installed at: " + installed.DirectoryPath + Environment.NewLine
        + "Refresh or restart the launcher to list it.";

    public InstallAndTest(ModStudioLayout layout, string dataRoot, BridgeClient bridge,
        Func<LauncherInputs>? loadInputs = null,
        Func<IReadOnlyList<int>>? runningGames = null,
        Func<string, string, IStudioPackInstaller>? createInstaller = null,
        Func<LauncherSettings, IReadOnlyList<string>, Action<string>?,
            IReadOnlyList<string>, StudioLaunch>? launch = null,
        Func<Process, Task<int>>? waitForCompletion = null,
        Func<ExportRun, LauncherInputs, string, CancellationToken, Task>? checkPack = null,
        IReadOnlyList<string>? launchArguments = null)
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
        this.checkPack = checkPack ?? ((export, inputs, _, cancellation) =>
            this.bridge.CheckPackAsync(
                export.Archive, inputs.RuntimeExecutable, inputs.StockRoot, cancellation));
        this.launchArguments = launchArguments is null
            ? new[] { "--open-ia" }
            : launchArguments.ToArray();
    }

    public static (string LibraryRoot, string ModsRoot) ResolvePackLibrary(
        LauncherSettings settings, string dataRoot)
    {
        var library = PackLibrary.Resolve(settings, dataRoot);
        if (!library.IsAvailable)
            throw new IOException(UnavailableLibraryMessage);
        return (library.Root, PackLibrary.ModsRoot(library.Root, GameCatalog.Mw3));
    }

    /// <param name="chooseLaunch">
    /// Gets the folder that directly holds the installed packs, which is the one the game reads,
    /// after the installation. It returns the launch arguments, or throws to
    /// keep the game from starting. Without it the constructor's arguments are used.
    /// </param>
    public Task<InstallAndTestResult> InstallAsync(ExportRun export,
        IProgress<PackInstallProgress>? progress = null, Action<string>? log = null,
        CancellationToken cancellation = default,
        Func<LauncherInputs, string, CancellationToken, Task<IReadOnlyList<string>>>? chooseLaunch
            = null) =>
        InstallCoreAsync(export, progress, log, cancellation, chooseLaunch, installOnly: false);

    /// <summary>
    /// Installs a checked pack into the pack library without starting the game. The guards, the
    /// pack check, the byte guard and the installer transaction are the ones InstallAsync runs
    /// (RequireGameClosed included, and the archive guard stays open until the install ends);
    /// only the launch is left out.
    /// </summary>
    public Task<InstallAndTestResult> InstallOnlyAsync(ExportRun export,
        IProgress<PackInstallProgress>? progress = null, Action<string>? log = null,
        CancellationToken cancellation = default) =>
        InstallCoreAsync(export, progress, log, cancellation, chooseLaunch: null, installOnly: true);

    private async Task<InstallAndTestResult> InstallCoreAsync(ExportRun export,
        IProgress<PackInstallProgress>? progress, Action<string>? log, CancellationToken cancellation,
        Func<LauncherInputs, string, CancellationToken, Task<IReadOnlyList<string>>>? chooseLaunch,
        bool installOnly)
    {
        cancellation.ThrowIfCancellationRequested();
        var inputs = loadInputs();
        var settings = inputs.Settings;
        var (libraryRoot, modsRoot) = ResolvePackLibrary(settings, dataRoot);
        RequireWritableRootOutsideStock(dataRoot, inputs.StockRoot);
        RequireWritableRootOutsideStock(modsRoot, inputs.StockRoot);
        if (!installOnly && !string.IsNullOrWhiteSpace(settings.ModularContentProfile))
            throw new InvalidOperationException(NativeGameRunner.ModularExtraArgumentsRefusal);
        RequireGameClosed();
        RequireCheckedBytes(export);
        await checkPack(export, inputs, modsRoot, cancellation);
        // Keep the bytes stable from the final hash check through the installer read.
        using var archiveGuard = new FileStream(export.Archive, FileMode.Open, FileAccess.Read, FileShare.Read);
        RequireCheckedBytes(export);
        cancellation.ThrowIfCancellationRequested();

        // Both construction and Refresh create coordination/storage files. They belong strictly
        // after the read-only guards and final cancellation check.
        var installer = createInstaller(dataRoot, libraryRoot);
        var activePacks = (settings.ActivePacks ?? new()).Where(id => !string.IsNullOrWhiteSpace(id))
            .Distinct(StringComparer.Ordinal).ToList();
        installer.Refresh(new List<string>(activePacks));
        var activeDirectories = installer.ActiveDirectories.ToArray();
        cancellation.ThrowIfCancellationRequested();
        var installed = await installer.InstallAsync(export.Archive, progress);
        foreach (var warning in installed.DefaultTickWarnings)
            Log(log, warning.EntryId + ": " + warning.Reason);
        // The modder gets the plain fact; each section shows the installed path in its details.
        var installedMessage = "Installed.";
        if (installOnly)
        {
            // No launch follows, so a cancel can only stop whatever comes after the transaction.
            if (cancellation.IsCancellationRequested)
                return new InstallAndTestResult(installed, false, true,
                    installedMessage + " Installation completed; cancelled.", null, null);
            return new InstallAndTestResult(installed, false, false, installedMessage, null, null);
        }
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
            var arguments = launchArguments;
            if (chooseLaunch is not null)
            {
                arguments = await chooseLaunch(inputs, modsRoot, cancellation);
                // Choosing takes a moment, in which someone can start a game or cancel.
                RequireGameClosed();
                cancellation.ThrowIfCancellationRequested();
            }
            var started = launch(settings, directories, log, arguments);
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
            Log(log, "Installed; the game did not start. " + error.Message);
            return new InstallAndTestResult(installed, false, false,
                installedMessage + " The game did not start: " + error.Message,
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

    private sealed class LauncherPackInstaller(PackManager manager) : IStudioPackInstaller
    {
        public void Refresh(List<string> activePacks) => manager.RefreshPacks(activePacks);
        public IReadOnlyList<string> ActiveDirectories => manager.GetActivePackDirectories();
        public Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress) =>
            manager.InstallPackAsync(archive, progress);
    }
}
