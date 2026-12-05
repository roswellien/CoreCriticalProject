using System.IO;
using System.Reflection;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using MW3RemasterLauncher;
using MW3RemasterLauncher.Core;

internal static class BenchmarkUiChecks
{
    public static void Run()
    {
        var root = Path.Combine(Path.GetTempPath(), "MW3 benchmark UI " + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        Exception failure = null!;
        var thread = new Thread(() =>
        {
            var app = new App(false) { ShutdownMode = ShutdownMode.OnExplicitShutdown };
            app.InitializeComponent();
            var window = new MainWindow(root) { ShowActivated = false, ShowInTaskbar = false, Left = -10000 };
            // Keep startup networking and game discovery out of this async presentation check.
            window.Dispatcher.BeginInvoke(new Action(async () =>
            {
                var flags = BindingFlags.Instance | BindingFlags.NonPublic;
                var show = typeof(MainWindow).GetMethod("ShowBenchmarkHistoryAsync", flags)!;
                Task Load(Func<Task<IReadOnlyList<BenchmarkReport>>> loader) =>
                    (Task)show.Invoke(window, new object[] { loader })!;
                var dialogOpened = false;
                var dismissUnexpectedDialog = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(25) };
                dismissUnexpectedDialog.Tick += (_, _) =>
                {
                    foreach (var dialog in app.Windows.OfType<BenchmarkHistoryWindow>().ToArray())
                    {
                        dialogOpened = true;
                        dialog.Close();
                    }
                };
                dismissUnexpectedDialog.Start();
                try
                {
                    var startup = typeof(MainWindow).GetMethod("MainWindow_Loaded", flags)!;
                    window.Loaded -= (RoutedEventHandler)startup.CreateDelegate(typeof(RoutedEventHandler), window);
                    window.Show(); // WPF requires a shown owner before opening its History dialog.
                    var pending = new TaskCompletionSource<IReadOnlyList<BenchmarkReport>>();
                    var history = Load(() => pending.Task);
                    var duplicateLoaded = false;
                    await Load(() => { duplicateLoaded = true; return pending.Task; });
                    if (duplicateLoaded) throw new Exception("History allowed overlapping disk loads");

                    // Exercise the actual Run handler: this authored install has no benchmark
                    // coordinator, so the run starts and ends before the History read completes.
                    var revision = typeof(MainWindow).GetField("_benchmarkRunRevision", flags)!;
                    var before = (int)revision.GetValue(window)!;
                    ((Button)window.FindName("BtnRunBenchmark")).RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                    if ((int)revision.GetValue(window)! == before) throw new Exception("Benchmark did not start");
                    pending.SetResult(Array.Empty<BenchmarkReport>());
                    await history.WaitAsync(TimeSpan.FromSeconds(5));
                    if (dialogOpened)
                        throw new Exception("Stale History opened after benchmark startup");

                    pending = new TaskCompletionSource<IReadOnlyList<BenchmarkReport>>();
                    history = Load(() => pending.Task);
                    typeof(MainWindow).GetField("_nativeSessionActive", flags)!.SetValue(window, true);
                    pending.SetResult(Array.Empty<BenchmarkReport>());
                    await history.WaitAsync(TimeSpan.FromSeconds(5));
                    if (dialogOpened)
                        throw new Exception("History interrupted an active native session");
                    typeof(MainWindow).GetField("_nativeSessionActive", flags)!.SetValue(window, false);

                    pending = new TaskCompletionSource<IReadOnlyList<BenchmarkReport>>();
                    history = Load(() => pending.Task);
                    typeof(MainWindow).GetMethod("RefreshBenchmarkCard", flags)!.Invoke(window, null);
                    typeof(MainWindow).GetMethod("ShowBenchmarkReport", flags)!.Invoke(window, new object[] { null! });
                    pending.SetResult(Array.Empty<BenchmarkReport>());
                    await history.WaitAsync(TimeSpan.FromSeconds(5));
                    if (!dialogOpened)
                        throw new Exception("Card refresh discarded the requested History dialog");
                }
                catch (Exception error) { failure = error; }
                finally
                {
                    dismissUnexpectedDialog.Stop();
                    foreach (Window open in app.Windows.Cast<Window>().ToArray()) open.Close();
                    window.Close();
                    app.Shutdown();
                }
            }));
            app.Run();
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        thread.Join();
        Directory.Delete(root, recursive: true);
        if (failure != null) throw failure;
        Console.WriteLine("Benchmark WPF delayed History checks passed.");
    }
}
