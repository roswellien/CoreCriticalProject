using System.Globalization;
using System.Windows;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

// The settings page's graphics benchmark panel: running the benchmark and showing its results.
public partial class MainWindow
{
    private System.Threading.CancellationTokenSource? _benchmarkCancellation;
    private int _benchmarkCardRevision;
    private int _benchmarkRunRevision;
    private bool _benchmarkHistoryLoading;

    private async void BtnRunBenchmark_Click(object sender, RoutedEventArgs e)
    {
        if (_nativeSessionActive || _launchPreparing || _assetInstallActive)
        {
            MessageBox.Show(this, "Close the current game session before running the benchmark.", "Graphics benchmark",
                MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        // In the current mode the benchmark reads the saved settings through the Play planner,
        // so save first: it then uses the same graphics settings and packs Play would.
        _settingsMgr.Save();
        // Read the chosen mode once, before the run starts: the radio buttons are disabled
        // while the benchmark runs, so they cannot change under it.
        var mode = RadioBenchmarkStock.IsChecked == true ? BenchmarkRunner.StockMode : BenchmarkRunner.CurrentMode;
        _nativeSessionActive = true; // Blocks Play, pack installs and update prompts meanwhile.
        _packMgr.SuspendContentReport("Close the game to refresh the report.");
        // Restore exactly these afterwards: Play may have been disabled for another reason.
        var playWasEnabled = BtnLaunchGame.IsEnabled;
        var installWasEnabled = BtnInstallPack.IsEnabled;
        var packsWereEnabled = ListPacks.IsEnabled;
        BtnLaunchGame.IsEnabled = false;
        BtnInstallPack.IsEnabled = false;
        ListPacks.IsEnabled = false;
        BtnRunBenchmark.IsEnabled = false;
        RadioBenchmarkCurrent.IsEnabled = false;
        RadioBenchmarkStock.IsEnabled = false;
        BtnCancelBenchmark.Visibility = Visibility.Visible;
        TxtBenchmarkStatus.Visibility = Visibility.Visible;
        TxtBenchmarkStatus.Foreground = (System.Windows.Media.Brush)FindResource("BrushMuted");
        TxtBenchmarkStatus.Text = "Starting the benchmark...";
        _benchmarkCancellation = new System.Threading.CancellationTokenSource();
        ++_benchmarkCardRevision;
        ++_benchmarkRunRevision; // Discard history snapshots started before this run.
        try
        {
            var runner = new BenchmarkRunner(_basePath, _nativeGameRunner, dataRoot: _dataRoot);
            var outcome = await runner.RunAsync(
                mode,
                _settingsMgr.Current, _packMgr.GetActivePackDirectories(),
                // RunAsync resumes on the UI thread, so progress can update the page directly.
                item => TxtBenchmarkStatus.Text = BenchmarkRunner.DescribeProgress(item),
                _benchmarkCancellation.Token);
            if (outcome.Report is { } report)
            {
                TxtBenchmarkStatus.Text = report.Gpu is { } gpu ? $"Finished on {gpu}." : "Finished.";
                ShowBenchmarkReport(report);
            }
            else
            {
                TxtBenchmarkStatus.Foreground = (System.Windows.Media.Brush)FindResource("BrushAmber");
                TxtBenchmarkStatus.Text = BenchmarkRunner.DescribeError(outcome);
            }
        }
        catch (OperationCanceledException)
        {
            TxtBenchmarkStatus.Text = "Benchmark cancelled.";
        }
        catch (Exception error)
        {
            TxtBenchmarkStatus.Foreground = (System.Windows.Media.Brush)FindResource("BrushAmber");
            TxtBenchmarkStatus.Text = "The benchmark could not run: " + error.Message;
        }
        finally
        {
            _benchmarkCancellation.Dispose();
            _benchmarkCancellation = null;
            BtnCancelBenchmark.Visibility = Visibility.Collapsed;
            BtnRunBenchmark.IsEnabled = true;
            RadioBenchmarkCurrent.IsEnabled = true;
            RadioBenchmarkStock.IsEnabled = true;
            _nativeSessionActive = false;
            BtnLaunchGame.IsEnabled = playWasEnabled;
            BtnInstallPack.IsEnabled = installWasEnabled;
            ListPacks.IsEnabled = packsWereEnabled;
        }
    }

    private void BtnCancelBenchmark_Click(object sender, RoutedEventArgs e) => _benchmarkCancellation?.Cancel();

    // Fills the results card from a report, or shows the card's empty state when there is no
    // saved run yet.
    private void ShowBenchmarkReport(BenchmarkReport? report)
    {
        ++_benchmarkCardRevision;
        // The card starts hidden so an empty frame doesn't flash before the saved runs load.
        BorderBenchmarkCard.Visibility = Visibility.Visible;
        if (report is null)
        {
            PanelBenchmarkResults.Visibility = Visibility.Collapsed;
            TxtBenchmarkEmpty.Visibility = Visibility.Visible;
            return;
        }
        PanelBenchmarkResults.Visibility = Visibility.Visible;
        TxtBenchmarkEmpty.Visibility = Visibility.Collapsed;
        var culture = CultureInfo.InvariantCulture;
        TxtBenchmarkScore.Text = report.Score.ToString(culture);
        TxtBenchmarkAverageFps.Text = report.AverageFps.ToString("F1", culture);
        TxtBenchmarkAverageLow.Text = report.AverageLowOnePercentFps.ToString("F1", culture);
        ListBenchmarkScenes.ItemsSource = BenchmarkDisplay.SceneRows(report);
        TxtBenchmarkDetails.Text = BenchmarkDisplay.DetailsText(report);
        var change = BenchmarkDisplay.ChangeText(report);
        TxtBenchmarkChange.Text = change ?? string.Empty;
        TxtBenchmarkChange.Visibility = change is null ? Visibility.Collapsed : Visibility.Visible;
        var referenceNote = BenchmarkDisplay.ReferenceNote(report);
        TxtBenchmarkReferenceNote.Text = referenceNote ?? string.Empty;
        TxtBenchmarkReferenceNote.Visibility = referenceNote is null ? Visibility.Collapsed : Visibility.Visible;
    }

    // Every saved report, newest first. Reading them touches the disk, so it runs off the UI
    // thread. A results folder that cannot be read must not crash the launcher; it reads as
    // no saved runs instead.
    private async Task<IReadOnlyList<BenchmarkReport>> LoadBenchmarkHistoryAsync()
    {
        try
        {
            return await Task.Run(() => new BenchmarkRunner(_basePath, _nativeGameRunner).LoadHistory());
        }
        catch (Exception error)
        {
            System.Diagnostics.Debug.WriteLine("Could not load benchmark history: " + error);
            return Array.Empty<BenchmarkReport>();
        }
    }

    // Reloads the card from the saved history so it always shows the newest saved run.
    private async void RefreshBenchmarkCard()
    {
        var revision = ++_benchmarkCardRevision;
        var history = await LoadBenchmarkHistoryAsync();
        if (revision != _benchmarkCardRevision || _benchmarkCancellation != null) return;
        ShowBenchmarkReport(history.Count > 0 ? history[0] : null);
    }

    // The card must show the newest saved run whenever the settings page is opened. Hooking the
    // panel's own visibility keeps this out of the shared tab-switching code.
    private void BenchmarkPanel_IsVisibleChanged(object sender, DependencyPropertyChangedEventArgs e)
    {
        if (e.NewValue is true) RefreshBenchmarkCard();
    }

    private async void BtnBenchmarkHistory_Click(object sender, RoutedEventArgs e)
    {
        await ShowBenchmarkHistoryAsync(LoadBenchmarkHistoryAsync);
    }

    private async Task ShowBenchmarkHistoryAsync(Func<Task<IReadOnlyList<BenchmarkReport>>> load)
    {
        if (_benchmarkHistoryLoading || _nativeSessionActive || _benchmarkCancellation != null) return;
        _benchmarkHistoryLoading = true;
        var revision = _benchmarkRunRevision;
        try
        {
            var history = await load();
            // Starting a run invalidates this snapshot even if the run has already ended.
            if (revision != _benchmarkRunRevision || _nativeSessionActive || _benchmarkCancellation != null) return;
            new BenchmarkHistoryWindow(history) { Owner = this }.ShowDialog();
        }
        finally
        {
            _benchmarkHistoryLoading = false;
        }
    }
}
