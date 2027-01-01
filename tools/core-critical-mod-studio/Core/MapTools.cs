using System.IO;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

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
            return "Choose the Mech3AX folder first, with Tools › Set Mech3AX…";
        // Reading a map needs only the first one, but every export needs both.
        var missing = Converters.Where(name => !File.Exists(Path.Combine(folder, name))).ToList();
        return missing.Count == 0
            ? null
            : $"{folder} doesn't contain {string.Join(" and ", missing)}. "
                + "Choose the folder that holds Mech3AX's programs.";
    }

    /// <summary>
    /// The folders to read a map's base with. Throws with a message that says what to set up.
    /// </summary>
    public static MapToolFolders Find(ModStudioSettings settings, string launcherDataRoot,
        string cacheFolder, string installRoot)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (CheckMech3Ax(settings.Mech3Ax) is { } problem)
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
        return new MapToolFolders(game, settings.Mech3Ax!, cacheFolder);
    }
}
