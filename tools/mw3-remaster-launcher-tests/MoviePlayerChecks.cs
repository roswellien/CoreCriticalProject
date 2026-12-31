using System.IO;
using System.Windows;
using System.Windows.Threading;
using MW3RemasterLauncher;

/// <summary>
/// The launcher's movie player (#1304) on a file no decoder can play: the failure must reach the
/// window with text the user can act on. No movie is needed, and a Windows without Media
/// Foundation fails the same way, so this runs anywhere.
/// </summary>
static class MoviePlayerChecks
{
    public static void Run() => GraphicsSetupUiChecks.RunWithWpfApp(_ => ExecuteUi());

    public static void ExecuteUi()
    {
        var broken = Path.Combine(Path.GetTempPath(), "MoviePlayer-" + Guid.NewGuid().ToString("N") + ".mp4");
        File.WriteAllText(broken, "not a movie");
        var player = new MoviePlayer();
        var window = new Window
        {
            Content = player, Width = 320, Height = 240, ShowActivated = false, ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.Manual, Left = -10000
        };
        try
        {
            string reported = null;
            var waiting = new DispatcherFrame();
            var timeout = new DispatcherTimer { Interval = TimeSpan.FromSeconds(20) };
            timeout.Tick += (_, _) => waiting.Continue = false;
            player.Failed += message =>
            {
                reported = message;
                waiting.Continue = false;
            };
            player.Open(broken);
            window.Show();
            timeout.Start();
            Dispatcher.PushFrame(waiting);
            timeout.Stop();
            if (reported == null) throw new Exception("A movie that can't be played was not reported.");
            if (!reported.Contains(broken) || !reported.Contains("Media Feature Pack"))
                throw new Exception("The movie failure text lacks the file or the fix: " + reported);
        }
        finally
        {
            window.Close();
            player.Dispose();
            File.Delete(broken);
        }
        Console.WriteLine("Movie player failure check passed.");
    }
}
