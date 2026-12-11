using System.IO;

namespace MW3RemasterLauncher.Core;

/// <summary>A resolved library root; resolution never creates a missing folder.</summary>
public sealed record PackLibraryLocation(string Root, bool IsCustom, bool IsAvailable);

/// <summary>Resolves saved pack folders and validates choices before the caller creates them.</summary>
public static class PackLibrary
{
    // The runtime has no long-path support. 259 minus a 100-character root and
    // "\mods\" leaves 153 characters for <pack-id>\<file>; the longest seen is 121.
    public const int MaxRootLength = 100;

    private const string DevicePathRefusal = "Choose an ordinary folder path, such as D:\\Packs.";

    /// <summary>Uses the legacy data root until a custom folder has been chosen.</summary>
    public static PackLibraryLocation Resolve(LauncherSettings settings, string dataRoot)
    {
        // A value of only spaces cannot be shown or chosen again, so it counts as not set.
        if (string.IsNullOrWhiteSpace(settings.PackFolder))
        {
            return new PackLibraryLocation(dataRoot, false, true);
        }

        var root = settings.PackFolder.Trim();
        // A hand-edited relative value would resolve against the working folder, which
        // could be the launcher's own folder. Treat it as missing so the startup
        // prompt names it instead of using it silently.
        if (!Path.IsPathFullyQualified(root) || IsDevicePath(root))
        {
            return new PackLibraryLocation(root, true, false);
        }

        try
        {
            root = Path.GetFullPath(root);
            // Forward slashes can hide a device path until Windows has normalised it, and a
            // network share cannot be used either (see IsOnDriveLetter).
            if (IsDevicePath(root) || !IsOnDriveLetter(root))
            {
                return new PackLibraryLocation(root, true, false);
            }
            PackStorage.EnsureNoLinks(root);
            return new PackLibraryLocation(root, true, Directory.Exists(root));
        }
        catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException or
            ArgumentException or NotSupportedException)
        {
            return new PackLibraryLocation(root, true, false);
        }
    }

    /// <summary>Returns a player-facing refusal, or null; only a temporary write probe is created.</summary>
    public static string? ValidateChoice(string path, string dataRoot, string applicationRoot,
        string gamePath, string currentRoot)
    {
        if (string.IsNullOrWhiteSpace(path) || !Path.IsPathFullyQualified(path))
        {
            return "Choose a full path for the pack folder.";
        }
        if (IsDevicePath(path))
        {
            // Device paths skip Windows path normalisation, so the folder comparisons below
            // could not tell that one names the launcher, game or data folder.
            return DevicePathRefusal;
        }

        try
        {
            var root = NormalizePath(path);
            if (IsDevicePath(root))
            {
                return DevicePathRefusal;
            }
            if (!IsOnDriveLetter(root))
            {
                return "Choose a folder on a drive with a letter, such as D:\\Packs. Network shares " +
                    "(\\\\server\\share) cannot be used.";
            }
            if (root.Length > MaxRootLength)
            {
                return $"Choose a pack folder whose path is at most {MaxRootLength} characters long.";
            }

            PackStorage.EnsureNoLinks(root);
            if (IsAtOrInside(root, NormalizePath(applicationRoot)))
            {
                return "Choose a pack folder outside the launcher application folder.";
            }
            // The saved game folder and the current pack folder can hold a damaged or
            // hand-edited value. Such a value names no real folder, so there is nothing to
            // compare with, and it must not make every choice fail.
            if (TryNormalizeSavedPath(gamePath, out var normalizedGamePath) &&
                IsAtOrInside(root, normalizedGamePath))
            {
                return "Choose a pack folder outside the game folder.";
            }

            var normalizedDataRoot = NormalizePath(dataRoot);
            if (!SamePath(root, normalizedDataRoot) && IsAtOrInside(root, normalizedDataRoot))
            {
                return "Choose the data folder itself or a pack folder outside it.";
            }

            if (TryNormalizeSavedPath(currentRoot, out var normalizedCurrentRoot) &&
                !SamePath(root, normalizedCurrentRoot) &&
                (IsAtOrInside(root, normalizedCurrentRoot) || IsAtOrInside(normalizedCurrentRoot, root)))
            {
                return "Choose a pack folder that neither contains nor is inside the current pack folder.";
            }

            var existingParent = root;
            while (!Directory.Exists(existingParent))
            {
                if (File.Exists(existingParent))
                {
                    return "A file blocks the chosen pack folder. Choose another folder.";
                }
                existingParent = Path.GetDirectoryName(existingParent);
                if (existingParent == null)
                {
                    return "The pack folder has no available parent folder.";
                }
            }

            // Probe the nearest existing parent rather than creating the chosen folder
            // before the player has confirmed the change. The probe is a folder with a file
            // in it, because that is what the launcher will create: a standard user may
            // create folders in a drive root such as C:\ but not files.
            var probeFolder = Path.Combine(existingParent, ".pack-write-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(probeFolder);
            try
            {
                var probeFile = Path.Combine(probeFolder, "probe");
                using var probe = new FileStream(probeFile, FileMode.CreateNew, FileAccess.Write,
                    FileShare.None, 1, FileOptions.DeleteOnClose);
                probe.WriteByte(0);
            }
            finally
            {
                Directory.Delete(probeFolder, recursive: true);
            }
            return null;
        }
        catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException or
            ArgumentException or NotSupportedException or System.Security.SecurityException)
        {
            return "The pack folder cannot be used. " + error.Message;
        }
    }

    /// <summary>Builds the game's store inside the selected library layout.</summary>
    public static string ModsRoot(string packLibraryRoot, string gameId)
    {
        return Path.GetFullPath(Path.Combine(GameCatalog.PackBase(packLibraryRoot, gameId), "mods"));
    }

    /// <summary>Keeps the legacy root represented by an empty setting.</summary>
    public static string NormalizeForSettings(string path, string dataRoot)
    {
        var root = NormalizePath(path);
        if (SamePath(root, NormalizePath(dataRoot)))
        {
            return string.Empty;
        }
        return root;
    }

    /// <summary>
    /// True when any game's store in the library has an installed pack. A library that
    /// cannot be read counts as holding packs, so callers never treat it as safe to leave.
    /// </summary>
    public static bool HasInstalledPack(string packLibraryRoot)
    {
        try
        {
            foreach (var game in GameCatalog.Games)
            {
                var modsRoot = ModsRoot(packLibraryRoot, game.Id);
                if (!Directory.Exists(modsRoot)) continue;
                foreach (var packDirectory in Directory.EnumerateDirectories(modsRoot))
                {
                    // Names starting with a dot are staging and rollback copies, not installed packs.
                    var isStorageFolder = Path.GetFileName(packDirectory).StartsWith('.');
                    if (!isStorageFolder && File.Exists(Path.Combine(packDirectory, "pack.json"))) return true;
                }
            }
            return false;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            return true;
        }
    }

    /// <summary>True when two full paths name the same folder, ignoring case and a trailing slash.</summary>
    public static bool IsSameFolder(string first, string second)
    {
        return SamePath(NormalizePath(first), NormalizePath(second));
    }

    /// <summary>
    /// True for device paths, which Windows does not normalise: \\?\, \\.\ and \??\, written
    /// with either kind of slash.
    /// </summary>
    private static bool IsDevicePath(string path)
    {
        var withBackslashes = path.Replace('/', '\\');
        return withBackslashes.StartsWith(@"\\?\", StringComparison.Ordinal) ||
            withBackslashes.StartsWith(@"\\.\", StringComparison.Ordinal) ||
            withBackslashes.StartsWith(@"\??\", StringComparison.Ordinal);
    }

    /// <summary>Refuses device spellings that would bypass ordinary folder comparisons.</summary>
    public static void RequireOrdinaryPath(string path)
    {
        if (IsDevicePath(path)) throw new IOException(DevicePathRefusal);
    }

    /// <summary>
    /// True for a path that starts with a drive letter, such as D:\Packs. The game launch
    /// script (tools/remaster-launcher/mw3_re_launch.py, _windows_path) accepts only such
    /// paths, so a pack folder on a network share would install packs that cannot be played.
    /// </summary>
    private static bool IsOnDriveLetter(string normalizedPath)
    {
        return normalizedPath.Length >= 3 && char.IsAsciiLetter(normalizedPath[0]) &&
            normalizedPath[1] == ':' && normalizedPath[2] == Path.DirectorySeparatorChar;
    }

    /// <summary>
    /// Normalises a path read from saved settings. Returns false when the value is blank,
    /// relative, a device path or not a valid path at all.
    /// </summary>
    private static bool TryNormalizeSavedPath(string? savedPath, out string normalized)
    {
        normalized = string.Empty;
        if (string.IsNullOrWhiteSpace(savedPath) || !Path.IsPathFullyQualified(savedPath) ||
            IsDevicePath(savedPath))
        {
            return false;
        }

        try
        {
            normalized = NormalizePath(savedPath);
            return !IsDevicePath(normalized);
        }
        catch (Exception error) when (error is ArgumentException or NotSupportedException or IOException)
        {
            return false;
        }
    }

    private static string NormalizePath(string path)
    {
        return Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
    }

    private static bool SamePath(string first, string second)
    {
        return first.Equals(second, StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>Compares normalized absolute paths, including equality and directory boundaries.</summary>
    public static bool IsAtOrInside(string path, string parent)
    {
        var prefix = Path.EndsInDirectorySeparator(parent) ? parent : parent + Path.DirectorySeparatorChar;
        return SamePath(path, parent) || path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase);
    }
}
