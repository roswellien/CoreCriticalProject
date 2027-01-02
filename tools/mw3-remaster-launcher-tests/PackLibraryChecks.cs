using System.IO;
using System.IO.Compression;
using System.Security.AccessControl;
using System.Security.Cryptography;
using System.Security.Principal;
using System.Text;
using System.Reflection;
using System.Runtime.ExceptionServices;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using MW3RemasterLauncher;
using MW3RemasterLauncher.Core;
using MW3RemasterLauncherTests;

static class PackLibraryChecks
{
    public static void Run()
    {
        // A short name keeps the longest fixture path under PackLibrary.MaxRootLength even
        // when the Windows user name, and so the temp folder, is long.
        var root = Path.Combine(Path.GetTempPath(), "PL-" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(root);
        try
        {
            CheckResolution(root);
            CheckSuggestions(root);
            CheckChoices(root);
            CheckNormalization(root);
            CheckInstalledPackDetection(root);
            CheckManagerRoots(root);
            CheckUnavailable(root);
            CheckReportRoots(root);
            Console.WriteLine("Pack library resolution, folder choice, manager roots, unavailable and report root checks passed.");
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

        // A relative value would otherwise resolve against the working folder and be used.
        foreach (var unusableSetting in new[] { "mods", ".", @"//?/C:/packs", @"\\?\" + customRoot })
        {
            settings.PackFolder = unusableSetting;
            var unusableLocation = PackLibrary.Resolve(settings, dataRoot);
            Assert(unusableLocation.IsCustom && !unusableLocation.IsAvailable,
                "A relative or device-path setting was treated as an available folder.");
        }

        // A value of only spaces cannot be shown or chosen again, so it means "not set".
        settings.PackFolder = "   ";
        Assert(PackLibrary.Resolve(settings, dataRoot) == new PackLibraryLocation(dataRoot, false, true),
            "A setting of only spaces was not treated as the default folder.");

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
            ("device path", @"\\?\" + Path.Combine(root, "device-packs")),
            // Forward slashes and the \??\ form reach the same folders as \\?\ and \\.\ do.
            ("device path with forward slashes", "//./" + applicationRoot.Replace('\\', '/')),
            ("long path with forward slashes", "//?/" + gamePath.Replace('\\', '/')),
            ("network share", @"\\server\share\packs"),
            ("NT object path", @"\??\" + Path.Combine(root, "device-packs")),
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

        // A damaged saved game folder or pack folder names no real folder. It must not make
        // every choice fail, or the player could never choose a working folder again.
        var freeChoice = Path.Combine(root, "new", "packs");
        foreach (var damagedValue in new[] { "   ", "damaged\0folder", ".", @"\\?\C:\packs" })
        {
            Assert(PackLibrary.ValidateChoice(freeChoice, dataRoot, applicationRoot, gamePath, damagedValue) == null,
                "A damaged current pack folder setting refused a valid choice.");
            Assert(PackLibrary.ValidateChoice(freeChoice, dataRoot, applicationRoot, damagedValue, currentRoot) == null,
                "A damaged game folder setting refused a valid choice.");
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
        // The launcher creates a folder and then files in it, so a parent is unwritable for it
        // only when it allows neither.
        deniedSecurity.AddAccessRule(new FileSystemAccessRule(user,
            FileSystemRights.CreateFiles | FileSystemRights.CreateDirectories,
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

    private static void CheckInstalledPackDetection(string root)
    {
        var libraryRoot = Path.Combine(root, "detect-library");
        Assert(!PackLibrary.HasInstalledPack(libraryRoot), "A missing library reported an installed pack.");

        // A rollback copy keeps its pack.json, but it is not an installed pack.
        var rollbackCopy = Path.Combine(PackLibrary.ModsRoot(libraryRoot, GameCatalog.Mw3), ".rollback-example");
        Directory.CreateDirectory(rollbackCopy);
        File.WriteAllText(Path.Combine(rollbackCopy, "pack.json"), "{}");
        Assert(!PackLibrary.HasInstalledPack(libraryRoot), "A rollback copy counted as an installed pack.");

        // A pack of any game in the library counts, not only MW3's.
        var otherGamePack = Path.Combine(PackLibrary.ModsRoot(libraryRoot, "mw4"), "example.pack");
        Directory.CreateDirectory(otherGamePack);
        File.WriteAllText(Path.Combine(otherGamePack, "pack.json"), "{}");
        Assert(PackLibrary.HasInstalledPack(libraryRoot), "Another game's installed pack was not found.");

        Assert(PackLibrary.IsSameFolder(libraryRoot, libraryRoot.ToUpperInvariant() + Path.DirectorySeparatorChar),
            "Letter case or a trailing slash made the same folder look different.");
        Assert(!PackLibrary.IsSameFolder(libraryRoot, libraryRoot + "-other"),
            "Two different folders compared as the same folder.");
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

        // A launch resolves the saved folder, unless the session started without packs.
        var customSettings = new LauncherSettings { PackFolder = libraryRoot };
        var launchWithPacks = NativeGameRunner.LaunchPackLibraryArguments(customSettings, dataRoot,
            packsOffForSession: false);
        Assert(launchWithPacks.SequenceEqual(new[] { "--pack-library", manager.ModsRoot }),
            "A launch did not pass the saved pack folder's library.");
        var launchWithoutPacks = NativeGameRunner.LaunchPackLibraryArguments(customSettings, dataRoot,
            packsOffForSession: true);
        Assert(launchWithoutPacks.Count == 0,
            "A launch in a session without packs passed a pack library that came back.");
        var missingSettings = new LauncherSettings { PackFolder = Path.Combine(root, "manager-missing") };
        var launchWithMissingFolder = NativeGameRunner.LaunchPackLibraryArguments(missingSettings, dataRoot,
            packsOffForSession: false);
        Assert(launchWithMissingFolder.Count == 0,
            "A launch passed a pack library for a missing pack folder.");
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

    private static void CheckReportRoots(string root)
    {
        var packFolder = Path.Combine(root, "report-packs");
        var settings = new LauncherSettings { PackFolder = packFolder, NightVisibility = "high",
            AmmoMultiplier = "2",
            DynamicLighting = !new LauncherSettings().DynamicLighting, DaytimeLighting = true,
            Upscaler = "fsr", UpscaleMode = "balanced", UpscaleSharpness = "25", FsrVersion = "3" };
        var applicationRoot = Path.Combine(root, "report-app");
        Assert(PlaytestDiagnostics.ReportRoots(settings, applicationRoot).Contains(packFolder),
            "Reports do not remove the custom pack folder path.");

        // Reports read a settings snapshot taken by the launcher window, so the snapshot
        // must keep the folder for the redaction above to see it.
        var snapshotMethod = typeof(MainWindow).GetMethod("SnapshotCrashReportSettings",
            BindingFlags.Static | BindingFlags.NonPublic);
        Assert(snapshotMethod != null, "Missing MainWindow.SnapshotCrashReportSettings.");
        var snapshot = (LauncherSettings)snapshotMethod.Invoke(null, new object[] { settings });
        Assert(PlaytestDiagnostics.ReportRoots(snapshot, applicationRoot).Contains(packFolder),
            "The report settings snapshot dropped the custom pack folder.");
        Assert(snapshot.NightVisibility == "high",
            "The report settings snapshot dropped the Night Visibility level.");
        Assert(snapshot.AmmoMultiplier == "2",
            "The report settings snapshot dropped the Ammo multiplier.");
        // Daytime Lighting only takes effect with Dynamic Lighting, so a report needs both.
        Assert(snapshot.DaytimeLighting && snapshot.DynamicLighting == settings.DynamicLighting,
            "The report settings snapshot dropped Daytime Lighting or Dynamic Lighting.");
        Assert(snapshot is { Upscaler: "fsr", UpscaleMode: "balanced",
                UpscaleSharpness: "25", FsrVersion: "3" },
            "The report settings snapshot dropped an upscaling choice.");

        // The redaction itself, not only the list of roots: the path must leave the text.
        var logLine = "Loaded " + Path.Combine(packFolder, "mods", "example", "pack.json");
        var redacted = PlaytestDiagnostics.Redact(logLine, PlaytestDiagnostics.ReportRoots(settings, applicationRoot));
        Assert(!redacted.Contains(packFolder) && redacted.StartsWith("Loaded "),
            "A report still shows the custom pack folder path: " + redacted);

        // The settings block of a report must not carry the folder either.
        var reportSettingsMethod = typeof(PlaytestDiagnostics).GetMethod("ReportSettings",
            BindingFlags.Static | BindingFlags.NonPublic);
        Assert(reportSettingsMethod != null, "Missing PlaytestDiagnostics.ReportSettings.");
        var reportedSettings = JsonSerializer.Serialize(reportSettingsMethod!.Invoke(null, new object[] { settings }));
        Assert(!reportedSettings.Contains("report-packs"),
            "The settings block of a report names the custom pack folder: " + reportedSettings);
        Assert(reportedSettings.Contains("\"Upscaler\":\"fsr\"") &&
            reportedSettings.Contains("\"UpscaleMode\":\"balanced\"") &&
            reportedSettings.Contains("\"UpscaleSharpness\":\"25\"") &&
            reportedSettings.Contains("\"FsrVersion\":\"3\""),
            "The settings block of a report leaves out an upscaling choice: " + reportedSettings);

        // A damaged setting such as "." is not a folder. Redacting it would replace every
        // full stop in the report.
        foreach (var damagedSetting in new[] { ".", "mods" })
        {
            var damagedRoots = PlaytestDiagnostics.ReportRoots(
                new LauncherSettings { PackFolder = damagedSetting }, applicationRoot);
            Assert(!damagedRoots.Contains(damagedSetting),
                "A damaged pack folder setting became a redaction root: " + damagedSetting);
            Assert(PlaytestDiagnostics.Redact("driver 551.23 mods", damagedRoots) == "driver 551.23 mods",
                "A damaged pack folder setting changed unrelated report text.");
        }
    }

    private const string FixturePackId = "library-fixture";
    private const string PacksOffText = "Pack folder not available — packs are off for this session";

    /// <summary>
    /// The --check-pack-folder-ui option: starts its own WPF application, then runs
    /// <see cref="ExecuteFolderUi"/>. The default run uses the application of the other UI
    /// checks instead, because a process can create only one WPF application.
    /// </summary>
    public static void RunFolderUi(string root)
    {
        ExceptionDispatchInfo failure = null;
        var thread = new Thread(() =>
        {
            try
            {
                var app = new App(false);
                // Windows open and close one after another; only an explicit call ends the app.
                app.ShutdownMode = ShutdownMode.OnExplicitShutdown;
                app.InitializeComponent();
                ExecuteFolderUi(root);
                app.Shutdown();
            }
            catch (Exception error)
            {
                failure = ExceptionDispatchInfo.Capture(error);
            }
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        thread.Join();
        failure?.Throw();
    }

    /// <summary>
    /// Drives hidden launcher windows through the MODS &amp; PACKS folder flows and the setup
    /// wizard's pack folder. Call it on the STA thread of a running WPF application. Every
    /// dialog goes through the windows' seams, so no real dialog opens, and every folder is
    /// under <paramref name="root"/>.
    /// </summary>
    public static void ExecuteFolderUi(string root)
    {
        root = Path.GetFullPath(root);
        Directory.CreateDirectory(root);
        CheckLegacyFolderShown(Path.Combine(root, "a"));
        CheckChangeFolder(Path.Combine(root, "b"));
        CheckChangeToUnreadableFolder(Path.Combine(root, "b2"));
        CheckFailedChangeWithOldFolderGone(Path.Combine(root, "b3"));
        CheckStartupWithUnreadableFolder(Path.Combine(root, "b4"));
        CheckFailedChangeKeepsPacksOff(Path.Combine(root, "b5"));
        CheckStartupWithBlockedModsFolder(Path.Combine(root, "b7"));
        CheckMissingFolderFailedChoiceThenRetry(Path.Combine(root, "d5"));
        CheckChangeAdoptsPacksAndReturnsToDefault(Path.Combine(root, "b6"));
        CheckStartWithoutPacksKeepsFirstRunState(Path.Combine(root, "c2"));
        CheckMissingFolderPrompt();
        CheckStartWithoutPacks(Path.Combine(root, "c"));
        CheckMissingFolderRetry(Path.Combine(root, "d1"));
        CheckMissingFolderChoose(Path.Combine(root, "d2"));
        CheckMissingFolderUseDefault(Path.Combine(root, "d3"));
        CheckMissingFolderRefusedDefault(Path.Combine(root, "d4"));
        CheckWizardNewLibrary(Path.Combine(root, "w1"));
        CheckWizardInstalledLibrary(Path.Combine(root, "w2"));
        CheckWizardMissingFolder(Path.Combine(root, "w3"));
        CheckWizardSavedFolder(Path.Combine(root, "w4"));
        CheckWizardRefusedFolder(Path.Combine(root, "w5"));
        Console.WriteLine("Pack folder tab, change folder, start without packs, missing-folder choices and setup wizard pack folder passed.");
    }

    /// <summary>One window's data root, game folder and the calls its seams received.</summary>
    private sealed class FolderUiCase
    {
        public string CaseRoot;
        public string DataRoot;
        public string GameFolder;
        public string Archive;
        public readonly List<string> Prompts = new();
        public readonly List<string> Confirmations = new();
        public readonly List<string> Messages = new();
        public MainWindow Window;

        public LauncherSettings SavedSettings()
        {
            return new SettingsManager(DataRoot, DataRoot).Current;
        }
    }

    private static FolderUiCase PrepareCase(string caseRoot, string packFolder, bool installFixture)
    {
        var folderCase = new FolderUiCase
        {
            CaseRoot = caseRoot,
            DataRoot = Path.Combine(caseRoot, "data"),
            GameFolder = Path.Combine(caseRoot, "game"),
            Archive = Path.Combine(caseRoot, "fixture.mw3pack")
        };
        Directory.CreateDirectory(folderCase.DataRoot);
        // An existing game folder keeps startup from searching the PC for a real game.
        Directory.CreateDirectory(folderCase.GameFolder);
        BuildPreparedPack(folderCase.Archive);
        if (installFixture)
        {
            new PackManager(folderCase.DataRoot).InstallPack(folderCase.Archive);
        }

        var settings = new SettingsManager(folderCase.DataRoot, folderCase.DataRoot);
        settings.Current.GamePath = folderCase.GameFolder;
        // A finished setup keeps the setup wizard from opening at startup.
        settings.Current.InitialSetupCompleted = true;
        settings.Current.PackFolder = packFolder;
        settings.Current.ActivePacks = new List<string> { FixturePackId };
        settings.Current.PackSelectionInitialized = true;
        settings.Save();
        return folderCase;
    }

    /// <summary>Opens a hidden window whose seams record their calls; the prompt seams are the caller's.</summary>
    private static void OpenWindow(FolderUiCase folderCase,
        Func<string, PackFolderMissingChoice> missingChoice = null,
        Func<string> pickFolder = null, Func<string> defaultFolder = null, bool confirm = true)
    {
        var window = new MainWindow(folderCase.DataRoot)
        {
            ShowActivated = false,
            ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.Manual,
            Left = -10000,
            Top = 100
        };
        window.ChoosePackFolderMissing = folder =>
        {
            folderCase.Prompts.Add(folder);
            if (missingChoice == null) throw new Exception("The missing-folder prompt was not expected.");
            return missingChoice(folder);
        };
        window.PickPackFolder = () =>
        {
            if (pickFolder == null) throw new Exception("The folder picker was not expected.");
            return pickFolder();
        };
        window.DefaultPackFolder = () =>
        {
            if (defaultFolder == null) throw new Exception("The default folder was not expected.");
            return defaultFolder();
        };
        window.ConfirmPackFolderChange = message =>
        {
            folderCase.Confirmations.Add(message);
            return confirm;
        };
        window.ShowPackFolderMessage = (message, title) => folderCase.Messages.Add(message);
        folderCase.Window = window;
        window.Show();
        WaitForIdle();
    }

    private static void CloseWindow(FolderUiCase folderCase)
    {
        folderCase.Window.Close();
        // Closing queues a last row refresh; let it run while the case folders still exist.
        WaitForIdle();
    }

    /// <summary>Runs queued window work such as Loaded and posted row refreshes.</summary>
    private static void WaitForIdle()
    {
        Dispatcher.CurrentDispatcher.Invoke(() => { }, DispatcherPriority.ApplicationIdle);
    }

    private static PackManager WindowPackManager(MainWindow window)
    {
        var field = typeof(MainWindow).GetField("_packMgr", BindingFlags.Instance | BindingFlags.NonPublic);
        Assert(field != null, "Missing MainWindow._packMgr.");
        return (PackManager)field.GetValue(window);
    }

    private static string PackFolderText(MainWindow window)
    {
        return ((TextBlock)window.FindName("TxtPackFolder")).Text;
    }

    private static void ClickButton(MainWindow window, string name)
    {
        ((Button)window.FindName(name)).RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
    }

    private static Dictionary<string, byte[]> SnapshotFiles(string folder)
    {
        return Directory.GetFiles(folder, "*", SearchOption.AllDirectories)
            .ToDictionary(file => Path.GetRelativePath(folder, file), File.ReadAllBytes);
    }

    private static bool SameFiles(Dictionary<string, byte[]> before, Dictionary<string, byte[]> after)
    {
        var sameNames = before.Keys.OrderBy(name => name).SequenceEqual(after.Keys.OrderBy(name => name));
        return sameNames && before.All(entry => entry.Value.AsSpan().SequenceEqual(after[entry.Key]));
    }

    // (a) An empty setting shows the data folder and the packs already installed there.
    private static void CheckLegacyFolderShown(string caseRoot)
    {
        var folderCase = PrepareCase(caseRoot, string.Empty, installFixture: true);
        OpenWindow(folderCase);
        try
        {
            var window = folderCase.Window;
            Assert(PackFolderText(window).Contains(folderCase.DataRoot),
                "The tab did not show the data folder for an empty pack folder setting.");
            Assert(WindowPackManager(window).Packs.Any(pack => pack.Id == FixturePackId),
                "The installed fixture pack was not loaded from the data folder.");
            var rows = ((ListView)window.FindName("ListPacks")).Items.Cast<PackContentRow>();
            Assert(rows.Any(row => row.Manifest?.Id == FixturePackId),
                "The installed fixture pack was not listed on the tab.");
            Assert(folderCase.Prompts.Count == 0 && folderCase.Messages.Count == 0,
                "An empty setting showed a pack folder prompt or message.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (b) Change Folder saves the new folder, starts empty there and leaves the old one alone.
    private static void CheckChangeFolder(string caseRoot)
    {
        var folderCase = PrepareCase(caseRoot, string.Empty, installFixture: true);
        var newFolder = Path.Combine(caseRoot, "new");
        var confirmChange = false;
        OpenWindow(folderCase, pickFolder: () => newFolder);
        try
        {
            var window = folderCase.Window;
            var oldMods = Path.Combine(folderCase.DataRoot, "mods");
            var oldFiles = SnapshotFiles(oldMods);
            Assert(oldFiles.Count > 0, "The old mods folder fixture is empty.");

            // Cancelling the confirmation changes nothing.
            window.ConfirmPackFolderChange = message =>
            {
                folderCase.Confirmations.Add(message);
                return confirmChange;
            };

            // While a launch is being prepared, or a pack update check is open, the button
            // explains why it does nothing. The update check holds the current pack manager.
            foreach (var busyFlagName in new[] { "_launchPreparing", "_assetUpdateWindowOpen" })
            {
                var busyFlag = typeof(MainWindow).GetField(busyFlagName,
                    BindingFlags.Instance | BindingFlags.NonPublic);
                Assert(busyFlag != null, "MainWindow no longer has the " + busyFlagName + " field.");
                busyFlag!.SetValue(window, true);
                ClickButton(window, "BtnChangePackFolder");
                Assert(folderCase.Messages.Count == 1 && folderCase.Confirmations.Count == 0,
                    "Change Folder with " + busyFlagName + " set did not explain itself, or went on to confirm.");
                busyFlag.SetValue(window, false);
                folderCase.Messages.Clear();
            }

            ClickButton(window, "BtnChangePackFolder");
            Assert(folderCase.Confirmations.Count == 1, "Change Folder did not ask for confirmation.");
            Assert(folderCase.Confirmations[0].Contains(newFolder) &&
                folderCase.Confirmations[0].Contains(folderCase.DataRoot),
                "The confirmation did not name the new and the old folder.");
            Assert(folderCase.SavedSettings().PackFolder == string.Empty && !Directory.Exists(newFolder),
                "A cancelled change saved or created the pack folder.");

            confirmChange = true;
            ClickButton(window, "BtnChangePackFolder");
            var saved = folderCase.SavedSettings();
            Assert(saved.PackFolder == newFolder, "settings.json does not hold the new pack folder.");
            Assert(saved.ActivePacks.Count == 0,
                "Enabled packs missing from the new folder were not switched off.");
            var manager = WindowPackManager(window);
            Assert(manager.IsAvailable && manager.ModsRoot == Path.Combine(newFolder, "mods"),
                "The window's pack manager did not move to the new folder.");
            Assert(manager.Packs.Count == 0, "The new pack folder did not start empty.");
            Assert(PackFolderText(window).Contains(newFolder), "The tab did not show the new folder.");
            Assert(SameFiles(oldFiles, SnapshotFiles(oldMods)), "Changing the folder altered the old mods folder.");
            Assert(folderCase.Messages.Count == 0, "Changing to a valid folder showed a message.");

            var installed = manager.InstallPack(folderCase.Archive);
            Assert(installed.DirectoryPath == Path.Combine(newFolder, "mods", FixturePackId),
                "An install after the change did not land in the new folder.");
            Assert(SameFiles(oldFiles, SnapshotFiles(oldMods)), "Installing after the change altered the old folder.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    /// <summary>
    /// Makes a pack folder the launcher cannot read: a leftover rollback copy whose name is
    /// not a valid pack ID stops the pack scan.
    /// </summary>
    private static string CreateUnreadablePackFolder(string caseRoot)
    {
        var folder = Path.Combine(caseRoot, "unreadable");
        Directory.CreateDirectory(Path.Combine(folder, "mods", ".rollback-NOT VALID"));
        return folder;
    }

    // (b2) A folder whose packs cannot be read is refused and the old folder stays in use.
    private static void CheckChangeToUnreadableFolder(string caseRoot)
    {
        var folderCase = PrepareCase(caseRoot, string.Empty, installFixture: true);
        var unreadableFolder = CreateUnreadablePackFolder(caseRoot);
        OpenWindow(folderCase, pickFolder: () => unreadableFolder);
        try
        {
            var window = folderCase.Window;
            window.ConfirmPackFolderChange = message => true;
            ClickButton(window, "BtnChangePackFolder");

            Assert(folderCase.Messages.Count == 1, "An unreadable pack folder was not refused with one message.");
            var saved = folderCase.SavedSettings();
            Assert(saved.PackFolder == string.Empty, "An unreadable pack folder was saved.");
            Assert(saved.ActivePacks.Contains(FixturePackId), "The refused change switched off the enabled pack.");
            var manager = WindowPackManager(window);
            Assert(manager.IsAvailable && manager.ModsRoot == Path.Combine(folderCase.DataRoot, "mods"),
                "The window did not go back to the old pack folder.");
            Assert(manager.Packs.Any(pack => pack.Id == FixturePackId),
                "The old folder's pack is not listed after the refused change.");
            Assert(PackFolderText(window).Contains(folderCase.DataRoot), "The tab does not show the old folder.");
            // The rows must belong to the rebuilt manager, or their buttons act on nothing.
            var listedPacks = ListedPacks(window);
            Assert(listedPacks.Count == 1 && manager.Packs.Contains(listedPacks[0]),
                "The pack rows still belong to the pack manager that the failed change replaced.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (b3) When the change fails and the old folder has gone too, packs are off, not half on.
    private static void CheckFailedChangeWithOldFolderGone(string caseRoot)
    {
        var oldFolder = Path.Combine(caseRoot, "old");
        Directory.CreateDirectory(oldFolder);
        var folderCase = PrepareCase(caseRoot, oldFolder, installFixture: false);
        // The enabled pack is installed in the old folder, so startup keeps it in the selection.
        new PackManager(folderCase.DataRoot, packLibraryRoot: oldFolder).InstallPack(folderCase.Archive);
        var unreadableFolder = CreateUnreadablePackFolder(caseRoot);
        OpenWindow(folderCase, pickFolder: () => unreadableFolder);
        try
        {
            var window = folderCase.Window;
            window.ConfirmPackFolderChange = message => true;
            // The old folder disappears after startup, as an unplugged drive would.
            Directory.Delete(oldFolder, recursive: true);
            ClickButton(window, "BtnChangePackFolder");

            Assert(folderCase.Messages.Count == 1, "The failed change was not reported with one message.");
            var saved = folderCase.SavedSettings();
            Assert(saved.PackFolder == oldFolder, "The failed change replaced the saved pack folder.");
            Assert(saved.ActivePacks.Contains(FixturePackId),
                "The failed change overwrote the saved pack selection.");
            Assert(!WindowPackManager(window).IsAvailable, "Packs stayed on without a usable pack folder.");
            Assert(PackFolderText(window).Contains("not available"), "The tab does not say packs are off.");
            Assert(ListedPacks(window).Count == 0, "The tab still lists packs although packs are off.");
            Assert(!Directory.Exists(oldFolder), "The failed change recreated the missing old folder.");
            // A launch in this session must pass no pack library, even if the drive returns.
            var runnerField = typeof(MainWindow).GetField("_nativeGameRunner",
                BindingFlags.Instance | BindingFlags.NonPublic);
            Assert(runnerField != null, "MainWindow no longer has the _nativeGameRunner field.");
            Assert(((NativeGameRunner)runnerField!.GetValue(window)!).PacksOffForSession,
                "The game runner was not told that packs are off for this session.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (b6) Packs already in the new folder are used and stay enabled, and choosing the
    // data folder again saves the empty setting that means "the old place".
    private static void CheckChangeAdoptsPacksAndReturnsToDefault(string caseRoot)
    {
        var folderCase = PrepareCase(caseRoot, string.Empty, installFixture: true);
        var stockedFolder = Path.Combine(caseRoot, "stocked");
        new PackManager(folderCase.DataRoot, packLibraryRoot: stockedFolder).InstallPack(folderCase.Archive);
        var nextFolder = stockedFolder;
        OpenWindow(folderCase, pickFolder: () => nextFolder, confirm: true);
        try
        {
            var window = folderCase.Window;
            ClickButton(window, "BtnChangePackFolder");
            var saved = folderCase.SavedSettings();
            Assert(saved.PackFolder == stockedFolder, "The folder that already holds packs was not saved.");
            Assert(saved.ActivePacks.Contains(FixturePackId),
                "An enabled pack that is also in the new folder was switched off.");
            var listedPacks = ListedPacks(window);
            Assert(listedPacks.Count == 1 && listedPacks[0].DirectoryPath ==
                Path.Combine(stockedFolder, "mods", FixturePackId),
                "The tab does not list the pack from the new folder.");

            nextFolder = folderCase.DataRoot;
            ClickButton(window, "BtnChangePackFolder");
            Assert(folderCase.SavedSettings().PackFolder == string.Empty,
                "Choosing the data folder did not save the empty setting.");
            Assert(WindowPackManager(window).ModsRoot == Path.Combine(folderCase.DataRoot, "mods"),
                "The window did not go back to the data folder.");
            Assert(folderCase.Messages.Count == 0, "A valid change showed a message.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (c2) A session without packs must not mark the pack selection as made: the first
    // session that has packs again still applies the first-run defaults.
    private static void CheckStartWithoutPacksKeepsFirstRunState(string caseRoot)
    {
        var missingFolder = Path.Combine(caseRoot, "gone", "packs");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        var settings = new SettingsManager(folderCase.DataRoot, folderCase.DataRoot);
        settings.Current.ActivePacks = new List<string>();
        settings.Current.PackSelectionInitialized = false;
        settings.Current.EnvironmentPackSelectionInitialized = false;
        settings.Save();
        OpenWindow(folderCase, missingChoice: _ => PackFolderMissingChoice.StartWithoutPacks);
        try
        {
            var saved = folderCase.SavedSettings();
            Assert(!saved.PackSelectionInitialized && !saved.EnvironmentPackSelectionInitialized,
                "A session without packs marked the pack selection as made.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (p) The real missing-folder prompt: it names the folder, each button gives its choice,
    // and closing the window without a button means "Start without packs".
    private static void CheckMissingFolderPrompt()
    {
        const string missingFolder = @"E:\Packs that went away";
        var expectedChoices = new[]
        {
            PackFolderMissingChoice.Retry, PackFolderMissingChoice.Choose,
            PackFolderMissingChoice.UseDefault, PackFolderMissingChoice.StartWithoutPacks
        };
        for (var buttonIndex = 0; buttonIndex < expectedChoices.Length; buttonIndex++)
        {
            var prompt = new PackFolderMissingWindow(missingFolder);
            var panel = (StackPanel)prompt.Content;
            Assert(panel.Children.OfType<TextBlock>().Any(text => text.Text == missingFolder),
                "The missing-folder prompt does not name the folder.");
            var buttons = panel.Children.OfType<WrapPanel>().Single().Children.OfType<Button>().ToList();
            Assert(buttons.Count == expectedChoices.Length, "The missing-folder prompt does not have four buttons.");
            buttons[buttonIndex].RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            Assert(prompt.Choice == expectedChoices[buttonIndex],
                "Button " + buttons[buttonIndex].Content + " gave " + prompt.Choice + ".");
        }

        var closedPrompt = new PackFolderMissingWindow(missingFolder);
        closedPrompt.Close();
        Assert(closedPrompt.Choice == PackFolderMissingChoice.StartWithoutPacks,
            "Closing the missing-folder prompt did not mean Start without packs.");
    }

    /// <summary>The installed packs shown as rows on the MODS &amp; PACKS tab.</summary>
    private static List<PackManifest> ListedPacks(MainWindow window)
    {
        return ((ListView)window.FindName("ListPacks")).Items.Cast<PackContentRow>()
            .Where(row => row.Manifest != null).Select(row => row.Manifest!).ToList();
    }

    private static bool RunnerHasPacksOff(MainWindow window)
    {
        var runnerField = typeof(MainWindow).GetField("_nativeGameRunner",
            BindingFlags.Instance | BindingFlags.NonPublic);
        Assert(runnerField != null, "MainWindow no longer has the _nativeGameRunner field.");
        return ((NativeGameRunner)runnerField!.GetValue(window)!).PacksOffForSession;
    }

    // (b4) A saved folder that exists but cannot be read turns packs off instead of crashing.
    private static void CheckStartupWithUnreadableFolder(string caseRoot)
    {
        var unreadableFolder = CreateUnreadablePackFolder(caseRoot);
        var folderCase = PrepareCase(caseRoot, unreadableFolder, installFixture: false);
        OpenWindow(folderCase);
        try
        {
            var window = folderCase.Window;
            Assert(folderCase.Messages.Count == 1 && folderCase.Messages[0].Contains(unreadableFolder),
                "Startup did not report the unreadable pack folder with one message.");
            Assert(!WindowPackManager(window).IsAvailable && RunnerHasPacksOff(window),
                "Packs stayed on with an unreadable pack folder.");
            var saved = folderCase.SavedSettings();
            Assert(saved.PackFolder == unreadableFolder && saved.ActivePacks.Contains(FixturePackId),
                "Startup with an unreadable folder changed the saved folder or selection.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (b7) A saved folder whose "mods" entry is a file cannot hold a pack library. It is
    // there, so the launcher reports the reason instead of asking where the folder went.
    private static void CheckStartupWithBlockedModsFolder(string caseRoot)
    {
        var blockedFolder = Path.Combine(caseRoot, "blocked");
        Directory.CreateDirectory(blockedFolder);
        File.WriteAllText(Path.Combine(blockedFolder, "mods"), "not a folder");
        var folderCase = PrepareCase(caseRoot, blockedFolder, installFixture: false);
        // No missing-folder choice is given, so the prompt opening would fail this check.
        OpenWindow(folderCase);
        try
        {
            var window = folderCase.Window;
            Assert(folderCase.Prompts.Count == 0, "A folder that exists was reported as not found.");
            Assert(folderCase.Messages.Count == 1 && folderCase.Messages[0].Contains(blockedFolder),
                "Startup did not report the unusable pack folder with one message.");
            Assert(!WindowPackManager(window).IsAvailable && RunnerHasPacksOff(window),
                "Packs stayed on with an unusable pack folder.");
            var saved = folderCase.SavedSettings();
            Assert(saved.PackFolder == blockedFolder && saved.ActivePacks.Contains(FixturePackId),
                "Startup with an unusable folder changed the saved folder or selection.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (b5) A session started without packs stays without them when a later change fails,
    // even if the missing folder has come back.
    private static void CheckFailedChangeKeepsPacksOff(string caseRoot)
    {
        var missingFolder = Path.Combine(caseRoot, "returns-later");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        var unreadableFolder = CreateUnreadablePackFolder(caseRoot);
        OpenWindow(folderCase, missingChoice: _ => PackFolderMissingChoice.StartWithoutPacks,
            pickFolder: () => unreadableFolder, confirm: true);
        try
        {
            var window = folderCase.Window;
            Directory.CreateDirectory(missingFolder);
            ClickButton(window, "BtnChangePackFolder");

            Assert(folderCase.Messages.Count == 1, "The failed change was not reported with one message.");
            Assert(!WindowPackManager(window).IsAvailable && RunnerHasPacksOff(window),
                "A failed change turned packs back on in a session started without packs.");
            Assert(PackFolderText(window).Contains("not available"), "The tab does not say packs are off.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (d5) After a failed choice at the missing-folder prompt, Retry with the folder back
    // turns packs on again.
    private static void CheckMissingFolderFailedChoiceThenRetry(string caseRoot)
    {
        var missingFolder = Path.Combine(caseRoot, "returns");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        var unreadableFolder = CreateUnreadablePackFolder(caseRoot);
        var promptCount = 0;
        OpenWindow(folderCase, pickFolder: () => unreadableFolder, missingChoice: folder =>
        {
            promptCount++;
            if (promptCount == 1) return PackFolderMissingChoice.Choose;
            Directory.CreateDirectory(folder);
            return PackFolderMissingChoice.Retry;
        });
        try
        {
            var window = folderCase.Window;
            var manager = WindowPackManager(window);
            Assert(promptCount == 2 && folderCase.Messages.Count == 1,
                "The failed choice was not reported once and followed by a second prompt.");
            Assert(manager.IsAvailable && manager.ModsRoot == Path.Combine(missingFolder, "mods"),
                "Retry did not use the returned folder.");
            Assert(!RunnerHasPacksOff(window), "Packs stayed off although Retry found the folder.");
            Assert(folderCase.SavedSettings().PackFolder == missingFolder, "The saved folder changed.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (c) Start without packs creates nothing, keeps the saved selection and refuses installs.
    private static void CheckStartWithoutPacks(string caseRoot)
    {
        var missingParent = Path.Combine(caseRoot, "gone");
        var missingFolder = Path.Combine(missingParent, "packs");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        OpenWindow(folderCase, missingChoice: _ => PackFolderMissingChoice.StartWithoutPacks);
        try
        {
            var window = folderCase.Window;
            Assert(folderCase.Prompts.SequenceEqual(new[] { missingFolder }),
                "The missing-folder prompt did not name the saved folder once.");
            Assert(!Directory.Exists(missingParent), "Starting without packs created the missing folder.");
            var manager = WindowPackManager(window);
            Assert(!manager.IsAvailable && manager.Packs.Count == 0, "Starting without packs listed packs.");
            Assert(PackFolderText(window) == PacksOffText, "The tab did not say packs are off.");
            var runnerField = typeof(MainWindow).GetField("_nativeGameRunner",
                BindingFlags.Instance | BindingFlags.NonPublic);
            Assert(runnerField != null, "Missing MainWindow._nativeGameRunner.");
            Assert(((NativeGameRunner)runnerField.GetValue(window)).PacksOffForSession,
                "The game runner would still pass the pack library if the folder came back.");
            var saved = folderCase.SavedSettings();
            Assert(saved.ActivePacks.SequenceEqual(new[] { FixturePackId }) && saved.PackFolder == missingFolder,
                "Starting without packs changed the saved pack selection or folder.");

            var install = typeof(MainWindow).GetMethod("InstallPacksAsync", BindingFlags.Instance | BindingFlags.NonPublic);
            Assert(install != null, "Missing MainWindow.InstallPacksAsync.");
            var installTask = (Task<int>)install.Invoke(window, new object[] { new[] { folderCase.Archive } });
            Assert(installTask.IsCompleted && installTask.Result == 0, "An install was not refused without packs.");
            const string sharedMessage = "The pack folder is not available. Choose a folder on the MODS & PACKS tab.";
            Assert(folderCase.Messages.SequenceEqual(new[] { sharedMessage }),
                "The install refusal did not show the shared message.");
            ClickButton(window, "BtnOpenModsFolder");
            Assert(folderCase.Messages.Count == 2 && folderCase.Messages[1] == sharedMessage,
                "Open Mods Folder did not refuse with the shared message.");
            Assert(!Directory.Exists(missingParent) &&
                folderCase.SavedSettings().ActivePacks.SequenceEqual(new[] { FixturePackId }),
                "A refused action created the folder or changed the saved selection.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (d) Retry after the folder returns uses it without changing the setting.
    private static void CheckMissingFolderRetry(string caseRoot)
    {
        var missingFolder = Path.Combine(caseRoot, "returns");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        OpenWindow(folderCase, missingChoice: folder =>
        {
            Directory.CreateDirectory(folder);
            return PackFolderMissingChoice.Retry;
        });
        try
        {
            var manager = WindowPackManager(folderCase.Window);
            Assert(folderCase.Prompts.Count == 1, "Retry with the folder back asked again.");
            Assert(manager.IsAvailable && manager.ModsRoot == Path.Combine(missingFolder, "mods"),
                "Retry did not use the returned folder.");
            Assert(folderCase.SavedSettings().PackFolder == missingFolder, "Retry changed the saved folder.");
            Assert(PackFolderText(folderCase.Window).Contains(missingFolder), "Retry did not show the folder.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (d) Choose another folder creates and saves the chosen folder without a confirmation.
    private static void CheckMissingFolderChoose(string caseRoot)
    {
        var missingFolder = Path.Combine(caseRoot, "gone");
        var chosenFolder = Path.Combine(caseRoot, "chosen");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        OpenWindow(folderCase, missingChoice: _ => PackFolderMissingChoice.Choose, pickFolder: () => chosenFolder);
        try
        {
            var manager = WindowPackManager(folderCase.Window);
            Assert(folderCase.Prompts.Count == 1 && Directory.Exists(chosenFolder) && !Directory.Exists(missingFolder),
                "Choose did not create only the chosen folder.");
            Assert(folderCase.SavedSettings().PackFolder == chosenFolder, "Choose did not save the chosen folder.");
            Assert(manager.IsAvailable && manager.ModsRoot == Path.Combine(chosenFolder, "mods"),
                "Choose did not use the chosen folder.");
            Assert(folderCase.Confirmations.Count == 0 && folderCase.Messages.Count == 0,
                "Choose showed a confirmation or message.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (d) Use the default folder creates and saves the injected default, never C:\Games.
    private static void CheckMissingFolderUseDefault(string caseRoot)
    {
        var missingFolder = Path.Combine(caseRoot, "gone");
        var defaultFolder = Path.Combine(caseRoot, "default", "Packs");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        OpenWindow(folderCase, missingChoice: _ => PackFolderMissingChoice.UseDefault,
            defaultFolder: () => defaultFolder);
        try
        {
            var manager = WindowPackManager(folderCase.Window);
            Assert(folderCase.Prompts.Count == 1 && Directory.Exists(defaultFolder),
                "Use the default folder did not create the default folder.");
            Assert(folderCase.SavedSettings().PackFolder == defaultFolder,
                "Use the default folder did not save the default folder.");
            Assert(manager.IsAvailable && manager.ModsRoot == Path.Combine(defaultFolder, "mods"),
                "Use the default folder did not use the default folder.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    // (d) A refused default shows the refusal and the prompt again; nothing is created.
    private static void CheckMissingFolderRefusedDefault(string caseRoot)
    {
        var missingFolder = Path.Combine(caseRoot, "gone");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        var refusedDefault = Path.Combine(folderCase.GameFolder, "Packs");
        var choices = new Queue<PackFolderMissingChoice>(new[]
        {
            PackFolderMissingChoice.UseDefault,
            PackFolderMissingChoice.StartWithoutPacks
        });
        OpenWindow(folderCase, missingChoice: _ => choices.Dequeue(), defaultFolder: () => refusedDefault);
        try
        {
            Assert(folderCase.Prompts.Count == 2 && folderCase.Messages.Count == 1,
                "A refused default folder did not show its refusal and the prompt again.");
            Assert(!Directory.Exists(refusedDefault) && !Directory.Exists(missingFolder),
                "A refused default folder was created.");
            Assert(folderCase.SavedSettings().PackFolder == missingFolder,
                "A refused default folder was saved.");
            Assert(!WindowPackManager(folderCase.Window).IsAvailable, "The session did not start without packs.");
        }
        finally
        {
            CloseWindow(folderCase);
        }
    }

    private const string ChangeOnModsTabNote = "Change this on the MODS & PACKS tab.";

    /// <summary>The setup wizard's pack folder controls, read from a window that is never shown.</summary>
    private sealed class WizardPackFolder
    {
        public GameSetupWindow Window;
        public TextBox FolderBox;
        public Button ChangeButton;
        public TextBlock Note;
    }

    private static WizardPackFolder OpenWizard(FolderUiCase folderCase, string suggestedFolder)
    {
        // Constructed but not shown, as UpdateNotificationUiChecks does; no dialog opens.
        var window = new GameSetupWindow(folderCase.GameFolder, folderCase.SavedSettings(),
            folderCase.DataRoot, suggestedFolder);
        return new WizardPackFolder
        {
            Window = window,
            FolderBox = (TextBox)window.FindName("PackFolderPath"),
            ChangeButton = (Button)window.FindName("ChangePackFolderButton"),
            Note = (TextBlock)window.FindName("PackFolderNote")
        };
    }

    private static void AssertWizardLocked(WizardPackFolder wizard, string expectedFolder, string caseName)
    {
        Assert(wizard.FolderBox.Text == expectedFolder, caseName + ": the wizard did not show the current folder.");
        Assert(wizard.FolderBox.IsReadOnly && !wizard.ChangeButton.IsEnabled,
            caseName + ": the wizard let the pack folder be changed.");
        Assert(wizard.Note.Text == ChangeOnModsTabNote, caseName + ": the wizard did not point to MODS & PACKS.");
    }

    private static void AssertWizardEditable(WizardPackFolder wizard, string expectedFolder, string caseName)
    {
        Assert(wizard.FolderBox.Text == expectedFolder, caseName + ": the wizard did not prefill the expected folder.");
        Assert(!wizard.FolderBox.IsReadOnly && wizard.ChangeButton.IsEnabled,
            caseName + ": the wizard did not let the pack folder be chosen.");
    }

    // Step 4 (a) A new data root with no packs is prefilled with the suggested folder.
    private static void CheckWizardNewLibrary(string caseRoot)
    {
        var folderCase = PrepareCase(caseRoot, string.Empty, installFixture: false);
        var suggestedFolder = Path.Combine(caseRoot, "suggested", "Packs");
        var wizard = OpenWizard(folderCase, suggestedFolder);
        try
        {
            AssertWizardEditable(wizard, suggestedFolder, "New library");
            Assert(!Directory.Exists(suggestedFolder), "Opening the wizard created the suggested folder.");
        }
        finally
        {
            wizard.Window.Close();
        }
    }

    // Step 4 (b) A library that already holds a pack keeps its folder, read-only.
    private static void CheckWizardInstalledLibrary(string caseRoot)
    {
        var folderCase = PrepareCase(caseRoot, string.Empty, installFixture: true);
        var wizard = OpenWizard(folderCase, Path.Combine(caseRoot, "suggested", "Packs"));
        try
        {
            AssertWizardLocked(wizard, folderCase.DataRoot, "Library with a pack");
        }
        finally
        {
            wizard.Window.Close();
        }
    }

    // A saved custom folder that is missing is shown read-only, as on the startup prompt.
    private static void CheckWizardMissingFolder(string caseRoot)
    {
        var missingFolder = Path.Combine(caseRoot, "gone", "packs");
        var folderCase = PrepareCase(caseRoot, missingFolder, installFixture: false);
        var wizard = OpenWizard(folderCase, Path.Combine(caseRoot, "suggested", "Packs"));
        try
        {
            AssertWizardLocked(wizard, missingFolder, "Missing custom folder");
            Assert(!Directory.Exists(Path.Combine(caseRoot, "gone")), "Opening the wizard created the missing folder.");
        }
        finally
        {
            wizard.Window.Close();
        }
    }

    // A saved custom folder with no packs is shown and stays editable.
    private static void CheckWizardSavedFolder(string caseRoot)
    {
        var savedFolder = Path.Combine(caseRoot, "saved");
        Directory.CreateDirectory(savedFolder);
        var folderCase = PrepareCase(caseRoot, savedFolder, installFixture: false);
        var wizard = OpenWizard(folderCase, Path.Combine(caseRoot, "suggested", "Packs"));
        try
        {
            AssertWizardEditable(wizard, savedFolder, "Saved empty folder");
        }
        finally
        {
            wizard.Window.Close();
        }
    }

    // Step 4 (c) A refused folder keeps the Packs step; an accepted one reaches Review.
    private static void CheckWizardRefusedFolder(string caseRoot)
    {
        var folderCase = PrepareCase(caseRoot, string.Empty, installFixture: false);
        var acceptedFolder = Path.Combine(caseRoot, "accepted");
        var wizard = OpenWizard(folderCase, acceptedFolder);
        try
        {
            var window = wizard.Window;
            // Go straight to the Packs step; the game-files step would need real game files.
            var showStep = typeof(GameSetupWindow).GetMethod("ShowStep", BindingFlags.Instance | BindingFlags.NonPublic);
            Assert(showStep != null, "Missing GameSetupWindow.ShowStep.");
            showStep.Invoke(window, new object[] { 2 });
            var packsStep = (Grid)window.FindName("PacksStep");
            var reviewStep = (Grid)window.FindName("ReviewStep");
            var status = (TextBlock)window.FindName("Status");
            var next = (Button)window.FindName("ContinueButton");

            wizard.FolderBox.Text = Path.Combine(folderCase.GameFolder, "Packs");
            next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            Assert(packsStep.Visibility == Visibility.Visible && reviewStep.Visibility != Visibility.Visible,
                "A refused pack folder left the Packs step.");
            Assert(status.Text.Length > 0, "A refused pack folder showed no reason.");
            Assert(!Directory.Exists(wizard.FolderBox.Text), "A refused pack folder was created.");

            wizard.FolderBox.Text = acceptedFolder;
            next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            Assert(reviewStep.Visibility == Visibility.Visible, "An accepted pack folder did not reach Review.");
            var review = ((TextBlock)window.FindName("ReviewPacks")).Text;
            Assert(review.Contains(acceptedFolder), "Review did not list the pack folder.");
            Assert(!Directory.Exists(acceptedFolder), "Validating the pack folder created it.");
            Assert(window.PackFolder == null, "The wizard reported a pack folder before setup finished.");
        }
        finally
        {
            wizard.Window.Close();
        }
    }

    private static void Assert(bool condition, string message)
    {
        if (!condition)
        {
            throw new Exception(message);
        }
    }
}
