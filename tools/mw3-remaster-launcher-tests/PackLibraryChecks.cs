using System.IO;
using System.IO.Compression;
using System.Security.AccessControl;
using System.Security.Cryptography;
using System.Security.Principal;
using System.Text;
using System.Text.Json;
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
            CheckManagerRoots(root);
            CheckUnavailable(root);
            Console.WriteLine("Pack library resolution, folder choice, manager roots and unavailable checks passed.");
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

        settings.PackFolder = "damaged\0pack-folder";
        Assert(PackLibrary.Resolve(settings, dataRoot) ==
            new PackLibraryLocation(settings.PackFolder, true, false),
            "Damaged custom setting did not retain its raw text as unavailable.");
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

    private static void CheckManagerRoots(string root)
    {
        var dataRoot = Path.Combine(root, "manager-data");
        var libraryRoot = Path.Combine(root, "manager-library");
        var ticks = new PackEntryTicks(dataRoot, gameIsRunning: () => false);
        var manager = new PackManager(dataRoot, entryTicks: ticks, packLibraryRoot: libraryRoot);
        Assert(manager.IsAvailable && manager.ModsRoot == Path.Combine(libraryRoot, "mods"),
            "Manager did not use the separate library root.");
        Assert(ReferenceEquals(manager.EntryTicks, ticks), "Manager replaced the supplied entry ticks.");
        var defaultTicksManager = new PackManager(dataRoot, packLibraryRoot: libraryRoot);
        Assert(defaultTicksManager.EntryTicks.WriteDirectory == ticks.WriteDirectory,
            "Separate library root changed the entry-tick write directory.");
        Assert(new PackManager(dataRoot).ModsRoot == Path.Combine(dataRoot, "mods"),
            "Legacy constructor changed its library root.");

        var archive = Path.Combine(root, "authored.mw3pack");
        BuildPreparedPack(archive);
        var installed = manager.InstallPack(archive);
        var expectedPackRoot = Path.Combine(libraryRoot, "mods", "library-fixture");
        Assert(installed.DirectoryPath == expectedPackRoot &&
            File.ReadAllText(Path.Combine(expectedPackRoot, "payload", "mesh.bin")) == "authored mesh",
            "Fixture pack was not installed in the separate library.");
        manager.RefreshPacks();
        Assert(manager.Packs.Single().Id == installed.Id,
            "Refresh did not discover the fixture in the separate library.");
        Assert(!Directory.EnumerateFileSystemEntries(Path.Combine(dataRoot, "mods")).Any(),
            "Separate-library installation wrote into the legacy store.");

        // Prepared schema 2 packs are currently supported only for MW3. Check the
        // second game's manager path without claiming it can install this fixture.
        var secondGame = new PackManager(dataRoot, "mw4", packLibraryRoot: libraryRoot);
        Assert(secondGame.ModsRoot == Path.Combine(libraryRoot, "games", "mw4", "mods"),
            "Second-game manager did not use its store inside the separate library.");
        Assert(!Directory.Exists(Path.Combine(dataRoot, "games")),
            "Second-game manager created its store in the data root.");

        manager.InstallPack(PackVisualsListChecks.Archive(root, "library-visual"));
        Assert(NativeGameRunner.PackLibraryArguments(libraryRoot).SequenceEqual(
            new[] { "--pack-library", manager.ModsRoot }),
            "Native pack-library arguments did not name the separate library's mods folder.");
        Assert(NativeGameRunner.GameplayLaunchArguments(libraryRoot).SequenceEqual(
            new[] { "--launcher-ticks", "--pack-library", manager.ModsRoot }),
            "Gameplay arguments did not use the separate library.");
        Assert(NativeGameRunner.PackLibraryArguments(dataRoot).Count == 0,
            "Native arguments found the separate library through the data root.");
    }

    private static void BuildPreparedPack(string archive)
    {
        var content = Encoding.UTF8.GetBytes("authored mesh");
        var registry = Encoding.UTF8.GetBytes(
            """{"schema_version":2,"payload_profile":"prepared-native-v1","models":[{"environment":{"MW34_ORION_MESH":"payload/mesh.bin"}}]}""");
        var files = new Dictionary<string, object>();
        foreach (var (name, bytes) in new[] { ("payload/mesh.bin", content), ("models/models.json", registry) })
        {
            files[name] = new
            {
                bytes = bytes.Length,
                sha256 = Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant()
            };
        }
        using var zip = ZipFile.Open(archive, ZipArchiveMode.Create);
        void Write(string name, byte[] bytes)
        {
            using var stream = zip.CreateEntry(name).Open();
            stream.Write(bytes);
        }
        Write("pack.json", JsonSerializer.SerializeToUtf8Bytes(new
        {
            schema_version = 2,
            id = "library-fixture",
            version = "1.0.0",
            name = "Authored fixture",
            native_payload = new
            {
                profile = "prepared-native-v1",
                registry = "models/models.json",
                path_base = "pack-root"
            },
            files
        }));
        Write("payload/mesh.bin", content);
        Write("models/models.json", registry);
    }

    private static void CheckUnavailable(string root)
    {
        var dataRoot = Path.Combine(root, "unavailable-data");
        var manager = PackManager.CreateUnavailable(dataRoot);
        const string reason = "The pack folder is not available. Choose a folder on the MODS & PACKS tab.";
        Assert(!manager.IsAvailable && manager.ModsRoot == string.Empty,
            "Unavailable manager exposed an available library root.");
        var pack = new PackManifest { Id = "absent", SchemaVersion = 3, Gameplay = new() };
        var entry = new PackCampaignEntry("mw3", "MechWarrior 3");
        void Refuses(Action action)
        {
            try { action(); }
            catch (InvalidOperationException error)
            {
                Assert(error.Message == reason, "Unavailable operation used a different refusal message.");
                return;
            }
            throw new Exception("Unavailable manager accepted a pack operation.");
        }

        Refuses(() => manager.InstallPack("missing.mw3pack"));
        Refuses(() => manager.InstallPackAsync("missing.mw3pack").GetAwaiter().GetResult());
        Refuses(() => manager.UninstallPack(pack));
        Refuses(() => manager.RollbackPack(pack));
        Refuses(() => manager.SetVisualsEnabled(pack, true));
        Refuses(() => manager.SetEntryTick(pack, entry, true));
        Refuses(() => manager.MovePriority(pack, 1));
        Refuses(() => { _ = manager.Visuals; });

        manager.Packs.Add(pack);
        manager.RefreshPacks(new List<string> { pack.Id });
        manager.RefreshVisualsSelection();
        Assert(manager.Packs.Count == 0 && manager.InspectConflicts().Count == 0 &&
            manager.ReadEntryTicks(pack).Count == 0 && !manager.IsPackActive(pack),
            "Unavailable manager listed or inspected pack content.");
        manager.ConfigureContentReport(_ => throw new Exception("Unavailable report reader ran."));
        manager.RefreshContentReportAsync().GetAwaiter().GetResult();
        Assert(manager.ContentReportState.Report == null && manager.ContentReportState.Reason == reason,
            "Unavailable manager did not suspend its content report with the shared reason.");
        Assert(!Directory.Exists(dataRoot), "Unavailable manager created a data or pack folder.");
    }

    private static void Assert(bool condition, string message)
    {
        if (!condition)
        {
            throw new Exception(message);
        }
    }
}
