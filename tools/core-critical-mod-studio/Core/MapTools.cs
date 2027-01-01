using System.IO;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>The Mech3AX folder to use, or why there is none.</summary>
public sealed record Mech3AxChoice(string? Folder, string? Problem);

/// <summary>Finds the folders that the map commands need on this computer.</summary>
public static class MapTools
{
    private static readonly string[] Converters = ["unzbd.exe", "rezbd.exe"];

    public static string CacheFolder =>
        Path.Combine(LauncherPaths.DataRoot, "ModStudio", "cache");

    /// <summary>Why a folder can't be used as the Mech3AX folder, or null when it can.</summary>
    public static string? CheckMech3Ax(string? folder)
    {
        if (string.IsNullOrWhiteSpace(folder))
            return "Choose the Mech3AX folder first, with File › Set Mech3AX…";
        // Reading a map needs only the first one, but every export needs both.
        var missing = MissingConverters(folder);
        return missing.Count == 0
            ? null
            : $"{folder} doesn't contain {string.Join(" and ", missing)}. "
                + "Choose the folder that holds Mech3AX's programs.";
    }

    private static List<string> MissingConverters(string folder) =>
        Converters.Where(name => !File.Exists(Path.Combine(folder, name))).ToList();

    /// <summary>
    /// The Mech3AX folder to use. A folder the user set wins; without one, the copy shipped
    /// with the Mod Tools is used while it is complete. A set folder that lost its programs
    /// is reported in plain words and never silently replaced by the shipped copy.
    /// </summary>
    public static Mech3AxChoice ResolveMech3Ax(ModStudioSettings settings, string? shippedPath)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (!string.IsNullOrWhiteSpace(settings.Mech3Ax))
        {
            var missing = MissingConverters(settings.Mech3Ax);
            return missing.Count == 0
                ? new Mech3AxChoice(settings.Mech3Ax, null)
                : new Mech3AxChoice(null,
                    $"{settings.Mech3Ax} no longer contains {string.Join(" and ", missing)}. "
                    + "Choose a working folder with File › Set Mech3AX…; the shipped copy is "
                    + "used only while no folder is set.");
        }
        if (!string.IsNullOrWhiteSpace(shippedPath) && MissingConverters(shippedPath).Count == 0)
            return new Mech3AxChoice(shippedPath, null);
        // A development checkout without the shipped folder keeps the old message.
        return new Mech3AxChoice(null, CheckMech3Ax(null));
    }

    /// <summary>
    /// The folders to read a map's base with. Throws with a message that says what to set up.
    /// </summary>
    public static MapToolFolders Find(ModStudioSettings settings, string launcherDataRoot,
        string cacheFolder, string installRoot, string? shippedMech3Ax = null)
    {
        ArgumentNullException.ThrowIfNull(settings);
        var mech3Ax = ResolveMech3Ax(settings, shippedMech3Ax);
        if (mech3Ax.Problem is { } problem)
            throw new InvalidDataException(problem);
        string game;
        try
        {
            game = LauncherSettingsSnapshot.ResolveStock(
                LauncherSettingsSnapshot.Load(launcherDataRoot));
        }
        catch (Exception error) when (error is IOException or InvalidDataException)
        {
            throw new InvalidDataException("Studio needs your original MechWarrior 3 to show the "
                + "ground. Choose its folder in the Core Critical launcher, then try again. "
                + error.Message, error);
        }
        ExportSource.RequireUnlinkedPath(cacheFolder, allowMissing: true);
        var install = Path.TrimEndingDirectorySeparator(Path.GetFullPath(installRoot));
        if (PackLibrary.IsAtOrInside(Path.GetFullPath(cacheFolder), install))
            throw new IOException("The map cache can't be inside the launcher's folder.");
        return new MapToolFolders(game, mech3Ax.Folder!, cacheFolder);
    }
}
