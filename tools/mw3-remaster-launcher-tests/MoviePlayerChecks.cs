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
    /// <summary>A Windows N without its Media Feature Pack: Media Foundation says "not implemented".</summary>
    private sealed class PlayerWithoutMediaFoundation : MoviePlayer
    {
        protected override void StartEngine(nint window) => throw new NotImplementedException();
    }

    public static void Run() => GraphicsSetupUiChecks.RunWithWpfApp(_ => ExecuteUi());

    public static void ExecuteUi()
    {
        var folder = Directory.CreateTempSubdirectory("MoviePlayer-").FullName;
        try
        {
            var broken = Path.Combine(folder, "broken.mp4");
            File.WriteAllText(broken, "not a movie");
            var missing = Path.Combine(folder, "missing.mp4");
            CheckFailure(new PlayerWithoutMediaFoundation(), broken, "can't play movies");
            var hasMediaFoundation = File.Exists(Path.Combine(Environment.SystemDirectory, "mfplat.dll"));
            if (hasMediaFoundation)
            {
                CheckFailure(new MoviePlayer(), broken, "may be damaged");
                CheckFailure(new MoviePlayer(), missing, "could not open");
            }
        }
        finally { Directory.Delete(folder, recursive: true); }
        Console.WriteLine("Movie player failure checks passed.");
    }

    private static void CheckFailure(MoviePlayer player, string movie, string expectedText)
    {
        var window = new Window
        {
            Content = player, Width = 320, Height = 240, ShowActivated = false, ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.Manual, Left = -10000
        };
        try
        {
            string reported = null;
            player.Failed += message => reported = message;
            player.Open(movie);
            window.Show();
            WaitUntil(() => reported != null);
            CheckText(reported, movie, expectedText);

            // Play tries the movie again, so a failure that still holds is told again.
            reported = null;
            player.Play();
            WaitUntil(() => reported != null);
            CheckText(reported, movie, expectedText);
        }
        finally
        {
            window.Close();
            player.Dispose();
        }
    }

    private static void CheckText(string reported, string movie, string expectedText)
    {
        if (reported == null) throw new Exception("A movie that can't be played was not reported.");
        if (!reported.Contains(movie) || !reported.Contains(expectedText))
            throw new Exception($"The failure text lacks the file or \"{expectedText}\": {reported}");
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
