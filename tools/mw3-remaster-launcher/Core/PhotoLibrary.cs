using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Media.Imaging;

namespace MW3RemasterLauncher.Core;

/// <summary>
/// One saved screenshot. Two entries are equal only while the file is unchanged, so the gallery
/// can tell a rewritten photo from one it already shows.
/// </summary>
public sealed record PhotoEntry(string Path, DateTime SavedUtc, long Length);

/// <summary>
/// The screenshots MW3-RE has saved, across the standard profile and every modular content
/// profile. The game owns the folders; this class never creates one.
/// </summary>
public sealed class PhotoLibrary
{
    public const string FolderName = "screenshots";

    /// <summary>
    /// Where the next game would save photos, or null when no photo has been saved there yet.
    /// </summary>
    public static string? FindNextLaunchFolder(LauncherSettings settings, string dataRoot)
    {
        var writeDirectory = NativeGameRunner.NextLaunchWriteDirectory(settings, dataRoot);
        var folder = Path.Combine(writeDirectory, FolderName);
        return Directory.Exists(folder) ? folder : null;
    }

    private const int PreviewPixelWidth = 320;

    private readonly string profilesRoot;

    public PhotoLibrary(string dataRoot) =>
        profilesRoot = NativeGameRunner.ProfilesRoot(dataRoot);

    /// <summary>Every photo, newest first, then in path order.</summary>
    public IReadOnlyList<PhotoEntry> List()
    {
        var photos = new List<PhotoEntry>();
        var root = new DirectoryInfo(profilesRoot);
        var profiles = ReadFolder(root, folder => folder.GetDirectories());
        foreach (var profile in profiles)
        {
            // The runtime writes a .tmp file and renames it when complete, so a .png is finished.
            var files = ReadFolder(profile, FindScreenshots);
            photos.AddRange(files
                .Select(file => new PhotoEntry(file.FullName, file.LastWriteTimeUtc, file.Length)));
        }
        return photos.OrderByDescending(photo => photo.SavedUtc)
            .ThenBy(photo => photo.Path, StringComparer.OrdinalIgnoreCase)
            .ToArray();
    }

    /// <summary>A small copy for a tile, or null when the file can't be shown.</summary>
    public static BitmapSource? LoadPreview(PhotoEntry photo) => Load(photo, PreviewPixelWidth);

    /// <summary>The photo at its own size, or null when the file can't be shown.</summary>
    public static BitmapSource? LoadFull(PhotoEntry photo) => Load(photo, pixelWidth: 0);

    /// <summary>
    /// Send a photo to the Recycle Bin. Only a path this library still lists is accepted, so no
    /// file outside the profiles' screenshot folders can be deleted from here.
    /// </summary>
    /// <returns>False when the player cancelled Windows' own permanent-delete warning.</returns>
    public bool Delete(PhotoEntry photo, PhotoFileActions actions, Window? owner)
    {
        var isListed = List().Any(listed =>
            string.Equals(listed.Path, photo.Path, StringComparison.OrdinalIgnoreCase));
        if (!isListed)
            throw new FileNotFoundException("This photo is no longer in the screenshots folder.");
        return actions.Recycle(photo.Path, owner);
    }

    private static FileInfo[] FindScreenshots(DirectoryInfo profile)
    {
        var folder = new DirectoryInfo(Path.Combine(profile.FullName, FolderName));
        if (!folder.Exists || IsLink(profile) || IsLink(folder)) return [];
        return folder.GetFiles("*.png").Where(file => !IsLink(file)).ToArray();
    }

    // A missing or unreadable folder counts as empty, so one bad profile doesn't hide the others.
    private static T[] ReadFolder<T>(DirectoryInfo folder, Func<DirectoryInfo, T[]> read)
    {
        try
        {
            return folder.Exists ? read(folder) : [];
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            return [];
        }
    }

    // A link could lead deletes out of the launcher's own data.
    private static bool IsLink(FileSystemInfo item) =>
        item.Attributes.HasFlag(FileAttributes.ReparsePoint);

    private static BitmapSource? Load(PhotoEntry photo, int pixelWidth)
    {
        try
        {
            // The game may be saving and Explorer or a delete may be using the same folder.
            using var file = new FileStream(photo.Path, FileMode.Open, FileAccess.Read,
                FileShare.ReadWrite | FileShare.Delete);
            var image = new BitmapImage();
            image.BeginInit();
            image.CacheOption = BitmapCacheOption.OnLoad; // decode now, so the file can be closed
            image.DecodePixelWidth = pixelWidth; // 0 keeps the photo's own size
            image.StreamSource = file;
            image.EndInit();
            image.Freeze(); // decoded on a background thread, shown on the UI thread
            return image;
        }
        catch (Exception error) when (IsUnreadableImage(error))
        {
            return null;
        }
    }

    // WPF reports a damaged image with any of these, depending on where the damage is.
    private static bool IsUnreadableImage(Exception error) =>
        error is IOException or UnauthorizedAccessException or NotSupportedException
            or FormatException or ArgumentException or OverflowException
            or InvalidOperationException or COMException;
}
