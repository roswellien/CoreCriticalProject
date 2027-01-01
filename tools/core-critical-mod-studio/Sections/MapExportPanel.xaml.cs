using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>Checks a map, exports its pack, and installs and plays it.</summary>
public partial class MapExportPanel : UserControl
{
    private static readonly TimeSpan LoadLimit = TimeSpan.FromMinutes(5);
    private static readonly TimeSpan ReportTimeout = TimeSpan.FromSeconds(30);

    private MapProject? project;
    private MapExports? exports;
    private CancellationTokenSource? operation;
    // Waiting for the game's log doesn't block the Studio, so it has its own token.
    private CancellationTokenSource? waiting;
    private bool mustFinish;
    // The problems of the project as it is now, or null when it hasn't been checked since an edit.
    private IReadOnlyList<MapProblem>? problems;

    public MapExportPanel()
    {
        InitializeComponent();
        CreateExports = CreateDefaultExports;
        InstallPack = InstallAsync;
        Show(null);
    }

    /// <summary>The installed pack, and the log to follow when the game was started.</summary>
    internal sealed record Started(InstallAndTestResult Result, MapLaunchLog? Log);

    public event Action? BusyChanged;

    /// <summary>Asks for an object to be selected, by its id.</summary>
    public event Action<string>? ObjectRequested;

    public event Action<Exception>? Failed;

    /// <summary>Says what was just done, or why it wasn't.</summary>
    public event Action<string>? Reported;

    public ModStudioLayout? Layout { get; set; }

    /// <summary>Saves the open project, and returns false when that failed.</summary>
    public Func<bool>? Save { get; set; }

    public bool IsBusy => operation is not null;

    // Checks replace these two, which otherwise need Python and the game.
    internal Func<MapProject, MapExports> CreateExports { get; set; }
    internal Func<MapExport, CancellationToken, Task<Started>> InstallPack { get; set; }

    public void Show(MapProject? shown)
    {
        Close();
        project = shown;
        if (project is not null) project.Changed += ForgetCheck;
        IsEnabled = project is not null;
        ForgetCheck();
    }

    /// <summary>Stops what is running and lets go of the project. A started game goes on.</summary>
    public void Close()
    {
        operation?.Cancel();
        // Without this, the message about the old project's game would stay on the next one.
        waiting?.Cancel();
        waiting = null;
        if (project is not null) project.Changed -= ForgetCheck;
        exports?.Close();
        exports = null;
        project = null;
    }

    private void CheckClicked(object sender, RoutedEventArgs e) => _ = CheckAsync();
    private void ExportClicked(object sender, RoutedEventArgs e) => _ = ExportAsync(false);
    private void SkipClicked(object sender, RoutedEventArgs e) => _ = ExportAsync(true);
    private void PlayClicked(object sender, RoutedEventArgs e) => _ = PlayAsync();

    private void CancelClicked(object sender, RoutedEventArgs e)
    {
        operation?.Cancel();
        waiting?.Cancel();
    }

    private void ProblemSelected(object sender, SelectionChangedEventArgs e)
    {
        if (ProblemList.SelectedItem is MapProblem { ObjectId: { } id }) ObjectRequested?.Invoke(id);
    }

    internal Task CheckAsync() => RunAsync(async (running, cancellation) =>
    {
        if (await FindProblemsAsync(running, cancellation) is not { } found) return;
        Report(found.Count == 0 ? "Nothing stops an export."
            : $"{CountOf(found)} to fix, or to leave out.");
    });

    internal Task ExportAsync(bool skipUnsupported) => RunAsync(async (running, cancellation) =>
    {
        if (await FindProblemsAsync(running, cancellation) is not { } found) return;
        if (found.Any(problem => !problem.Skippable))
        {
            Report($"Not exported: {CountOf(found.Where(one => !one.Skippable).ToList())} "
                + "must be fixed first.");
            return;
        }
        if (found.Count > 0 && !skipUnsupported)
        {
            Report($"Not exported: the game can't use {CountOf(found)} yet. "
                + "Export without them, or change them.");
            return;
        }
        var progress = new Progress<string>(text =>
        {
            if (IsCurrent(running, cancellation)) Report(text);
        });
        var made = await running.ExportAsync(skipUnsupported, progress, cancellation);
        if (!IsCurrent(running, cancellation)) return;
        Report($"Exported {made.Build.Title} to {made.Run.Archive}."
            + (made.Build.LeftOut.Count == 0 ? ""
                : $" Left out: {CountOf(made.Build.LeftOut)}, as listed."));
    });

    internal async Task PlayAsync()
    {
        Started? started = null;
        var played = project;
        await RunAsync(async (running, cancellation) =>
        {
            if (running.Newest is not { } made)
                throw new InvalidOperationException("Export the map first, then play it.");
            Report("Installing the map pack…");
            started = await InstallPack(made, cancellation);
            if (IsCurrent(running, cancellation)) Report(started.Result.Message);
        });
        if (started is not { Result: { Launched: true, SessionObservation: var gameEnded }, Log: { } log }
            || project != played)
            return;
        await FollowGameAsync(log, gameEnded);
    }

    internal async Task FollowGameAsync(MapLaunchLog log, Task? gameEnded)
    {
        waiting?.Cancel();
        using var cancellation = new CancellationTokenSource();
        waiting = cancellation;
        Report("The game has started. Waiting for the map to load…");
        ShowButtons();
        try
        {
            await log.WaitAsync(gameEnded, LoadLimit, TimeSpan.FromSeconds(1), cancellation.Token);
            if (waiting == cancellation) Report("The game's log shows that the map is running.");
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            if (waiting == cancellation)
                Report("Studio stopped waiting. The game goes on.");
        }
        catch (Exception error)
        {
            if (waiting == cancellation) ShowFailure(error);
        }
        finally
        {
            if (waiting == cancellation) waiting = null;
            ShowButtons();
        }
    }

    // Saves and checks, and shows the problems. Returns null when there is nothing to go on with.
    private async Task<IReadOnlyList<MapProblem>?> FindProblemsAsync(
        MapExports running, CancellationToken cancellation)
    {
        if (Save?.Invoke() == false)
        {
            Report("The map couldn't be saved, so nothing was checked.");
            return null;
        }
        Report("Checking the map…");
        var found = await running.CheckAsync(cancellation);
        if (!IsCurrent(running, cancellation)) return null;
        problems = found.Problems;
        ProblemList.ItemsSource = problems;
        NotInGame.Text = found.NotInGame.Count == 0 ? ""
            : "Saved, but not used in the game yet: " + string.Join(", ", found.NotInGame
                .Select(field => MapSupport.NameOf(field.Field)).Distinct()) + ".";
        return problems;
    }

    private async Task RunAsync(Func<MapExports, CancellationToken, Task> step)
    {
        if (IsBusy || project is null) return;
        waiting?.Cancel();
        using var cancellation = new CancellationTokenSource();
        var shown = project;
        operation = cancellation;
        mustFinish = false;
        ShowButtons();
        BusyChanged?.Invoke();
        try
        {
            exports ??= CreateExports(project);
            await step(exports, cancellation.Token);
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            if (project == shown) Report("Cancelled.");
        }
        catch (Exception error)
        {
            // What happens to a project that was closed is no news for the next one.
            if (project == shown) ShowFailure(error);
        }
        finally
        {
            operation = null;
            ShowButtons();
            BusyChanged?.Invoke();
        }
    }

    private void Report(string text)
    {
        Result.Text = text;
        Reported?.Invoke(text);
    }

    private bool IsCurrent(MapExports running, CancellationToken cancellation) =>
        exports == running && !cancellation.IsCancellationRequested;

    private void ShowFailure(Exception error)
    {
        Result.Text = error.Message;
        Failed?.Invoke(error);
    }

    private void ForgetCheck()
    {
        problems = null;
        ProblemList.ItemsSource = null;
        NotInGame.Text = "";
        if (waiting is null)
            Result.Text = project is null ? "" : "Check or export the map to see what the game can use.";
        ShowButtons();
    }

    private void ShowButtons()
    {
        CheckButton.IsEnabled = ExportButton.IsEnabled = !IsBusy;
        PlayButton.IsEnabled = !IsBusy && exports?.Newest is not null;
        // Offered only beside the list of what would be left out.
        SkipButton.IsEnabled = !IsBusy && problems is { Count: > 0 }
            && problems.All(problem => problem.Skippable);
        CancelButton.IsEnabled = IsBusy && !mustFinish || waiting is not null;
        CancelButton.Content = IsBusy || waiting is null ? "Cancel" : "Stop waiting";
        Progress.Visibility = IsBusy || waiting is not null
            ? Visibility.Visible : Visibility.Collapsed;
    }

    private static string CountOf(IReadOnlyCollection<MapProblem> found) =>
        found.Count == 1 ? "1 thing" : $"{found.Count} things";

    private ModStudioLayout FindLayout() =>
        Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);

    private MapExports CreateDefaultExports(MapProject shown)
    {
        var layout = FindLayout();
        var settings = new ModStudioSettings();
        return new MapExports(shown, new MapBridge(layout),
            () => LauncherSettingsSnapshot.Resolve(layout, LauncherPaths.DataRoot),
            () => MapTools.Find(
                settings, LauncherPaths.DataRoot, MapTools.CacheFolder, layout.InstallRoot),
            (archive, inputs, cancellation) => new BridgeClient(layout).CheckPackAsync(
                archive, inputs.RuntimeExecutable, inputs.StockRoot, cancellation));
    }

    private async Task<Started> InstallAsync(MapExport made, CancellationToken cancellation)
    {
        var layout = FindLayout();
        var dataRoot = LauncherPaths.DataRoot;
        MapLaunchLog? log = null;
        var service = new InstallAndTest(layout, dataRoot, new BridgeClient(layout),
            createInstaller: (data, library) => new NotifyingInstaller(
                new PackManager(data, packLibraryRoot: library), ForbidCancel));
        var result = await Task.Run(() => service.InstallAsync(made.Run, cancellation: cancellation,
            chooseLaunch: async (inputs, library, token) =>
            {
                var report = await new ContentReportReader(timeout: ReportTimeout).ReadAsync(
                    () => NativeGameRunner.CreateContentReportCommand(inputs.RuntimeExecutable,
                        inputs.StockRoot, NativeGameRunner.StandardWriteDirectory(dataRoot), library),
                    () => NativeGameRunner.RunningGamesOrNone(dataRoot, null).Count > 0, token);
                if (report.Report is null) throw new InvalidOperationException(report.Reason);
                var mission = MapPlay.FindMission(report.Report, made.Build);
                // Its stamp is taken before the game starts, so an older log can't count.
                log = new MapLaunchLog(NativeGameRunner.StandardWriteDirectory(dataRoot),
                    made.Build.PackId, mission.World);
                return MapPlay.Arguments(mission);
            }), cancellation);
        return new Started(result, log);
    }

    private void ForbidCancel() => Dispatcher.Invoke(() =>
    {
        mustFinish = true;
        ShowButtons();
    });

    // An installation that has started must finish, so Cancel goes away when it does.
    private sealed class NotifyingInstaller(PackManager manager, Action starting) : IStudioPackInstaller
    {
        public void Refresh(List<string> activePacks) => manager.RefreshPacks(activePacks);
        public IReadOnlyList<string> ActiveDirectories => manager.GetActivePackDirectories();

        public Task<PackManifest> InstallAsync(
            string archive, IProgress<PackInstallProgress>? progress)
        {
            starting();
            return manager.InstallPackAsync(archive, progress);
        }
    }
}
