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

    /// <summary>Uses the legacy data root until a custom folder has been chosen.</summary>
    public static PackLibraryLocation Resolve(LauncherSettings settings, string dataRoot)
    {
        if (string.IsNullOrEmpty(settings.PackFolder))
        {
            return new PackLibraryLocation(dataRoot, false, true);
        }

        var root = settings.PackFolder.Trim();
        // A hand-edited relative or blank value would resolve against the working folder,
        // which could be the launcher's own folder. Treat it as missing so the startup
        // prompt names it instead of using it silently.
        if (!Path.IsPathFullyQualified(root) || IsDevicePath(root))
        {
            return new PackLibraryLocation(root, true, false);
        }

        try
        {
            root = Path.GetFullPath(root);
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
            return "Choose an ordinary folder path, such as D:\\Packs.";
        }

        try
        {
            var root = NormalizePath(path);
            if (root.Length > MaxRootLength)
            {
                return $"Choose a pack folder whose path is at most {MaxRootLength} characters long.";
            }

            PackStorage.EnsureNoLinks(root);
            if (IsAtOrInside(root, NormalizePath(applicationRoot)))
            {
                return "Choose a pack folder outside the launcher application folder.";
            }
            if (!string.IsNullOrEmpty(gamePath) && IsAtOrInside(root, NormalizePath(gamePath)))
            {
                return "Choose a pack folder outside the game folder.";
            }

            var normalizedDataRoot = NormalizePath(dataRoot);
            if (!SamePath(root, normalizedDataRoot) && IsAtOrInside(root, normalizedDataRoot))
            {
                return "Choose the data folder itself or a pack folder outside it.";
            }

            var normalizedCurrentRoot = NormalizePath(currentRoot);
            if (!SamePath(root, normalizedCurrentRoot) &&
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

    /// <summary>True for device paths (\\?\ and \\.\), which Windows does not normalise.</summary>
    private static bool IsDevicePath(string path)
    {
        return path.StartsWith(@"\\?\", StringComparison.Ordinal) ||
            path.StartsWith(@"\\.\", StringComparison.Ordinal);
    }

    private static string NormalizePath(string path)
    {
        return Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
    }

    private static bool SamePath(string first, string second)
    {
        return first.Equals(second, StringComparison.OrdinalIgnoreCase);
    }

    private static bool IsAtOrInside(string path, string parent)
    {
        var prefix = Path.EndsInDirectorySeparator(parent) ? parent : parent + Path.DirectorySeparatorChar;
        return SamePath(path, parent) || path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase);
    }
}
