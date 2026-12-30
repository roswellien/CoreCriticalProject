using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using MW3RemasterLauncher.Core;

/// <summary>
/// Finding, reading and deleting saved screenshots, on authored images in a temporary folder.
/// </summary>
internal static class PhotoLibraryChecks
{
    internal const int PhotoWidth = 640;
    internal const int PhotoHeight = 360;
    private const byte PixelValue = 0x80;
    internal static readonly DateTime FirstSaved = new(2026, 12, 30, 12, 0, 0, DateTimeKind.Utc);

    public static void Run()
    {
        var root = Directory.CreateTempSubdirectory("MW3 photo checks ").FullName;
        try
        {
            CheckListing(Path.Combine(root, "listing"));
            CheckLinksAreSkipped(Path.Combine(root, "links"));
            CheckLoading(Path.Combine(root, "loading"));
            CheckDeleting(Path.Combine(root, "deleting"));
            CheckNextLaunchFolder(Path.Combine(root, "next launch"));
            CheckPhotoKeys();
        }
        finally { Directory.Delete(root, recursive: true); }
        Console.WriteLine("Photo listing, loading and delete checks passed.");
    }

    private static void CheckListing(string dataRoot)
    {
        var library = new PhotoLibrary(dataRoot);
        Check(library.List().Count == 0, "A missing profiles folder should mean no photos");

        var standard = ScreenshotsFolder(dataRoot, NativeGameRunner.ProfileId);
        var modular = ScreenshotsFolder(dataRoot, "modular-content");
        var profiles = NativeGameRunner.ProfilesRoot(dataRoot);
        Directory.CreateDirectory(Path.Combine(profiles, "never-played"));
        var oldest = WritePhoto(standard, "z-oldest.png", FirstSaved);
        var sameTimeA = WritePhoto(modular, "a-same-time.png", FirstSaved.AddMinutes(1));
        var sameTimeB = WritePhoto(modular, "b-same-time.png", FirstSaved.AddMinutes(1));
        var newest = WritePhoto(standard, "a-newest.png", FirstSaved.AddMinutes(2));
        // None of these is a finished photo of this profile.
        WritePhoto(standard, "unfinished.tmp", FirstSaved);
        File.WriteAllText(Path.Combine(standard, "notes.txt"), "authored text");
        WritePhoto(Path.Combine(standard, "sub-folder"), "nested.png", FirstSaved);

        var listed = library.List().Select(photo => photo.Path).ToArray();
        Check(listed.SequenceEqual([newest, sameTimeA, sameTimeB, oldest]),
            "Wrong photos or order: " + string.Join(", ", listed.Select(Path.GetFileName)));

        var before = library.List();
        var unchanged = library.List();
        Check(before.SequenceEqual(unchanged), "An unchanged folder should give equal entries");
        File.SetLastWriteTimeUtc(oldest, FirstSaved.AddMinutes(-1));
        var after = library.List();
        Check(!before.SequenceEqual(after), "A rewritten photo should give a different entry");
    }

    private static void CheckLinksAreSkipped(string dataRoot)
    {
        var outside = Path.Combine(dataRoot, "outside");
        WritePhoto(Path.Combine(outside, PhotoLibrary.FolderName), "private.png", FirstSaved);
        var kept = WritePhoto(ScreenshotsFolder(dataRoot, "real"), "kept.png", FirstSaved);

        var profiles = NativeGameRunner.ProfilesRoot(dataRoot);
        var linkedProfile = Path.Combine(profiles, "linked-profile");
        var linkedFolder = ScreenshotsFolder(dataRoot, "linked-screenshots");
        Directory.CreateDirectory(Path.GetDirectoryName(linkedFolder)!);
        CreateJunction(linkedProfile, outside);
        CreateJunction(linkedFolder, Path.Combine(outside, PhotoLibrary.FolderName));

        var listed = new PhotoLibrary(dataRoot).List().Select(photo => photo.Path).ToArray();
        // Windows refuses to remove a junction as part of a recursive delete, so remove them here.
        Directory.Delete(linkedProfile);
        Directory.Delete(linkedFolder);
        Check(listed.SequenceEqual([kept]), "A linked folder led the library outside the profiles");
    }

    private static void CheckLoading(string dataRoot)
    {
        var folder = ScreenshotsFolder(dataRoot, NativeGameRunner.ProfileId);
        var path = WritePhoto(folder, "photo.png", FirstSaved);
        var damagedPath = Path.Combine(folder, "damaged.png");
        var damagedBytes = File.ReadAllBytes(path);
        File.WriteAllBytes(damagedPath, damagedBytes[..40]);
        File.WriteAllText(Path.Combine(folder, "not-an-image.png"), "authored text");
        File.WriteAllBytes(Path.Combine(folder, "empty.png"), []);

        foreach (var photo in new PhotoLibrary(dataRoot).List())
        {
            // Loading must not fail because another program, such as the game, has the file open.
            using var otherProgram = new FileStream(photo.Path, FileMode.Open, FileAccess.ReadWrite,
                FileShare.ReadWrite | FileShare.Delete);
            var preview = PhotoLibrary.LoadPreview(photo);
            var full = PhotoLibrary.LoadFull(photo);
            otherProgram.Dispose();
            if (photo.Path != path)
            {
                var isRefused = preview == null && full == null;
                Check(isRefused, "Showed an unreadable photo: " + photo.Path);
                continue;
            }
            Check(preview is { PixelWidth: 320, PixelHeight: 180, IsFrozen: true },
                "Wrong preview size");
            Check(full is { PixelWidth: PhotoWidth, PixelHeight: PhotoHeight, IsFrozen: true },
                "Wrong full size");
            File.Delete(path);
            var firstPixel = new byte[4];
            full.CopyPixels(new Int32Rect(0, 0, 1, 1), firstPixel, stride: 4, offset: 0);
            Check(firstPixel.All(value => value == PixelValue),
                "The photo wasn't fully read before its file went");
            Check(PhotoLibrary.LoadFull(photo) == null, "A photo that is gone should load as null");
        }
    }

    private static void CheckDeleting(string dataRoot)
    {
        var folder = ScreenshotsFolder(dataRoot, NativeGameRunner.ProfileId);
        WritePhoto(folder, "delete-me.png", FirstSaved);
        var keep = WritePhoto(folder, "keep-me.png", FirstSaved);
        var recycled = new List<string>();
        var actions = new PhotoFileActions
        {
            Recycle = (path, _) => { recycled.Add(path); File.Delete(path); return true; }
        };
        var library = new PhotoLibrary(dataRoot);
        var target = library.List().Single(photo => photo.Path != keep);

        Check(library.Delete(target, actions, owner: null), "Delete reported a cancel");
        Check(recycled.SequenceEqual([target.Path]) && File.Exists(keep),
            "Delete removed the wrong file");

        var outsidePath = WritePhoto(dataRoot, "outside.png", FirstSaved);
        var outside = new PhotoEntry(outsidePath, FirstSaved, Length: 1);
        foreach (var refused in new[] { target, outside })
        {
            try
            {
                library.Delete(refused, actions, owner: null);
                throw new Exception("Delete accepted an unlisted file: " + refused.Path);
            }
            catch (FileNotFoundException) { }
        }
        Check(recycled.Count == 1, "A refused delete still reached the Recycle Bin");
    }

    private static void CheckNextLaunchFolder(string dataRoot)
    {
        var profiles = NativeGameRunner.ProfilesRoot(dataRoot);
        var cases = new[]
        {
            (ContentProfile: "", Folder: NativeGameRunner.ProfileId),
            (ContentProfile: Path.Combine(dataRoot, "my-mods.json"), Folder: "my-mods")
        };
        foreach (var (contentProfile, folder) in cases)
        {
            var settings = new LauncherSettings { ModularContentProfile = contentProfile };
            var actual = NativeGameRunner.NextLaunchWriteDirectory(settings, dataRoot);
            Check(actual == Path.Combine(profiles, folder),
                "Wrong save folder for the next launch: " + actual);

            var screenshots = ScreenshotsFolder(dataRoot, folder);
            var before = PhotoLibrary.FindNextLaunchFolder(settings, dataRoot);
            Check(before == null && !Directory.Exists(screenshots),
                "Looking for the screenshots folder should not create it");
            Directory.CreateDirectory(screenshots);
            Check(PhotoLibrary.FindNextLaunchFolder(settings, dataRoot) == screenshots,
                "Didn't find the next launch's screenshots folder");
        }
    }

    // Ctrl+F1 and F8
    internal static PhotoHotkeys CustomKeys => new() { Photo = 0x23b, Screenshot = 0x42 };

    private static void CheckPhotoKeys()
    {
        var custom = CustomKeys;
        var untouched = new PhotoHotkeys();
        var customKeys = (ControlKeys.Label(custom.Photo), ControlKeys.Label(custom.Screenshot));
        var gameDefaults = ("F11", "F9");
        var cases = new[]
        {
            (Saved: untouched, Modular: false, RuntimeReads: false, gameDefaults, NoteSays: ""),
            (Saved: untouched, Modular: true, RuntimeReads: true, gameDefaults, NoteSays: ""),
            (Saved: custom, Modular: false, RuntimeReads: true, customKeys, NoteSays: ""),
            (Saved: custom, Modular: false, RuntimeReads: false, gameDefaults, NoteSays: "runtime"),
            (Saved: custom, Modular: true, RuntimeReads: true, gameDefaults, NoteSays: "modular")
        };
        foreach (var (saved, modular, runtimeReads, expectedKeys, noteSays) in cases)
        {
            var guide = PhotoKeyGuide.Resolve(saved, modular, runtimeReads);
            var rightNote = noteSays == "" ? guide.Note == "" : guide.Note.Contains(noteSays);
            Check((guide.PhotoModeKey, guide.ScreenshotKey) == expectedKeys && rightNote,
                $"Wrong photo keys (modular {modular}, runtime reads {runtimeReads}): {guide}");
        }
    }

    internal static string ScreenshotsFolder(string dataRoot, string profile) =>
        Path.Combine(NativeGameRunner.ProfilesRoot(dataRoot), profile, PhotoLibrary.FolderName);

    internal static string WritePhoto(string folder, string name, DateTime savedUtc)
    {
        Directory.CreateDirectory(folder);
        var path = Path.Combine(folder, name);
        const int bytesPerPixel = 4;
        var pixels = new byte[PhotoWidth * PhotoHeight * bytesPerPixel];
        Array.Fill(pixels, PixelValue);
        var encoder = new PngBitmapEncoder();
        var image = BitmapSource.Create(PhotoWidth, PhotoHeight, dpiX: 96, dpiY: 96,
            PixelFormats.Bgra32, palette: null, pixels, stride: PhotoWidth * bytesPerPixel);
        encoder.Frames.Add(BitmapFrame.Create(image));
        using (var file = File.Create(path)) encoder.Save(file);
        File.SetLastWriteTimeUtc(path, savedUtc);
        return path;
    }

    // A junction, unlike a symbolic link, needs no administrator rights.
    private static void CreateJunction(string link, string target)
    {
        string[] arguments = ["/c", "mklink", "/J", link, target];
        var start = new ProcessStartInfo("cmd.exe", arguments)
        {
            CreateNoWindow = true,
            RedirectStandardOutput = true
        };
        using var process = Process.Start(start)!;
        process.WaitForExit();
        if (process.ExitCode != 0)
            throw new IOException("Could not create a test junction: " + link);
    }

    internal static void Check(bool value, string message)
    {
        if (!value) throw new Exception(message);
    }
}
