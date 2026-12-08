using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using Microsoft.Win32;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

public partial class MainWindow
{
    private DispatcherTimer? _assetUpdateTimer;
    private CancellationTokenSource? _assetUpdateCancellation;
    private Task? _assetUpdateCheck;
    private bool _assetUpdateWindowOpen;

    private void InitializeAssetPackUpdates()
    {
        if (!AssetPackUpdateService.IsConfigured(_basePath)) return;
        AssetPackUpdateControls.Visibility = Visibility.Visible;
        ChkAutomaticAssetPackChecks.IsChecked = _settingsMgr.Current.AutomaticAssetPackChecks;
        ApplyAssetPackUpdatePreference();
    }

    private void AutomaticAssetPackChecks_Changed(object sender, RoutedEventArgs e)
    {
        if (_isInitializing || _settingsMgr.Current.AutomaticAssetPackChecks ==
            (ChkAutomaticAssetPackChecks.IsChecked == true)) return;
        _settingsMgr.Current.AutomaticAssetPackChecks = ChkAutomaticAssetPackChecks.IsChecked == true;
        _settingsMgr.Save();
        ApplyAssetPackUpdatePreference();
    }

    private void ApplyAssetPackUpdatePreference()
    {
        if (!_settingsMgr.Current.AutomaticAssetPackChecks)
        {
            _assetUpdateTimer?.Stop();
            _assetUpdateCancellation?.Cancel();
            TxtAssetUpdateAvailability.Text = "";
            return;
        }
        if (_assetUpdateTimer == null)
        {
            _assetUpdateTimer = new DispatcherTimer { Interval = TimeSpan.FromMinutes(30) };
            _assetUpdateTimer.Tick += async (_, _) => await RefreshAssetPackUpdatesAsync();
        }
        _assetUpdateTimer.Start();
        _ = RefreshAssetPackUpdatesAsync();
    }

    private async Task RefreshAssetPackUpdatesAsync()
    {
        if (_updateNotificationsClosed || !_settingsMgr.Current.AutomaticAssetPackChecks ||
            _assetUpdateWindowOpen || _assetUpdateCancellation != null || _onlineUpdatesOpen ||
            _assetInstallActive || _nativeSessionActive || _launchPreparing) return;
        // No installed packs can be read without a pack folder; stay quiet in the background.
        if (_packsUnavailable) return;
        _assetUpdateCheck = ReadAssetPackUpdateNoticeAsync();
        try { await _assetUpdateCheck; }
        finally { _assetUpdateCheck = null; }
    }

    private async Task ReadAssetPackUpdateNoticeAsync()
    {
        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        _assetUpdateCancellation = cancellation;
        // The answer is about this manager's folder; it is dropped if the folder changes.
        var checkedManager = _packMgr;
        try
        {
            var updates = await Task.Run(async () =>
            {
                using var service = new AssetPackUpdateService(_basePath, _dataRoot, checkedManager);
                return await service.CheckAsync(cancellation.Token);
            }, cancellation.Token);
            if (_updateNotificationsClosed || cancellation.IsCancellationRequested ||
                !_settingsMgr.Current.AutomaticAssetPackChecks || _assetUpdateWindowOpen ||
                !ReferenceEquals(checkedManager, _packMgr)) return;
            TxtAssetUpdateAvailability.Text = updates.Count switch
            {
                0 => "",
                1 => "1 installed pack has an update.",
                _ => $"{updates.Count} installed packs have updates."
            };
        }
        catch (OperationCanceledException) { }
        catch (Exception error)
        {
            Debug.WriteLine("Background asset pack update check: " + error.Message);
        }
        finally
        {
            // A newer check may already have replaced this one's token.
            if (ReferenceEquals(_assetUpdateCancellation, cancellation)) _assetUpdateCancellation = null;
        }
    }

    /// <summary>
    /// Stops a background update check and clears its notice. Both describe the packs of
    /// the folder that was in use before a pack folder change.
    /// </summary>
    private void ForgetPackUpdateNotice()
    {
        _assetUpdateCancellation?.Cancel();
        TxtAssetUpdateAvailability.Text = "";
    }

    private async void CheckAssetPackUpdates_Click(object sender, RoutedEventArgs e)
    {
        if (_assetUpdateWindowOpen || _nativeSessionActive || _assetInstallActive || _launchPreparing ||
            (CmbPackGame.SelectedItem as GameDefinition)?.Id != GameCatalog.Mw3) return;
        if (RefuseWhilePacksUnavailable()) return;
        _assetUpdateWindowOpen = true;
        BtnCheckAssetPackUpdates.IsEnabled = false;
        _assetUpdateCancellation?.Cancel();
        try
        {
            if (_assetUpdateCheck != null) await _assetUpdateCheck;
            if (_updateNotificationsClosed) return;
            using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(30));
            using var service = new AssetPackUpdateService(_basePath, _dataRoot, _packMgr);
            var updates = await Task.Run(() => service.CheckAsync(cancellation.Token), cancellation.Token);
            if (_updateNotificationsClosed || _nativeSessionActive || _launchPreparing ||
                (CmbPackGame.SelectedItem as GameDefinition)?.Id != GameCatalog.Mw3) return;
            if (updates.Count == 0)
            {
                TxtAssetUpdateAvailability.Text = "";
                MessageBox.Show(this, "No compatible updates were found for your installed asset packs.",
                    "Asset pack updates");
                return;
            }
            ShowAssetPackUpdates(service, updates);
        }
        catch (Exception error)
        {
            if (!_updateNotificationsClosed) MessageBox.Show(this, error.Message, "Asset pack updates");
        }
        finally
        {
            BtnCheckAssetPackUpdates.IsEnabled = true;
            _assetUpdateWindowOpen = false;
        }
    }

    private void ShowAssetPackUpdates(AssetPackUpdateService service, IReadOnlyList<AssetPackRelease> updates)
    {
        var window = new Window
        {
            Owner = this, Title = "Asset pack updates", Width = 540, SizeToContent = SizeToContent.Height,
            WindowStartupLocation = WindowStartupLocation.CenterOwner, ResizeMode = ResizeMode.NoResize
        };
        var content = new StackPanel { Margin = new Thickness(18) };
        var options = updates.Select(release =>
        {
            var installed = _packMgr.Packs.FirstOrDefault(pack => pack.Id == release.Id);
            var name = installed?.Name ?? release.Id;
            var versions = installed == null ? release.Version : $"{installed.Version} → {release.Version}";
            var label = $"{name} · {versions} · {FormatDownloadSize(release.Archive.Bytes)}";
            return new AssetPackUpdateChoice(release, label);
        }).ToList();
        var selector = new ComboBox { ItemsSource = options, DisplayMemberPath = "Label", SelectedIndex = 0 };
        var status = new TextBlock
        {
            Text = "The launcher downloads the signed update, checks it and installs it. " +
                "A cancelled download resumes where it stopped.",
            TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 10, 0, 8)
        };
        var bar = new ProgressBar { Height = 14, Minimum = 0, Maximum = 100, Visibility = Visibility.Collapsed,
            Margin = new Thickness(0, 0, 0, 10) };
        var actions = new StackPanel { Orientation = Orientation.Horizontal };
        var update = new Button { Content = "Download and install", Margin = new Thickness(0, 0, 10, 0),
            IsDefault = true };
        var cancel = new Button { Content = "Cancel download", Margin = new Thickness(0, 0, 10, 0),
            Visibility = Visibility.Collapsed };
        var fromFile = new Button { Content = "Install from file…", Margin = new Thickness(0, 0, 10, 0) };
        var openPage = new Button { Content = "Open download page", Visibility = Visibility.Collapsed };
        content.Children.Add(selector);
        content.Children.Add(status);
        content.Children.Add(bar);
        content.Children.Add(actions);
        actions.Children.Add(update);
        actions.Children.Add(cancel);
        actions.Children.Add(fromFile);
        actions.Children.Add(openPage);
        window.Content = content;

        CancellationTokenSource? transfer = null;
        var closeAfterCancel = false;
        // Progress<T> posts to the UI thread asynchronously, so a report can arrive after the
        // operation has finished. Each operation's callbacks remember the number it started with,
        // and every finish bumps it, so a late report can't overwrite the final message.
        var operation = 0;
        window.Closing += (_, e) =>
        {
            // Installing swaps pack folders and must finish. A download can stop at any point
            // and resumes next time, so closing cancels it and closes once it has unwound.
            if (_assetInstallActive)
            {
                e.Cancel = true;
            }
            else if (transfer != null)
            {
                e.Cancel = true;
                closeAfterCancel = true;
                transfer.Cancel();
            }
        };
        selector.SelectionChanged += (_, _) => openPage.Visibility = Visibility.Collapsed;

        void SetBusy(bool busy)
        {
            selector.IsEnabled = update.IsEnabled = fromFile.IsEnabled = !busy && selector.SelectedIndex >= 0;
            cancel.Visibility = busy && transfer != null ? Visibility.Visible : Visibility.Collapsed;
            bar.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        }

        // Only the install step changes the pack folder, so only it marks the launcher busy.
        // The update window is modal, so nothing else can start in the meantime.
        void BeginInstall()
        {
            _assetInstallActive = true;
            cancel.Visibility = Visibility.Collapsed;
            bar.IsIndeterminate = true;
            status.Text = "Installing…";
            ValidateGamePath();
        }

        // Must run before RefreshPackLibrary, which disables the library buttons while busy.
        void EndInstall()
        {
            if (!_assetInstallActive) return;
            _assetInstallActive = false;
            _assetInstallSequence++;
        }

        void Installed(AssetPackUpdateChoice choice, PackManifest pack, List<string> order)
        {
            EndInstall();
            _packMgr.RefreshPacks(order);
            RefreshPackLibrary();
            UpdateSummaryDisplay();
            options.Remove(choice);
            selector.ItemsSource = options.ToArray();
            selector.SelectedIndex = options.Count > 0 ? 0 : -1;
            openPage.Visibility = Visibility.Collapsed;
            TxtAssetUpdateAvailability.Text = options.Count switch
            {
                0 => "",
                1 => "1 installed pack has an update.",
                _ => $"{options.Count} installed packs have updates."
            };
            status.Text = $"Updated {pack.Name} to {pack.Version}.";
        }

        IProgress<T> ProgressFor<T>(int started, Action<T> show) =>
            new Progress<T>(value => { if (started == operation) show(value); });

        void ShowInstall(PackInstallProgress value)
        {
            bar.IsIndeterminate = value.TotalBytes <= 0;
            if (value.TotalBytes > 0) bar.Value = value.Percent;
            status.Text = value.TotalBytes > 0 ? $"{value.Stage} · {value.Percent:F0}%" : value.Stage;
        }

        update.Click += async (_, _) =>
        {
            if (selector.SelectedItem is not AssetPackUpdateChoice choice || transfer != null ||
                _assetInstallActive) return;
            using var cancellation = new CancellationTokenSource();
            transfer = cancellation;
            var started = ++operation;
            openPage.Visibility = Visibility.Collapsed;
            SetBusy(true);
            bar.IsIndeterminate = true;
            status.Text = "Connecting…";
            var speed = new TransferSpeed();
            var downloadProgress = ProgressFor<UpdateTransferProgress>(started,
                value => ShowTransfer(value, speed, bar, status));
            try
            {
                var order = _settingsMgr.Current.ActivePacks.ToList();
                // Run on the thread pool: the downloader hashes the whole multi-GB archive
                // synchronously, which would freeze this window. The Progress objects were created
                // here, so their updates still come back to the UI thread.
                var archive = await Task.Run(() => service.DownloadAsync(choice.Release.Id,
                    downloadProgress, cancellation.Token), CancellationToken.None);
                // A cancel that arrived as the download finished still wins: nothing installs.
                cancellation.Token.ThrowIfCancellationRequested();

                // From here on the work can't be cancelled, so mark the install before it starts.
                // A new operation number drops download reports still queued for the window.
                transfer = null;
                var installStarted = ++operation;
                var installProgress = ProgressFor<PackInstallProgress>(installStarted, ShowInstall);
                BeginInstall();
                var pack = await Task.Run(() =>
                    service.InstallDownloadedUpdate(choice.Release.Id, archive, installProgress));
                operation++;
                Installed(choice, pack, order);
            }
            catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
            {
                operation++;
                status.Text = "Download paused. It resumes from where it stopped next time.";
            }
            catch (UpdateSignInRequiredException)
            {
                operation++;
                status.Text = "This update is still on the private playtest site, which needs a browser " +
                    "sign-in. Open the download page, save the file, then use Install from file….";
                openPage.Visibility = Visibility.Visible;
            }
            catch (Exception error)
            {
                operation++;
                status.Text = error.Message;
            }
            finally
            {
                transfer = null;
                EndInstall();
                SetBusy(false);
                ValidateGamePath();
                // transfer is already null, so Closing lets this close through; clearing the flag
                // keeps a later close from being treated as another cancel request.
                if (closeAfterCancel)
                {
                    closeAfterCancel = false;
                    window.Close();
                }
            }
        };

        cancel.Click += (_, _) => transfer?.Cancel();

        openPage.Click += (_, _) =>
        {
            if (selector.SelectedItem is not AssetPackUpdateChoice choice) return;
            try
            {
                Process.Start(new ProcessStartInfo(choice.Release.Archive.Url) { UseShellExecute = true });
            }
            catch (Exception error) { status.Text = error.Message; }
        };

        fromFile.Click += async (_, _) =>
        {
            if (selector.SelectedItem is not AssetPackUpdateChoice choice || transfer != null ||
                _assetInstallActive) return;
            // Name the expected file so a saved archive for another pack isn't picked by mistake.
            var picker = new OpenFileDialog
            {
                Title = "Choose " + choice.Release.Archive.Filename,
                FileName = choice.Release.Archive.Filename,
                Filter = "MechWarrior 3 packs (*.mw3pack)|*.mw3pack"
            };
            if (picker.ShowDialog(window) != true) return;
            var started = ++operation;
            var installProgress = ProgressFor<PackInstallProgress>(started, ShowInstall);
            SetBusy(true);
            BeginInstall();
            status.Text = "Checking the archive…";
            try
            {
                var order = _settingsMgr.Current.ActivePacks.ToList();
                var pack = await Task.Run(() =>
                    service.InstallDownloaded(choice.Release.Id, picker.FileName, installProgress));
                operation++;
                Installed(choice, pack, order);
            }
            catch (Exception error)
            {
                operation++;
                status.Text = error.Message;
            }
            finally
            {
                EndInstall();
                SetBusy(false);
                ValidateGamePath();
            }
        };
        window.ShowDialog();
    }

    /// <summary>
    /// Measures the transfer rate over each display interval (at least 0.15 s) and smooths it, so the
    /// estimate neither jitters nor jumps when reports arrive in bursts.
    /// </summary>
    private sealed class TransferSpeed
    {
        private readonly Stopwatch _clock = Stopwatch.StartNew();
        private long _windowBytes = -1;
        private double _windowStartSeconds;
        public double BytesPerSecond { get; private set; }

        /// <summary>Returns true when a new interval has passed and the screen should update.</summary>
        public bool Sample(long bytes)
        {
            var now = _clock.Elapsed.TotalSeconds;
            // A restarted transfer starts again from a lower byte count; start measuring afresh.
            if (_windowBytes < 0 || bytes < _windowBytes)
            {
                _windowBytes = bytes;
                _windowStartSeconds = now;
                BytesPerSecond = 0;
                return true;
            }
            var elapsed = now - _windowStartSeconds;
            // Reports already arrive about every 0.2 s; a slightly shorter window keeps dispatch
            // jitter from dropping every other one.
            if (elapsed < 0.15) return false;
            var measured = (bytes - _windowBytes) / elapsed;
            BytesPerSecond = BytesPerSecond <= 0 ? measured : BytesPerSecond * 0.7 + measured * 0.3;
            _windowBytes = bytes;
            _windowStartSeconds = now;
            return true;
        }
    }

    private static void ShowTransfer(UpdateTransferProgress value, TransferSpeed speed, ProgressBar bar,
        TextBlock status)
    {
        if (value.Phase != "Downloading")
        {
            bar.IsIndeterminate = value.Phase == "Verifying";
            if (value.Phase == "Verifying") status.Text = "Checking the download against the signed catalog…";
            return;
        }
        if (!speed.Sample(value.Bytes) || value.Total <= 0) return;
        bar.IsIndeterminate = false;
        bar.Value = value.Bytes * 100.0 / value.Total;
        var rate = speed.BytesPerSecond >= 1024 ? $" · {FormatDownloadSize((long)speed.BytesPerSecond)}/s" : "";
        status.Text = $"Downloading {FormatDownloadSize(value.Bytes)} of {FormatDownloadSize(value.Total)}{rate}";
    }

    private static string FormatDownloadSize(long bytes)
    {
        const double Kilobyte = 1024;
        const double Megabyte = Kilobyte * 1024;
        const double Gigabyte = Megabyte * 1024;
        var culture = System.Globalization.CultureInfo.CurrentCulture;
        if (bytes >= Gigabyte) return (bytes / Gigabyte).ToString("F2", culture) + " GB";
        if (bytes >= Megabyte) return (bytes / Megabyte).ToString("F1", culture) + " MB";
        return (bytes / Kilobyte).ToString("F0", culture) + " KB";
    }

    private sealed record AssetPackUpdateChoice(AssetPackRelease Release, string Label);

    private void StopAssetPackUpdateChecks()
    {
        _assetUpdateTimer?.Stop();
        _assetUpdateCancellation?.Cancel();
    }
}
