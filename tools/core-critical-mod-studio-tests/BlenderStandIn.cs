using System.Diagnostics;
using System.Globalization;
using System.IO;

/// <summary>
/// Lets this program stand in for Blender where a check only needs a Blender that is busy. The
/// fitter starts it like the real one; it says that it runs, then waits to be stopped.
/// </summary>
internal static class BlenderStandIn
{
    private const string ProcessFile = "stand-in.pid";

    // Should a check fail to stop it, it ends by itself.
    private static readonly TimeSpan LongestWait = TimeSpan.FromMinutes(2);

    public static bool IsCalled(string[] args) =>
        args.Length > 2 && args[0] == "--factory-startup" && args.Contains("--background");

    public static int Run(string[] args)
    {
        // The fitter's last two arguments are its question and where the answer should go.
        string folder = Path.GetDirectoryName(args[^2])!;
        string unfinished = Path.Combine(folder, ProcessFile + ".part");
        File.WriteAllText(
            unfinished, Environment.ProcessId.ToString(CultureInfo.InvariantCulture));
        // Renaming last means that nobody reads a half-written number.
        File.Move(unfinished, Path.Combine(folder, ProcessFile));
        Thread.Sleep(LongestWait);
        return 1;
    }

    /// <summary>
    /// The running stand-in that a fitter started below a folder, or null if the fit ended first.
    /// </summary>
    public static async Task<Process?> FindAsync(
        string fitFolder, Func<bool> isFitting, TimeSpan timeout)
    {
        var deadline = DateTime.UtcNow + timeout;
        while (isFitting() && DateTime.UtcNow < deadline)
        {
            string? file = Directory.Exists(fitFolder)
                ? Directory.EnumerateFiles(
                    fitFolder, ProcessFile, SearchOption.AllDirectories).FirstOrDefault()
                : null;
            if (file is not null)
                return Process.GetProcessById(
                    int.Parse(File.ReadAllText(file), CultureInfo.InvariantCulture));
            await Task.Delay(25);
        }
        return null;
    }
}
