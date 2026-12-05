using System.IO;
using System.Security.AccessControl;
using System.Security.Principal;
using MW3RemasterLauncher.Core;
using MW3RemasterLauncherTests;

static class PackLibraryChecks
{
    public static void Run()
    {
        var root = Path.Combine(Path.GetTempPath(), "PL-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            CheckResolution(root);
            CheckSuggestions(root);
            CheckChoices(root);
            CheckNormalization(root);
            Console.WriteLine("Pack library resolution, folder choice and normalization checks passed.");
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    private static void CheckResolution(string root)
    {
        var dataRoot = Path.Combine(root, "data");
        var settings = new LauncherSettings();
        Assert(settings.PackFolder == string.Empty, "PackFolder did not default to empty.");
        Assert(PackLibrary.Resolve(settings, dataRoot) == new PackLibraryLocation(dataRoot, false, true),
            "Empty setting did not resolve to the available legacy root.");
        Assert(!Directory.Exists(dataRoot), "Legacy resolution created a folder.");

        var customRoot = Path.Combine(root, "custom");
        Directory.CreateDirectory(customRoot);
        settings.PackFolder = Path.Combine(customRoot, "..", "custom");
        Assert(PackLibrary.Resolve(settings, dataRoot) == new PackLibraryLocation(customRoot, true, true),
            "Existing custom setting did not resolve to its full path.");

        var missingRoot = Path.Combine(root, "missing", "packs");
        settings.PackFolder = missingRoot;
        Assert(PackLibrary.Resolve(settings, dataRoot) == new PackLibraryLocation(missingRoot, true, false),
            "Missing custom folder was available.");
        Assert(!Directory.Exists(Path.GetDirectoryName(missingRoot)), "Custom resolution created a folder.");
        Directory.Delete(customRoot);
    }

    private static void CheckSuggestions(string root)
    {
        var library = Path.Combine(root, "Core Critical");
        var standardApplication = Path.Combine(library, "Launcher");
        Assert(LauncherPaths.SuggestedPackDirectory(standardApplication) == Path.Combine(library, "Packs"),
            "Standard installation did not suggest packs beside the game.");

        var otherApplication = Path.Combine(root, "another-app");
        var systemDrive = Path.GetPathRoot(Environment.SystemDirectory)!;
        var expected = Path.Combine(systemDrive, "Games", "Core Critical", "Packs");
        // Suggestions are compared as strings; no real game library is read or written.
        Assert(LauncherPaths.SuggestedPackDirectory(otherApplication) == expected,
            "Nonstandard installation changed the default pack suggestion.");
        Assert(!Directory.Exists(library) && !Directory.Exists(otherApplication),
            "Suggesting a pack folder created application or library folders.");
    }

    private static void CheckChoices(string root)
    {
        var dataRoot = Path.Combine(root, "data");
        var applicationRoot = Path.Combine(root, "app");
        var gamePath = Path.Combine(root, "game");
        var currentRoot = Path.Combine(root, "library", "current");
        string? Validate(string path)
        {
            return PackLibrary.ValidateChoice(path, dataRoot, applicationRoot, gamePath, currentRoot);
        }

        var refusedChoices = new (string Name, string Path)[]
        {
            ("empty", string.Empty),
            ("relative", "relative-packs"),
            ("drive-relative", "C:relative-packs"),
            ("root-relative", @"\relative-packs"),
            ("too long", Path.Combine(root, new string('p', PackLibrary.MaxRootLength - root.Length))),
            ("application folder", applicationRoot),
            ("inside application", Path.Combine(applicationRoot, "packs")),
            ("game folder", gamePath),
            ("inside game", Path.Combine(gamePath, "packs")),
            ("inside data", Path.Combine(dataRoot, "cache")),
            ("inside current", Path.Combine(currentRoot, "packs")),
            ("contains current", Path.GetDirectoryName(currentRoot)!)
        };
        foreach (var choice in refusedChoices)
        {
            Assert(!string.IsNullOrWhiteSpace(Validate(choice.Path)), "Accepted " + choice.Name + ".");
        }

        var acceptedChoices = new[]
        {
            dataRoot,
            currentRoot,
            Path.Combine(root, "new", "packs"),
            applicationRoot + "-packs",
            gamePath + "-packs",
            dataRoot + "-packs",
            currentRoot + "-packs",
            Path.Combine(root, new string('p', PackLibrary.MaxRootLength - root.Length - 1))
        };
        foreach (var choice in acceptedChoices)
        {
            Assert(choice.Length <= PackLibrary.MaxRootLength, "Temporary fixture path is too long: " + choice);
            var refusal = Validate(choice);
            Assert(refusal == null, "Refused an acceptable choice: " + refusal);
            Assert(!Directory.Exists(choice), "Validation created the chosen folder.");
        }
        Assert(!Directory.EnumerateFileSystemEntries(root).Any(), "Validation left a write probe or parent folder.");

        var existingRoot = Path.Combine(root, "existing");
        Directory.CreateDirectory(existingRoot);
        Assert(Validate(existingRoot) == null, "Refused an existing writable folder.");
        Assert(!Directory.EnumerateFileSystemEntries(existingRoot).Any(), "Existing-folder probe was not removed.");

        var junction = Path.Combine(root, "junction");
        PackEntryTickChecks.CreateJunction(junction, existingRoot);
        try
        {
            foreach (var linkedPath in new[] { junction, Path.Combine(junction, "packs") })
            {
                Assert(!string.IsNullOrWhiteSpace(Validate(linkedPath)), "Accepted a junction in the pack path.");
                var location = PackLibrary.Resolve(new LauncherSettings { PackFolder = linkedPath }, dataRoot);
                Assert(location.IsCustom && !location.IsAvailable, "Linked custom folder was available.");
            }
            Assert(!Directory.EnumerateFileSystemEntries(existingRoot).Any(), "Link refusal wrote into its target.");
        }
        finally
        {
            Directory.Delete(junction);
        }

        CheckUnwritableParent(root, Validate);
    }

    private static void CheckUnwritableParent(string root, Func<string, string?> validate)
    {
        var directory = Directory.CreateDirectory(Path.Combine(root, "denied"));
        var originalSecurity = directory.GetAccessControl();
        var deniedSecurity = directory.GetAccessControl();
        using var identity = WindowsIdentity.GetCurrent();
        var user = identity.User ?? throw new Exception("Cannot identify the test user for the write refusal.");
        deniedSecurity.AddAccessRule(new FileSystemAccessRule(user, FileSystemRights.CreateFiles,
            AccessControlType.Deny));
        try
        {
            directory.SetAccessControl(deniedSecurity);
            foreach (var path in new[] { directory.FullName, Path.Combine(directory.FullName, "missing", "packs") })
            {
                Assert(path.Length <= PackLibrary.MaxRootLength, "Unwritable fixture path is too long.");
                Assert(!string.IsNullOrWhiteSpace(validate(path)), "Accepted a non-writable nearest existing parent.");
            }
        }
        finally
        {
            directory.SetAccessControl(originalSecurity);
        }
        Assert(!Directory.EnumerateFileSystemEntries(directory.FullName).Any(),
            "Unwritable-parent validation left files or folders.");
    }

    private static void CheckNormalization(string root)
    {
        var dataRoot = Path.Combine(root, "data");
        var customRoot = Path.Combine(root, "custom");
        Assert(PackLibrary.NormalizeForSettings(dataRoot, dataRoot) == string.Empty,
            "Legacy root was not saved as empty.");
        Assert(PackLibrary.NormalizeForSettings(dataRoot.ToUpperInvariant() + Path.DirectorySeparatorChar, dataRoot)
            == string.Empty, "Legacy comparison did not ignore case and trailing separators.");
        Assert(PackLibrary.NormalizeForSettings(Path.Combine(customRoot, ".") + Path.DirectorySeparatorChar, dataRoot)
            == customRoot, "Custom setting was not normalized without its trailing separator.");
        var volumeRoot = Path.GetPathRoot(root)!;
        Assert(PackLibrary.NormalizeForSettings(volumeRoot, dataRoot) == volumeRoot,
            "Normalization removed the volume root separator.");

        Assert(PackLibrary.ModsRoot(customRoot, GameCatalog.Mw3) == Path.Combine(customRoot, "mods"),
            "MW3 library layout changed.");
        Assert(PackLibrary.ModsRoot(customRoot, "mw4") == Path.Combine(customRoot, "games", "mw4", "mods"),
            "Second-game library layout changed.");
    }

    private static void Assert(bool condition, string message)
    {
        if (!condition)
        {
            throw new Exception(message);
        }
    }
}
