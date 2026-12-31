using System.IO;
using System.Windows;
using System.Windows.Threading;
using MW3RemasterLauncher;

/// <summary>
/// The launcher's movie player (#1304) when a movie can't be played: the failure must reach the
/// window with text the user can act on. No real movie is needed.
/// </summary>
static class MoviePlayerChecks
{
    private class CountingPlayer : MoviePlayer
    {
        public int EnginesStarted;

        protected override void StartEngine(nint target)
        {
            EnginesStarted++;
            base.StartEngine(target);
        }
    }

    /// <summary>A Windows N without its Media Feature Pack: Media Foundation says "not implemented".</summary>
    private sealed class PlayerWithoutMediaFoundation : CountingPlayer
    {
        protected override void StartEngine(nint target)
        {
            EnginesStarted++;
            throw new NotImplementedException();
        }
    }

    private const string EngineDidNotStart = "could not start its built-in video support";

    public static void Run() => GraphicsSetupUiChecks.RunWithWpfApp(_ => ExecuteUi());

    public static void ExecuteUi()
    {
        var folder = Directory.CreateTempSubdirectory("MoviePlayer-").FullName;
        try
        {
            var broken = Path.Combine(folder, "broken.mp4");
            File.WriteAllText(broken, "not a movie");
            var missing = Path.Combine(folder, "missing.mp4");
            CheckFailure(new PlayerWithoutMediaFoundation(), broken, EngineDidNotStart);
            if (EngineStarts(broken))
            {
                CheckFailure(new CountingPlayer(), broken, "may be damaged");
                CheckFailure(new CountingPlayer(), missing, "could not open");
                CheckLateFailureIsDropped(broken, missing);
            }
        }
        finally { Directory.Delete(folder, recursive: true); }
        Console.WriteLine("Movie player failure checks passed.");
    }

    private static bool EngineStarts(string movie)
    {
        var starts = false;
        WithWindow(new CountingPlayer(), reported =>
        {
            WaitUntil(() => reported.Count > 0);
            if (reported.Count == 0) throw new Exception("A movie that can't be played was not reported.");
            starts = !reported[0].Contains(EngineDidNotStart);
            if (!starts) Console.WriteLine("SKIPPED the movie engine's own errors: " + reported[0]);
        }, movie);
        return starts;
    }

    private static void CheckFailure(CountingPlayer player, string movie, string expectedText) =>
        WithWindow(player, reported =>
        {
            WaitUntil(() => reported.Count == 1);
            CheckText(reported, 1, movie, expectedText);
            // Play tries the movie again, so a failure that still holds is told again.
            player.Play();
            WaitUntil(() => reported.Count == 2);
            CheckText(reported, 2, movie, expectedText);
            if (player.EnginesStarted != 2) throw new Exception("Play did not load the failed movie again.");
        }, movie);

    // The first movie's error is waiting for the UI thread when the second is opened: only the
    // second one's may be told.
    private static void CheckLateFailureIsDropped(string first, string second)
    {
        using var firstErrorQueued = new ManualResetEventSlim();
        var uiThread = Environment.CurrentManagedThreadId;
        DispatcherHookEventHandler noteEngineCall = (_, _) =>
        {
            if (Environment.CurrentManagedThreadId != uiThread) firstErrorQueued.Set();
        };
        var hooks = Dispatcher.CurrentDispatcher.Hooks;
        hooks.OperationPosted += noteEngineCall;
        try
        {
            var player = new CountingPlayer();
            WithWindow(player, reported =>
            {
                // Waits without running the window's messages, so the error stays queued.
                if (!firstErrorQueued.Wait(TimeSpan.FromSeconds(20)))
                    throw new Exception("The engine reported nothing for a broken movie.");
                if (reported.Count > 0) throw new Exception("The first error was told too early for this check.");
                player.Open(second);
                WaitUntil(() => reported.Count > 0);
                CheckText(reported, 1, second, "could not open");
            }, first);
        }
        finally { hooks.OperationPosted -= noteEngineCall; }
    }

    private static void WithWindow(MoviePlayer player, Action<List<string>> check, string movie)
    {
        var window = new Window
        {
            Content = player, Width = 320, Height = 240, ShowActivated = false, ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.Manual, Left = -10000
        };
        try
        {
            var reported = new List<string>();
            player.Failed += reported.Add;
            player.Open(movie);
            window.Show();
            check(reported);
        }
        finally
        {
            window.Close();
            player.Dispose();
        }
    }

    private static void CheckText(List<string> reported, int count, string movie, string expectedText)
    {
        if (reported.Count != count)
            throw new Exception($"Expected {count} movie failures to be told, got {reported.Count}.");
        var text = reported[count - 1];
        if (!text.Contains(movie) || !text.Contains(expectedText))
            throw new Exception($"The failure text lacks the file or \"{expectedText}\": {text}");
    }

    // Runs the window's messages until the condition holds, for at most 20 seconds.
    private static void WaitUntil(Func<bool> condition)
    {
        var waiting = new DispatcherFrame();
        var giveUpAt = DateTime.UtcNow.AddSeconds(20);
        var poll = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(20) };
        poll.Tick += (_, _) => waiting.Continue = !condition() && DateTime.UtcNow < giveUpAt;
        poll.Start();
        Dispatcher.PushFrame(waiting);
        poll.Stop();
    }
}
