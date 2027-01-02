using System.IO;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Automation.Provider;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using CoreCriticalModStudio;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;

// One MainWindow for the checks: a settings file in the check's own temporary folder and a
// made-up WorkFolderContext, so no check reads or writes this computer's real settings file,
// drives or registry, and no check ever makes a project in the real work folder. The work
// folder stays unset unless a check sets one.
internal static class CheckWindows
{
    public static MainWindow CreateWindow(string? root = null)
    {
        // Without a folder nothing is made: only a check that saves settings would make this one.
        root ??= Path.Combine(
            Path.GetTempPath(), "studio-window-" + Guid.NewGuid().ToString("N"));
        var settingsFile = Path.Combine(root,
            "window-settings-" + Guid.NewGuid().ToString("N") + ".json");
        var window = new MainWindow(
            new ModStudioSettings(settingsFile), () => FakeContext(root));
        // The real bridges need Python, which the made-up layouts don't have. A check that
        // needs other answers replaces these.
        window.MechEditor.CreateBridge = _ => new BridgeClient("bridge.py",
            (arguments, _, _) => Task.FromResult(ViewerChecks.WriteInspection(arguments)));
        window.CampaignEditor.CreateBridge = _ => CampaignSectionChecks.EmptyMapsBridge();
        return window;
    }

    public static WorkFolderContext FakeContext(
        string root, long? freeSpace = 100L << 30, IReadOnlyList<string>? oneDrive = null)
    {
        var driveRoot = WithSeparator(Path.GetFullPath(root));
        return new WorkFolderContext
        {
            DocumentsFolder = Path.Combine(root, "Documents"),
            UserProfileFolder = Path.Combine(root, "User"),
            OneDriveFolders = oneDrive ?? [],
            Drives = [new WorkFolderDrive(driveRoot, "NTFS", freeSpace, WorkFolderDriveKind.Fixed)],
            InstallRoot = Path.Combine(root, "Install"),
            LauncherDataRoot = Path.Combine(root, "AppData", "MW3Remaster"),
            PackLibraryFolder = Path.Combine(root, "Packs"),
            GameFolders = [Path.Combine(root, "Games", "MW3")],
            Mech3AxFolder = Path.Combine(root, "Mech3AX"),
            WriteProbe = _ => null,
            ResolveRealPath = path => Path.GetFullPath(path)
        };
    }

    public static string WithSeparator(string path) =>
        path.EndsWith(Path.DirectorySeparatorChar) ? path : path + Path.DirectorySeparatorChar;
}

// Checks the windows of the work-folder setup: the setup page (shown once, skip, closing,
// kept settings, failing save, accept, refusals, warnings), the five New/Import kinds by
// name, the taken name and its suggestion, a race on Create, the missing work folder, Open's
// start folder, the old picker way without a work folder, one shared settings object, and
// Enter/Esc plus the 800 x 500 layout of every window. No check opens a real dialog, takes
// the focus or waits for a person.
internal static class WorkFolderWindowChecks
{
    private const string SupportJson = """
        {
          "schema": "mw3-map-support-v1",
          "states": {
            "game": "Works in the game.",
            "saved": "Saved in the project, not used in game yet."
          },
          "fields": {
            "objects.placement": { "state": "game" },
            "lighting.time_of_day": { "state": "saved", "issue": 1019 }
          },
          "object_limit": null,
          "objects": {
            "c1": { "bunker": 3, "city_building": 9, "factory": 1,
              "repair_station": 4, "turret_srm": 8 },
            "c2": {}, "c3": {}, "c4": {}, "c4b": {}
          }
        }
        """;

    private const string CleanMapJson = """
        {
          "format": "MW3_MAP_PACK_V1",
          "pack_id": "check_map",
          "pack_title": "Check Map",
          "author": "Tester",
          "version": "1.0.0",
          "description": "A check map",
          "base_operation": "c1",
          "terrain": { "biome": "c1", "height_modifications": {} },
          "objectives": { "primary": [], "secondary": [], "briefing_text": "" },
          "drop_config": {},
          "assets": []
        }
        """;

    private const string DemoMapJson = """
        {
          "format": "MW3_MAP_PACK_V1",
          "pack_id": "check_map",
          "pack_title": "Check Map",
          "base_operation": "c1",
          "assets": []
        }
        """;

    private const string LooseMapJson = """
        {"pack_id":"My Pack!","pack_title":"Loose Map","base_operation":"desert",
         "assets":[{"asset_id":"a","asset_type":"bunker","x":1,"z":2}]}
        """;

    private const string MechTemplateJson =
        """{"version":1,"lods":[{},{}],"model":"hatamoto"}""";

    // The longest texts the windows can show, used for the 800 x 500 measurement.
    private const string LongestRefusal =
        "This drive can't be used, because Studio can't save projects safely on it. "
        + "Choose a folder on a built-in Windows drive (NTFS). "
        + "Network folders can't be used, because Studio can't save projects safely on them. "
        + "Choose a folder on a built-in Windows drive (NTFS).";

    public static Task Run(Application application)
    {
        Action<string>[] parts =
        [
            SetupShownOnceAndLoadProblem,
            SetupSkipCloseAndSettings,
            SetupAcceptAndRefusals,
            FiveKindsByName,
            NameWindowTakenAndBadNames,
            MapWindowInWorkFolder,
            RaceOnCreate,
            MissingWorkFolder,
            WindowErrorHandling,
            ChoicesAndWarnings,
            OpenStartFolder,
            OldWayWithoutWorkFolder,
            CancelledPickerKeepsTypedName,
            OneSettingsObject,
            ButtonsAndSize
        ];
        // A work folder's path may have 100 characters, more than the runner's temp folder leaves.
        var root = WorkFolderChecks.ShortRoot();
        var failures = new List<Exception>();
        foreach (var part in parts)
        {
            try { part(root); }
            catch (Exception error) { failures.Add(error); }
        }
        try { Directory.Delete(root, recursive: true); }
        catch (Exception error) { failures.Add(error); }
        if (failures.Count > 0)
            throw new AggregateException("Some work folder windows failed.", failures);
        return Task.CompletedTask;
    }

    // The setup page opens once after the main window is shown, also when Blender or Mech3AX
    // is already set, and a load problem is shown once.
    private static void SetupShownOnceAndLoadProblem(string root)
    {
        var folder = Folder(root, "setup-once");
        var window = CheckWindows.CreateWindow(folder);
        try
        {
            int shown = 0;
            window.ShowSetupDialog = _ => { shown++; return true; };
            window.ShowSetupIfNeeded();
            Require(shown == 1, "The setup page did not open while setup_seen is 0.");

            // People who already have a program set still get the page.
            var withTools = Path.Combine(folder, "tools-settings.json");
            File.WriteAllText(withTools,
                """{"blender": "C:\\Blender\\blender.exe", "mech3ax": "C:\\Mech3AX"}""");
            var toolsWindow = new MainWindow(new ModStudioSettings(withTools),
                () => CheckWindows.FakeContext(folder));
            try
            {
                int shownWithTools = 0;
                toolsWindow.ShowSetupDialog = _ => { shownWithTools++; return true; };
                toolsWindow.ShowSetupIfNeeded();
                Require(shownWithTools == 1,
                    "The setup page did not open although only programs were set.");
            }
            finally { toolsWindow.Close(); }

            // A settings file that already saw page 1 keeps the page closed.
            var seenFile = Path.Combine(folder, "seen-settings.json");
            File.WriteAllText(seenFile, """{"setup_seen": 1}""");
            var seenWindow = new MainWindow(new ModStudioSettings(seenFile),
                () => CheckWindows.FakeContext(folder));
            try
            {
                int shownSeen = 0;
                seenWindow.ShowSetupDialog = _ => { shownSeen++; return true; };
                seenWindow.ShowSetupIfNeeded();
                Require(shownSeen == 0, "The setup page opened although setup_seen is 1.");
            }
            finally { seenWindow.Close(); }

            // A save that could not read the old file says so, once.
            var brokenFile = Path.Combine(folder, "broken-settings.json");
            File.WriteAllText(brokenFile, "{ not json");
            var brokenWindow = new MainWindow(new ModStudioSettings(brokenFile),
                () => CheckWindows.FakeContext(folder));
            try
            {
                var problems = new List<string>();
                brokenWindow.ShowFolderProblem = problems.Add;
                brokenWindow.ShowLoadProblemOnce();
                brokenWindow.ShowLoadProblemOnce();
                Require(problems.Count == 1
                    && problems[0].Contains("could not be read", StringComparison.Ordinal),
                    "The load problem was not shown exactly once.");
            }
            finally { brokenWindow.Close(); }

            // A settings file that is locked when Studio starts: the load is tried for up
            // to a second, then the load problem is shown and the setup page stays closed.
            var lockedAtStart = Path.Combine(folder, "locked-at-start.json");
            File.WriteAllText(lockedAtStart,
                """{"setup_seen": 1, "blender": "C:\\Tools\\blender.exe"}""");
            using (new FileStream(lockedAtStart, FileMode.Open, FileAccess.Read, FileShare.None))
            {
                var lockedWindow = new MainWindow(new ModStudioSettings(lockedAtStart),
                    () => CheckWindows.FakeContext(folder));
                try
                {
                    var problems = new List<string>();
                    lockedWindow.ShowFolderProblem = problems.Add;
                    int shownLocked = 0;
                    lockedWindow.ShowSetupDialog = _ => { shownLocked++; return true; };
                    lockedWindow.ShowSetupIfNeeded();
                    Require(shownLocked == 0,
                        "The setup page opened although the settings file was locked at start.");
                    Require(problems.Count == 1
                        && problems[0].Contains("could not be read", StringComparison.Ordinal),
                        "The load problem of a file locked at start was not shown: "
                        + string.Join(";", problems));
                }
                finally { lockedWindow.Close(); }
            }

            // The load problem is also shown when setup_seen is 1.
            var fieldProblemFile = Path.Combine(folder, "field-problem.json");
            File.WriteAllText(fieldProblemFile,
                """{"setup_seen": 1, "blender": "relative\\blender.exe"}""");
            var fieldWindow = new MainWindow(new ModStudioSettings(fieldProblemFile),
                () => CheckWindows.FakeContext(folder));
            try
            {
                var problems = new List<string>();
                fieldWindow.ShowFolderProblem = problems.Add;
                int shownField = 0;
                fieldWindow.ShowSetupDialog = _ => { shownField++; return true; };
                fieldWindow.ShowSetupIfNeeded();
                Require(shownField == 0 && problems.Count == 1
                    && problems[0].Contains("could not be read", StringComparison.Ordinal),
                    "The load problem was not shown when setup_seen is 1: "
                    + string.Join(";", problems));
            }
            finally { fieldWindow.Close(); }
        }
        finally { window.Close(); }
    }

    // Skip and closing the setup window both record the page and keep the existing settings;
    // a failing save on Skip shows a message and never crashes; from the settings page the
    // second button is Cancel and changes nothing.
    private static void SetupSkipCloseAndSettings(string root)
    {
        var folder = Folder(root, "setup-skip");
        var context = CheckWindows.FakeContext(folder);
        var settingsFile = Path.Combine(folder, "settings.json");
        File.WriteAllText(settingsFile,
            """{"blender": "C:\\Tools\\blender.exe", "unknown_kept": 7}""");

        var skipWindow = new SetupWindow(new ModStudioSettings(settingsFile), () => context, false);
        SectionChecks.Click(skipWindow.SkipButton);
        Require(skipWindow.Choice == SetupChoice.Skipped, "Skip did not record itself.");
        var afterSkip = new ModStudioSettings(settingsFile);
        var kept = JsonNode.Parse(File.ReadAllText(settingsFile))!;
        Require(afterSkip.SetupSeen == 1 && afterSkip.Blender == @"C:\Tools\blender.exe"
            && kept["unknown_kept"]!.GetValue<int>() == 7,
            "Skip did not save setup_seen, or lost the existing settings.");

        // Closing the setup window counts as Skip and saves setup_seen, proven with a fresh
        // settings file that has no setup_seen yet.
        var closeFile = Path.Combine(folder, "close-settings.json");
        File.WriteAllText(closeFile, """{"blender": "C:\\Tools\\blender.exe"}""");
        var closeWindow = new SetupWindow(new ModStudioSettings(closeFile),
            () => context, false);
        closeWindow.Close();
        Require(closeWindow.Choice == SetupChoice.Skipped
            && new ModStudioSettings(closeFile).SetupSeen == 1,
            "Closing the setup window did not save setup_seen.");

        var before = File.ReadAllText(settingsFile);
        var pageWindow = new SetupWindow(new ModStudioSettings(settingsFile), () => context, true);
        Require((string)pageWindow.SkipButton.Content == "Cancel",
            "The settings page's second button is not Cancel.");
        pageWindow.Close();
        Require(pageWindow.Choice == SetupChoice.Cancelled
            && File.ReadAllText(settingsFile) == before,
            "Cancel from the settings page changed the settings.");

        // A save that fails on Skip shows a message, never crashes.
        var blockedFile = Path.Combine(folder, "blocked", "settings.json");
        Directory.CreateDirectory(Path.GetDirectoryName(blockedFile)!);
        Directory.CreateDirectory(blockedFile);
        var blockedWindow = new SetupWindow(new ModStudioSettings(blockedFile),
            () => context, false);
        var messages = new List<string>();
        blockedWindow.ShowSetupMessage = messages.Add;
        SectionChecks.Click(blockedWindow.SkipButton);
        Require(messages.Count == 1
            && messages[0].Contains("couldn't be saved", StringComparison.Ordinal),
            "A failing save on Skip did not show a message.");
        Require(blockedWindow.Choice == SetupChoice.Skipped,
            "Skip did not finish after a failed save.");

        // After that failed save a later save of another field must not write setup_seen.
        var blockedSettings = blockedWindow.Settings;
        Directory.Delete(blockedFile);
        blockedSettings.Blender = @"C:\Blender\blender.exe";
        blockedSettings.Save();
        var afterLaterSave = JsonNode.Parse(File.ReadAllText(blockedFile))!.AsObject();
        Require(afterLaterSave["blender"]!.GetValue<string>() == @"C:\Blender\blender.exe"
            && afterLaterSave["setup_seen"] is null,
            "A failed Skip save left setup_seen changed, so a later save wrote it: "
            + File.ReadAllText(blockedFile));
    }

    // "Use this folder" prepares the folder and saves work_folder and setup_seen; a refused
    // folder shows WorkFolder.Check's reason and stays open; warnings don't block.
    private static void SetupAcceptAndRefusals(string root)
    {
        var folder = Folder(root, "setup-accept");
        var context = CheckWindows.FakeContext(folder);
        var settingsFile = Path.Combine(folder, "settings.json");
        var work = Path.Combine(folder, "My Work Folder");

        var window = new SetupWindow(new ModStudioSettings(settingsFile), () => context, false);
        window.PickSetupFolder = () => work;
        SectionChecks.Click(window.ChooseButton);
        Require(window.Folder == work, "Choose folder… did not set the path.");
        Require(window.UseButton.IsEnabled,
            "A good folder was refused: " + window.ReasonText.Text);
        SectionChecks.Click(window.UseButton);
        Require(window.Choice == SetupChoice.Accepted, "Use this folder did not accept.");
        Require(Directory.Exists(Path.Combine(work, WorkFolder.MechsName))
            && Directory.Exists(Path.Combine(work, WorkFolder.MapsName))
            && Directory.Exists(Path.Combine(work, WorkFolder.CampaignsName))
            && Directory.Exists(Path.Combine(work, WorkFolder.ContentName)),
            "Prepare did not create the four subfolders.");
        var saved = new ModStudioSettings(settingsFile);
        Require(saved.WorkFolder == work && saved.SetupSeen == 1,
            "Use this folder did not save work_folder and setup_seen.");

        var pageWindow = new SetupWindow(saved, () => context, true);
        Require(pageWindow.Folder == work, "Settings… did not start with the folder in use.");
        pageWindow.Close();

        // A refused folder shows the reason and keeps Use this folder off.
        var refused = Path.Combine(folder, "Install", "work");
        var reason = WorkFolder.Check(refused, context);
        Require(reason is not null, "The install folder was not refused in the fixture.");
        var refusedWindow = new SetupWindow(
            new ModStudioSettings(settingsFile), () => context, false);
        refusedWindow.PickSetupFolder = () => refused;
        SectionChecks.Click(refusedWindow.ChooseButton);
        Require(!refusedWindow.UseButton.IsEnabled
            && refusedWindow.ReasonText.Text == reason,
            "The refusal reason was not shown, or Use this folder stayed enabled.");
        refusedWindow.Close();
        Require(refusedWindow.Choice != SetupChoice.Accepted,
            "A refused folder was accepted.");

        // When the save fails after Prepare, the window stays open with the reason.
        var blockedFile = Path.Combine(folder, "blocked2", "settings.json");
        Directory.CreateDirectory(blockedFile);
        var blockedSettings = new ModStudioSettings(blockedFile);
        var blockedWindow = new SetupWindow(blockedSettings, () => context, false);
        blockedWindow.ShowSetupMessage = _ => { };
        var another = Path.Combine(folder, "Another Work");
        blockedWindow.PickSetupFolder = () => another;
        SectionChecks.Click(blockedWindow.ChooseButton);
        SectionChecks.Click(blockedWindow.UseButton);
        Require(blockedWindow.Choice is null
            && blockedWindow.ReasonText.Text.Contains("couldn't be saved",
                StringComparison.Ordinal),
            "A failed save did not keep the window open with the reason.");
        Require(blockedSettings.WorkFolder is null && blockedSettings.SetupSeen == 0,
            "A failed save left the new work folder in use.");
        Require(Directory.Exists(Path.Combine(another, WorkFolder.MapsName)),
            "Prepare did not run before the failed save.");
        blockedWindow.Close();

        // Low free space warns but doesn't block.
        var lowContext = CheckWindows.FakeContext(folder, freeSpace: 1L << 30);
        var lowWindow = new SetupWindow(new ModStudioSettings(settingsFile),
            () => lowContext, false);
        lowWindow.PickSetupFolder = () => work;
        SectionChecks.Click(lowWindow.ChooseButton);
        Require(lowWindow.WarningText.Text.Contains("5 GB", StringComparison.Ordinal)
            && lowWindow.UseButton.IsEnabled
            && lowWindow.FreeSpaceText.Text.Contains("GB", StringComparison.Ordinal),
            "The low-space warning was not shown, or blocked the folder.");
        lowWindow.Close();

        // A OneDrive folder warns but can still be used.
        var oneDrive = Path.Combine(folder, "OneDrive");
        var oneDriveContext = CheckWindows.FakeContext(folder, oneDrive: [oneDrive]);
        var oneDriveFolder = Path.Combine(oneDrive, "Work");
        var odWindow = new SetupWindow(
            new ModStudioSettings(settingsFile), () => oneDriveContext, false);
        odWindow.PickSetupFolder = () => oneDriveFolder;
        SectionChecks.Click(odWindow.ChooseButton);
        Require(odWindow.WarningText.Text.Contains("OneDrive", StringComparison.Ordinal)
            && odWindow.UseButton.IsEnabled,
            "The OneDrive warning was not shown, or blocked the folder.");
        odWindow.Close();

        // Free space that can't be read says so and doesn't block.
        var unreadable = CheckWindows.FakeContext(folder, freeSpace: null);
        var unWindow = new SetupWindow(new ModStudioSettings(settingsFile),
            () => unreadable, false);
        unWindow.PickSetupFolder = () => work;
        SectionChecks.Click(unWindow.ChooseButton);
        Require(unWindow.FreeSpaceText.Text.Contains("can't be read", StringComparison.Ordinal)
            && unWindow.UseButton.IsEnabled,
            "Unreadable free space was not said, or blocked the folder.");
        unWindow.Close();
    }

    // With a work folder set, all five New/Import commands use the name: the folder
    // WorkFolder.FolderFor gives, with the right title and ID for each kind.
    private static void FiveKindsByName(string root)
    {
        var folder = Folder(root, "five-kinds");
        var work = Path.Combine(folder, "work");
        WorkFolder.Prepare(work, CheckWindows.FakeContext(folder));
        var window = CheckWindows.CreateWindow(folder);
        window.Settings.WorkFolder = work;
        window.AskToSaveChanges = () => MessageBoxResult.No;
        var layout = MakeLayout(folder);
        window.MapEditor.Layout = layout;
        window.LoadMapSupport = _ => MapSupport.Parse(SupportJson);
        window.CampaignEditor.ResolveLauncherInputs = () =>
            throw new InvalidDataException("No launcher settings in this check.");
        Directory.CreateDirectory(layout.TemplatePath);
        File.WriteAllText(Path.Combine(layout.TemplatePath, "project.example.json"),
            MechTemplateJson);
        var demoFile = layout.MapDemoPath;
        Directory.CreateDirectory(Path.GetDirectoryName(demoFile)!);
        File.WriteAllText(demoFile, DemoMapJson);
        var looseFile = Path.Combine(folder, "loose.json");
        File.WriteAllText(looseFile, LooseMapJson);
        window.PickFile = _ => looseFile;

        var dialogs = new List<NewProjectDialogRequest>();
        var names = new Queue<string>(["New Mech", "Iron March", "Check Map", "Check Map 2",
            "Imported Map"]);
        window.ShowNewProjectDialog = request =>
        {
            dialogs.Add(request);
            return new NewProjectChoice(NewProjectDialogResult.Create, names.Dequeue());
        };
        window.ShowNewMapDialog = _ =>
            new NewMapChoice("Dust Bowl", "dust_bowl", "c1", MapTemplates.Blank);
        try
        {
            // Mech: only the folder comes from the name.
            Click(window.NewMechMenuItem);
            var mechFolder = Path.Combine(work, WorkFolder.MechsName, "New Mech");
            Require(window.MechEditor.Project is { } mech
                && mech.Folder == Path.GetFullPath(mechFolder),
                "New mech was not created by name in the work folder's Mechs folder.");
            Require(dialogs.Count == 1
                && dialogs[0].Title == "New mech"
                && dialogs[0].KindFolder == Path.Combine(work, WorkFolder.MechsName)
                && dialogs[0].InitialName == "New Mech",
                "The name window was not asked for the mech with the right folder and name.");

            // Campaign: folder, title and ID come from the name.
            Click(window.NewCampaignMenuItem);
            var campaignFolder = Path.Combine(work, WorkFolder.CampaignsName, "Iron March");
            Require(window.CampaignEditor.Project is { } campaign
                && campaign.Folder == Path.GetFullPath(campaignFolder)
                && campaign.Title == "Iron March" && campaign.Id == "iron_march",
                "The campaign did not take folder, title and ID from the name.");

            // Map…: the title in the New map window names the folder; the ID stays its own field.
            Click(window.NewMapMenuItem);
            var mapFolder = Path.Combine(work, WorkFolder.MapsName, "Dust Bowl");
            Require(window.MapEditor.Project is { } map
                && map.Folder == Path.GetFullPath(mapFolder)
                && map.Title == "Dust Bowl" && map.Id == "dust_bowl",
                "New map was not created by its title in the Maps folder, with its own ID.");

            // Map demo: folder, title and a new ID, so two copies have two IDs.
            Click(window.NewMapDemoMenuItem);
            var demo1 = Path.Combine(work, WorkFolder.MapsName, "Check Map");
            Require(window.MapEditor.Project is { } firstDemo
                && firstDemo.Folder == Path.GetFullPath(demo1)
                && firstDemo.Title == "Check Map" && firstDemo.Id == "check_map",
                "The demo copy did not get the name as folder and title with a new ID.");
            Click(window.NewMapDemoMenuItem);
            var demo2 = Path.Combine(work, WorkFolder.MapsName, "Check Map 2");
            Require(window.MapEditor.Project is { } secondDemo
                && secondDemo.Folder == Path.GetFullPath(demo2)
                && secondDemo.Id == "check_map_2",
                "A demo made twice did not get two IDs.");

            // A demo copy for another folder gets the typed title and its own ID too.
            var otherFolder = Path.Combine(folder, "other-folder");
            window.PickFolder = _ => otherFolder;
            var byName = window.ShowNewProjectDialog;
            window.ShowNewProjectDialog = _ => new NewProjectChoice(
                NewProjectDialogResult.ChooseAnotherFolder, "Far Map");
            Click(window.NewMapDemoMenuItem);
            Require(window.MapEditor.Project is { Title: "Far Map", Id: "far_map" } far
                && far.Folder == Path.GetFullPath(otherFolder),
                "The demo copy in another folder lost the typed name.");
            window.ShowNewProjectDialog = byName;

            // Import map: folder and title from the name; the ID stays as imported.
            Click(window.ImportMapMenuItem);
            var importFolder = Path.Combine(work, WorkFolder.MapsName, "Imported Map");
            Require(window.MapEditor.Project is { } imported
                && imported.Folder == Path.GetFullPath(importFolder)
                && imported.Title == "Imported Map" && imported.Id == "my_pack",
                "The import got the name as folder and title but did not keep its own ID.");
        }
        finally { window.Close(); }
    }

    // The name window: the full path, CheckName's reason while typing, the exact taken-name
    // message with its suggestion button, Enter creates and Esc cancels.
    private static void NameWindowTakenAndBadNames(string root)
    {
        var folder = Folder(root, "name-window");
        var maps = Path.Combine(folder, "Maps");
        Directory.CreateDirectory(Path.Combine(maps, "Iron Ridge Outpost"));
        File.WriteAllText(Path.Combine(maps, "Iron Ridge Outpost 2"), "file");
        var window = new NewProjectWindow(new NewProjectDialogRequest(
            "Map demo", maps, "Iron Ridge Outpost"));
        try
        {
            Require(!window.CreateButton.IsEnabled, "A taken name left Create enabled.");
            Require(window.TakenRow.Visibility == Visibility.Visible
                && window.TakenText.Text == "A project with this name already exists.",
                "The taken-name message is not the exact sentence.");
            Require(window.PathText.Text == Path.Combine(maps, "Iron Ridge Outpost"),
                "The path did not show the folder that would be created.");
            SectionChecks.Click(window.SuggestButton);
            Require(window.NameEditor.Text == "Iron Ridge Outpost 3",
                "The suggestion button did not fill in the next free name.");
            Require(window.CreateButton.IsEnabled, "Create stayed off after the suggestion.");
            Require(window.PathText.Text == Path.Combine(maps, "Iron Ridge Outpost 3"),
                "The path did not follow the suggested name.");

            foreach (var bad in new[]
            {
                "", "con", "a/b", " lead", "trail ", "trail.", new string('x', 61)
            })
            {
                window.NameEditor.Text = bad;
                Require(!window.CreateButton.IsEnabled
                    && window.NameError.Text == (NewProjectFolder.CheckName(bad) ?? "!"),
                    $"The bad name \"{bad}\" was not refused with CheckName's reason.");
            }
            window.NameEditor.Text = "Fresh Name";
            Require(window.CreateButton.IsEnabled && window.NameError.Text == "",
                "A good name was refused.");
            Require(window.CreateButton.IsDefault && window.CancelButton.IsCancel,
                "Create is not the default button, or Cancel does not answer Esc.");
            SectionChecks.Click(window.CreateButton);
            Require(window.Choice is { } made && made.Result == NewProjectDialogResult.Create
                && made.Name == "Fresh Name",
                "Enter did not create with the typed name.");
        }
        finally { if (window.Choice is null) window.Close(); }

        // Esc cancels.
        var cancelled = new NewProjectWindow(new NewProjectDialogRequest("New mech", maps, "X"));
        cancelled.Close();
        Require(cancelled.Choice is { } cancelledChoice
            && cancelledChoice.Result == NewProjectDialogResult.Cancel,
            "Esc/closing did not cancel the name window.");

        // "Choose another folder…" has a result of its own.
        var other = new NewProjectWindow(new NewProjectDialogRequest("New mech", maps, "X"));
        SectionChecks.Click(other.ChooseFolderButton);
        Require(other.Choice is { } otherChoice
            && otherChoice.Result == NewProjectDialogResult.ChooseAnotherFolder
            && otherChoice.Name == "X",
            "\"Choose another folder…\" did not return its own result.");
    }

    // The New Map window when the map goes into the work folder: path, CheckName's reason,
    // the taken-name message with its button, and "Choose another folder…".
    private static void MapWindowInWorkFolder(string root)
    {
        var folder = Folder(root, "map-window-work");
        var maps = Path.Combine(folder, "Maps");
        Directory.CreateDirectory(Path.Combine(maps, "Dust Bowl"));
        var support = MapSupport.Parse(SupportJson);

        var window = new NewMapWindow(new NewMapDialogRequest(support, maps));
        try
        {
            Require(window.FolderPanel.Visibility == Visibility.Visible
                && window.ChooseFolderButton.Visibility == Visibility.Visible,
                "The map window did not show the folder UI in the work folder.");
            window.TitleEditor.Text = "Dust Bowl";
            Require(window.PathText.Text == Path.Combine(maps, "Dust Bowl"),
                "The map window did not show the full path.");
            Require(window.TakenRow.Visibility == Visibility.Visible
                && window.TakenText.Text == "A project with this name already exists."
                && !window.OkButton.IsEnabled,
                "A taken map title did not show the message or kept OK on.");
            SectionChecks.Click(window.SuggestButton);
            Require(window.TitleEditor.Text == "Dust Bowl 2" && window.OkButton.IsEnabled,
                "The suggestion button did not fill in the next free title.");
            window.TitleEditor.Text = "bad/title";
            Require(window.FolderNameError.Text == NewProjectFolder.CheckName("bad/title")
                && !window.OkButton.IsEnabled,
                "CheckName's reason was not shown for a title that can't make a folder.");
            window.TitleEditor.Text = "Good Map";
            Require(window.OkButton.IsEnabled && window.FolderNameError.Text == "",
                "A good title was refused in the work folder.");
            Require(window.OkButton.IsDefault && window.CancelButton.IsCancel,
                "OK is not the default button, or Cancel does not answer Esc.");
            SectionChecks.Click(window.ChooseFolderButton);
            Require(window.Choice is { } mapChoice
                && mapChoice.InAnotherFolder
                && mapChoice.Title == "Good Map",
                "\"Choose another folder…\" did not return its own result.");
        }
        finally { if (window.Choice is null) window.Close(); }

        // Without a work folder the window looks and works as before.
        var plain = new NewMapWindow(new NewMapDialogRequest(support));
        try
        {
            Require(plain.FolderPanel.Visibility == Visibility.Collapsed
                && plain.ChooseFolderButton.Visibility == Visibility.Collapsed,
                "Without a work folder the map window shows folder UI.");
            Require(plain.OkButton.IsDefault && plain.CancelButton.IsCancel,
                "OK/Cancel lost their Enter/Esc roles without a work folder.");
            plain.TitleEditor.Text = "Dust Bowl";
            Require(plain.TakenRow.Visibility == Visibility.Collapsed && plain.OkButton.IsEnabled,
                "Without a work folder a taken name changed the window.");
            SectionChecks.Click(plain.OkButton);
            Require(plain.Choice is { InAnotherFolder: false },
                "OK did not create without a work folder.");
        }
        finally { if (plain.Choice is null) plain.Close(); }
    }

    // A folder that appears right before Create: say why and return to the window with the
    // name still typed.
    private static void RaceOnCreate(string root)
    {
        var folder = Folder(root, "race");
        var work = Path.Combine(folder, "work");
        WorkFolder.Prepare(work, CheckWindows.FakeContext(folder));
        var window = CheckWindows.CreateWindow(folder);
        window.Settings.WorkFolder = work;
        window.AskToSaveChanges = () => MessageBoxResult.No;
        var layout = MakeLayout(folder);
        window.MapEditor.Layout = layout;
        Directory.CreateDirectory(layout.TemplatePath);
        File.WriteAllText(Path.Combine(layout.TemplatePath, "project.example.json"),
            MechTemplateJson);
        var problems = new List<string>();
        window.ShowFolderProblem = problems.Add;
        var dialogs = new List<NewProjectDialogRequest>();
        int calls = 0;
        window.ShowNewProjectDialog = request =>
        {
            dialogs.Add(request);
            calls++;
            if (calls == 1)
            {
                Directory.CreateDirectory(Path.Combine(request.KindFolder, request.InitialName));
                return new NewProjectChoice(NewProjectDialogResult.Create, request.InitialName);
            }
            return null;
        };
        try
        {
            Click(window.NewMechMenuItem);
            Require(problems.Count == 1
                && problems[0].Contains("already exists", StringComparison.Ordinal),
                "A folder that appeared before Create was not reported: "
                + string.Join(";", problems));
            Require(dialogs.Count == 2 && dialogs[1].InitialName == dialogs[0].InitialName,
                "The failed Create did not return to the window with the name still typed.");
            Require(window.MechEditor.Project is null, "A refused Create opened a project.");
        }
        finally { window.Close(); }
    }

    // A saved work folder that is gone: say so at the next New project, offer the settings
    // page or the picker, never make it again silently and never clear the setting.
    private static void MissingWorkFolder(string root)
    {
        var folder = Folder(root, "missing-work");
        var gone = Path.Combine(folder, "gone-work");
        Directory.CreateDirectory(gone);
        var layout = MakeLayout(folder);
        Directory.CreateDirectory(layout.TemplatePath);
        File.WriteAllText(Path.Combine(layout.TemplatePath, "project.example.json"),
            MechTemplateJson);

        var window = CheckWindows.CreateWindow(folder);
        window.Settings.WorkFolder = gone;
        window.AskToSaveChanges = () => MessageBoxResult.No;
        window.MapEditor.Layout = layout;
        var asked = new List<string>();
        window.AskMissingWorkFolder = saved =>
        {
            asked.Add(saved);
            return MissingWorkFolderChoice.Picker;
        };
        var target = Path.Combine(folder, "picked");
        window.PickFolder = _ => target;
        Directory.Delete(gone);
        try
        {
            Click(window.NewMechMenuItem);
            Require(asked.SequenceEqual([gone]),
                "The missing work folder was not reported at the next New project.");
            Require(window.MechEditor.Project is { } picked
                && picked.Folder == Path.GetFullPath(target),
                "The picker was not used after the missing work folder was reported.");
            Require(!Directory.Exists(gone),
                "The missing work folder was made again silently.");
            Require(window.Settings.WorkFolder == gone,
                "The missing work folder setting was cleared by itself.");
        }
        finally { window.Close(); }

        // Cancel, also in the settings page, makes nothing and opens no picker.
        foreach (var answer in new[]
        {
            MissingWorkFolderChoice.Cancel, MissingWorkFolderChoice.ChooseFolder
        })
        {
            var cancelled = CheckWindows.CreateWindow(folder);
            cancelled.Settings.WorkFolder = gone;
            cancelled.MapEditor.Layout = layout;
            cancelled.AskMissingWorkFolder = _ => answer;
            cancelled.ShowSetupDialog = _ => false;
            int pickers = 0;
            cancelled.PickFolder = _ => { pickers++; return null; };
            try
            {
                Click(cancelled.NewMechMenuItem);
                Require(pickers == 0 && cancelled.MechEditor.Project is null,
                    $"{answer} without a new work folder went on.");
            }
            finally { cancelled.Close(); }
        }

        // "Choose folder…" opens the settings page; a folder chosen there is used by name.
        var window2 = CheckWindows.CreateWindow(folder);
        window2.Settings.WorkFolder = gone;
        window2.AskToSaveChanges = () => MessageBoxResult.No;
        window2.MapEditor.Layout = layout;
        var newWork = Path.Combine(folder, "new-work");
        window2.AskMissingWorkFolder = _ => MissingWorkFolderChoice.ChooseFolder;
        int setups = 0;
        window2.ShowSetupDialog = fromPage =>
        {
            setups++;
            Require(fromPage, "The settings page was not opened for the missing work folder.");
            Directory.CreateDirectory(newWork);
            window2.Settings.WorkFolder = newWork;
            return true;
        };
        var dialogs = new List<NewProjectDialogRequest>();
        window2.ShowNewProjectDialog = request =>
        {
            dialogs.Add(request);
            return new NewProjectChoice(NewProjectDialogResult.Create, request.InitialName);
        };
        try
        {
            Click(window2.NewMechMenuItem);
            Require(setups == 1, "The settings page was not offered for the missing work folder.");
            Require(dialogs.Count == 1
                && dialogs[0].KindFolder == Path.Combine(newWork, WorkFolder.MechsName),
                "After a new work folder was chosen the project was not made by name in it.");
            Require(window2.MechEditor.Project is { } named
                && named.Folder == Path.GetFullPath(
                    Path.Combine(newWork, WorkFolder.MechsName, "New Mech")),
                "The mech was not created in the new work folder.");
        }
        finally { window2.Close(); }
    }

    // File system errors stay inside the windows: creating the windows with given settings
    // reads no settings file, Open's picker error shows in the section, the setup window
    // shows a computer error as its reason, and the name windows show an unreadable folder
    // as text with Create/OK off.
    private static void WindowErrorHandling(string root)
    {
        // Creating MainWindow, the sections and the map panels with given settings must not
        // read the real settings file first.
        var noReadFolder = Folder(root, "no-read");
        var noReadFile = Path.Combine(noReadFolder, "settings.json");
        File.WriteAllText(noReadFile, """{"setup_seen": 1}""");
        var noReadSettings = new ModStudioSettings(noReadFile);
        int readsBefore = ModStudioSettings.FilesRead;
        var noReadWindow = new MainWindow(noReadSettings,
            () => CheckWindows.FakeContext(noReadFolder));
        _ = new MapViewPanel(noReadSettings);
        _ = new MapSection();
        _ = new MechSection();
        _ = new MapExportPanel();
        Require(ModStudioSettings.FilesRead == readsBefore,
            "Creating the windows with given settings read a settings file first.");
        noReadWindow.Close();

        // File > Open: an error from the picker shows in the section and never leaves the
        // event handler.
        var openFolder = Folder(root, "open-error");
        var openWindow = CheckWindows.CreateWindow(openFolder);
        openWindow.AskToSaveChanges = () => MessageBoxResult.No;
        openWindow.PickFolder = _ => throw new IOException("simulated picker failure");
        try
        {
            SelectRail(openWindow.MapRailItem);
            Click(openWindow.OpenMenuItem);
            Require(openWindow.MapEditor.Status.Text.Contains(
                "simulated picker failure", StringComparison.Ordinal),
                "Open's picker error was not shown in the section: "
                + openWindow.MapEditor.Status.Text);
        }
        finally { openWindow.Close(); }

        // The setup window: an error while reading the computer shows as the reason.
        var setupFolder = Folder(root, "setup-error");
        var setupFile = Path.Combine(setupFolder, "settings.json");
        var presetWork = Path.Combine(setupFolder, "work");
        File.WriteAllText(setupFile,
            $@"{{""work_folder"": ""{presetWork.Replace("\\", "\\\\")}""}}");
        var setupWindow = new SetupWindow(new ModStudioSettings(setupFile),
            () => throw new IOException("simulated computer failure"), false);
        try
        {
            Require(setupWindow.ReasonText.Text.Contains("simulated computer failure",
                StringComparison.Ordinal) && !setupWindow.UseButton.IsEnabled,
                "A computer error at start was not shown as the reason: "
                + setupWindow.ReasonText.Text);
            setupWindow.PickSetupFolder = () => Path.Combine(setupFolder, "other");
            SectionChecks.Click(setupWindow.ChooseButton);
            Require(setupWindow.ReasonText.Text.Contains("simulated computer failure",
                StringComparison.Ordinal) && !setupWindow.UseButton.IsEnabled,
                "Choose folder… did not show the computer error as the reason: "
                + setupWindow.ReasonText.Text);
        }
        finally { setupWindow.Close(); }

        // The same without a saved folder, when already the suggestion fails; then an error
        // from the folder picker.
        var suggestWindow = new SetupWindow(
            new ModStudioSettings(Path.Combine(setupFolder, "no-settings.json")),
            () => throw new IOException("simulated suggestion failure"), false);
        try
        {
            Require(suggestWindow.ReasonText.Text.Contains("simulated suggestion failure",
                StringComparison.Ordinal) && !suggestWindow.UseButton.IsEnabled,
                "An error while suggesting a folder was not shown: "
                + suggestWindow.ReasonText.Text);
            suggestWindow.PickSetupFolder =
                () => throw new IOException("simulated setup picker failure");
            SectionChecks.Click(suggestWindow.ChooseButton);
            Require(suggestWindow.ReasonText.Text.Contains("simulated setup picker failure",
                StringComparison.Ordinal),
                "The setup's picker error was not shown: " + suggestWindow.ReasonText.Text);
        }
        finally { suggestWindow.Close(); }

        // The name windows: an unreadable folder shows as text, with Create/OK off, and the
        // suggestion button never throws.
        var mapsFolder = Folder(root, "unreadable-maps");
        var maps = Path.Combine(mapsFolder, "Maps");
        Directory.CreateDirectory(maps);
        var deny = new FileSystemAccessRule(
            new SecurityIdentifier(WellKnownSidType.WorldSid, null),
            FileSystemRights.ListDirectory, AccessControlType.Deny);
        var mapsInfo = new DirectoryInfo(maps);
        var acl = mapsInfo.GetAccessControl();
        acl.AddAccessRule(deny);
        mapsInfo.SetAccessControl(acl);
        try
        {
            var project = new NewProjectWindow(
                new NewProjectDialogRequest("New mech", maps, "Fresh"));
            try
            {
                Require(!project.CreateButton.IsEnabled && project.NameError.Text.Length > 0,
                    "An unreadable folder was not shown as text in the name window: '"
                    + project.NameError.Text + "'");
                SectionChecks.Click(project.SuggestButton);
                Require(!project.CreateButton.IsEnabled && project.NameError.Text.Length > 0,
                    "The suggestion button left the error out of the window.");
            }
            finally { if (project.Choice is null) project.Close(); }

            var mapDialog = new NewMapWindow(
                new NewMapDialogRequest(MapSupport.Parse(SupportJson), maps));
            try
            {
                mapDialog.TitleEditor.Text = "Good Map";
                Require(!mapDialog.OkButton.IsEnabled && mapDialog.FolderNameError.Text.Length > 0,
                    "An unreadable folder was not shown as text in the map window: '"
                    + mapDialog.FolderNameError.Text + "'");
                SectionChecks.Click(mapDialog.SuggestButton);
                Require(!mapDialog.OkButton.IsEnabled && mapDialog.FolderNameError.Text.Length > 0,
                    "The map window's suggestion button left the error out of the window.");
            }
            finally { if (mapDialog.Choice is null) mapDialog.Close(); }
        }
        finally
        {
            var current = mapsInfo.GetAccessControl();
            current.RemoveAccessRule(deny);
            mapsInfo.SetAccessControl(current);
        }
    }

    // Choices and warnings: Cancel in the settings page ends the command after "Choose
    // folder…" even when the old folder is back; a new campaign with "Choose another
    // folder…" keeps the typed name as title and ID; a OneDrive drive root is recognised,
    // and a link refusal inside OneDrive says Studio needs a folder outside OneDrive.
    private static void ChoicesAndWarnings(string root)
    {
        // Cancel in the settings page, with the old work folder back meanwhile.
        var missingFolder = Folder(root, "missing-cancel");
        var gone = Path.Combine(missingFolder, "gone-work");
        var layout = MakeLayout(missingFolder);
        Directory.CreateDirectory(layout.TemplatePath);
        File.WriteAllText(Path.Combine(layout.TemplatePath, "project.example.json"),
            MechTemplateJson);
        var missingWindow = CheckWindows.CreateWindow(missingFolder);
        missingWindow.Settings.WorkFolder = gone;
        missingWindow.MapEditor.Layout = layout;
        missingWindow.AskToSaveChanges = () => MessageBoxResult.No;
        missingWindow.AskMissingWorkFolder = _ => MissingWorkFolderChoice.ChooseFolder;
        int setups = 0;
        int dialogs = 0;
        int pickers = 0;
        missingWindow.ShowSetupDialog = _ =>
        {
            setups++;
            // The old folder is back while the settings page is open; Cancel still ends it.
            Directory.CreateDirectory(gone);
            return false;
        };
        missingWindow.ShowNewProjectDialog = _ => { dialogs++; return null; };
        missingWindow.PickFolder = _ => { pickers++; return null; };
        try
        {
            Click(missingWindow.NewMechMenuItem);
            Require(setups == 1 && dialogs == 0 && pickers == 0
                && missingWindow.MechEditor.Project is null,
                "Cancel in the settings page did not end the command although the old folder "
                + "was back.");
        }
        finally { missingWindow.Close(); Directory.Delete(gone, recursive: true); }

        // New campaign with "Choose another folder…" keeps the typed name as title and ID.
        var campaignFolder = Folder(root, "campaign-other");
        var work = Path.Combine(campaignFolder, "work");
        WorkFolder.Prepare(work, CheckWindows.FakeContext(campaignFolder));
        var campaignWindow = CheckWindows.CreateWindow(campaignFolder);
        campaignWindow.Settings.WorkFolder = work;
        campaignWindow.AskToSaveChanges = () => MessageBoxResult.No;
        campaignWindow.MapEditor.Layout = MakeLayout(campaignFolder);
        var elsewhere = Path.Combine(campaignFolder, "elsewhere");
        Directory.CreateDirectory(elsewhere);
        campaignWindow.PickFolder = _ => elsewhere;
        int campaignDialogs = 0;
        var typedName = "Far: March";
        campaignWindow.ShowNewProjectDialog = _ =>
        {
            campaignDialogs++;
            // A colon can't be in a folder's name; the rest of the name must still be kept.
            return new NewProjectChoice(NewProjectDialogResult.ChooseAnotherFolder, typedName);
        };
        try
        {
            Click(campaignWindow.NewCampaignMenuItem);
            Require(campaignDialogs == 1, "The name window was not asked for the campaign.");
            var made = campaignWindow.CampaignEditor.Project;
            Require(made is not null
                && made.Folder == Path.GetFullPath(elsewhere)
                && made.Title == "Far March" && made.Id == "far_march",
                "New campaign with \"Choose another folder…\" did not keep the typed name as "
                + "title and ID: "
                + (made is null ? "no project"
                    : $"{made.Title}/{made.Id} in {made.Folder}"));
        }
        finally { campaignWindow.Close(); }

        // A drive root as the OneDrive folder is recognised.
        var oneDriveFolder = Folder(root, "onedrive-root");
        var oneDriveFile = Path.Combine(oneDriveFolder, "settings.json");
        var driveRoot = Path.GetPathRoot(Path.GetFullPath(oneDriveFolder))!;
        var rootContext = CheckWindows.FakeContext(oneDriveFolder, oneDrive: [driveRoot]);
        var rootWindow = new SetupWindow(new ModStudioSettings(oneDriveFile),
            () => rootContext, false);
        try
        {
            rootWindow.PickSetupFolder = () => Path.Combine(oneDriveFolder, "Work");
            SectionChecks.Click(rootWindow.ChooseButton);
            Require(rootWindow.WarningText.Text.Contains("OneDrive", StringComparison.Ordinal)
                && rootWindow.UseButton.IsEnabled,
                "A drive root as the OneDrive folder was not recognised: "
                + rootWindow.WarningText.Text);
        }
        finally { rootWindow.Close(); }

        // A link refusal inside a OneDrive folder says Studio needs a folder outside OneDrive.
        if (OperatingSystem.IsWindows())
        {
            var linkBase = Folder(oneDriveFolder, "OneDrive");
            var linkTarget = Folder(oneDriveFolder, "link-target");
            var workLink = Path.Combine(linkBase, "Work");
            Require(NativeJunctions.TryCreateDirectoryJunction(workLink, linkTarget, out var lw),
                "Junction fixture unavailable: " + lw);
            try
            {
                var linkContext = CheckWindows.FakeContext(oneDriveFolder, oneDrive: [linkBase]);
                var linkWindow = new SetupWindow(new ModStudioSettings(oneDriveFile),
                    () => linkContext, false);
                try
                {
                    linkWindow.PickSetupFolder = () => workLink;
                    SectionChecks.Click(linkWindow.ChooseButton);
                    var reason = WorkFolder.Check(workLink, linkContext);
                    Require(reason is not null
                        && reason.Contains("is a link", StringComparison.Ordinal),
                        "The linked folder was not refused as a link in the fixture: " + reason);
                    Require(!linkWindow.UseButton.IsEnabled
                        && linkWindow.WarningText.Text.Contains(
                            "OneDrive manages this folder", StringComparison.Ordinal)
                        && !linkWindow.WarningText.Text.Contains(
                            "You can still use it", StringComparison.Ordinal),
                        "A link refusal inside a OneDrive folder did not say that Studio needs a "
                        + "folder outside OneDrive: " + linkWindow.WarningText.Text);
                }
                finally { linkWindow.Close(); }
            }
            finally { Directory.Delete(workLink, recursive: false); }
        }
    }

    // File > Open starts in the matching subfolder of the work folder, or the work folder.
    private static void OpenStartFolder(string root)
    {
        var folder = Folder(root, "open-start");
        var work = Path.Combine(folder, "work");
        WorkFolder.Prepare(work, CheckWindows.FakeContext(folder));
        var window = CheckWindows.CreateWindow(folder);
        window.Settings.WorkFolder = work;
        window.AskToSaveChanges = () => MessageBoxResult.No;
        window.MapEditor.Layout = MakeLayout(folder);
        var mapFolder = Path.Combine(folder, "open-map");
        Directory.CreateDirectory(mapFolder);
        File.WriteAllText(Path.Combine(mapFolder, "project.json"), CleanMapJson);
        var requests = new List<FolderPickerRequest>();
        bool pick = true;
        window.PickFolder = request =>
        {
            requests.Add(request);
            return pick ? mapFolder : null;
        };
        try
        {
            SelectRail(window.MapRailItem);
            Click(window.OpenMenuItem);
            Require(requests.Count == 1
                && requests[0].StartFolder == Path.Combine(work, WorkFolder.MapsName),
                "File > Open did not start in the work folder's Maps subfolder.");
            Require(window.MapEditor.Project is not null, "The map did not open.");

            requests.Clear();
            SelectRail(window.MechRailItem);
            Click(window.OpenMenuItem);
            Require(requests.Count == 1
                && requests[0].StartFolder == Path.Combine(work, WorkFolder.MechsName),
                "File > Open did not start in the Mechs subfolder on the mech rail.");

            window.Settings.WorkFolder = null;
            requests.Clear();
            Click(window.OpenMenuItem);
            Require(requests.Count == 1 && requests[0].StartFolder is null,
                "File > Open had a start folder without a work folder.");
        }
        finally { window.Close(); }
    }

    // Without a work folder everything works as before: the picker decides the folder.
    private static void OldWayWithoutWorkFolder(string root)
    {
        var folder = Folder(root, "old-way");
        var window = CheckWindows.CreateWindow(folder);
        window.AskToSaveChanges = () => MessageBoxResult.No;
        window.MapEditor.Layout = MakeLayout(folder);
        window.LoadMapSupport = _ => MapSupport.Parse(SupportJson);
        var target = Path.Combine(folder, "old-target");
        window.PickFolder = _ => target;
        window.ShowNewMapDialog = _ =>
            new NewMapChoice("Old Map", "old_map", "c1", MapTemplates.Blank);
        try
        {
            Click(window.NewMapMenuItem);
            Require(window.MapEditor.Project is { } map
                && map.Folder == Path.GetFullPath(target)
                && map.Title == "Old Map" && map.Id == "old_map",
                "Without a work folder the new map did not use the picker as before.");
            Require(window.Settings.WorkFolder is null, "A work folder was invented.");
        }
        finally { window.Close(); }
    }

    // Cancelling the picker after "Choose another folder…" returns to the name window with
    // everything still typed in; the button also works while the name is taken.
    private static void CancelledPickerKeepsTypedName(string root)
    {
        var folder = Folder(root, "picker-cancel");
        var work = Path.Combine(folder, "work");
        WorkFolder.Prepare(work, CheckWindows.FakeContext(folder));
        var window = CheckWindows.CreateWindow(folder);
        window.Settings.WorkFolder = work;
        window.AskToSaveChanges = () => MessageBoxResult.No;
        var layout = MakeLayout(folder);
        window.MapEditor.Layout = layout;
        Directory.CreateDirectory(layout.TemplatePath);
        File.WriteAllText(Path.Combine(layout.TemplatePath, "project.example.json"),
            MechTemplateJson);
        var dialogs = new List<NewProjectDialogRequest>();
        int calls = 0;
        var typedName = "Kept Name";
        window.ShowNewProjectDialog = request =>
        {
            dialogs.Add(request);
            calls++;
            return calls == 1
                ? new NewProjectChoice(NewProjectDialogResult.ChooseAnotherFolder, typedName)
                : null;
        };
        int picks = 0;
        window.PickFolder = _ => { picks++; return null; };
        try
        {
            Click(window.NewMechMenuItem);
            Require(picks == 1, "The picker was not opened for \"Choose another folder…\".");
            Require(dialogs.Count == 2 && dialogs[1].InitialName == "Kept Name"
                && dialogs[1].KindFolder == Path.Combine(work, WorkFolder.MechsName),
                "Cancelling the picker did not return to the window with everything typed in.");
            Require(window.MechEditor.Project is null, "A cancelled picker created a project.");

            // "Choose another folder…" also works while the name is taken in the work folder.
            var taken = Path.Combine(work, WorkFolder.MechsName, "Taken Name");
            Directory.CreateDirectory(taken);
            typedName = "Taken Name";
            var elsewhere = Path.Combine(folder, "elsewhere");
            Directory.CreateDirectory(elsewhere);
            File.WriteAllText(Path.Combine(elsewhere, "keep.txt"), "keep");
            calls = 0;
            picks = 0;
            dialogs.Clear();
            window.PickFolder = _ => { picks++; return elsewhere; };
            Click(window.NewMechMenuItem);
            Require(picks == 1 && dialogs.Count == 1,
                "\"Choose another folder…\" did not open the picker for a taken name.");
            Require(window.MechEditor.Project is { } moved
                && moved.Folder == Path.GetFullPath(Path.Combine(elsewhere, "Taken Name")),
                "\"Choose another folder…\" did not create the project in the picked folder.");
            Require(Directory.Exists(taken)
                && !Directory.EnumerateFileSystemEntries(taken).Any(),
                "The taken folder in the work folder was touched.");
        }
        finally { window.Close(); }
    }

    // One settings object: the window, both sections and the map panels share it, so a change
    // in one is seen by the others at once, without a restart.
    private static void OneSettingsObject(string root)
    {
        var folder = Folder(root, "one-settings");
        var window = CheckWindows.CreateWindow(folder);
        try
        {
            Require(ReferenceEquals(window.Settings, window.MechEditor.Settings)
                && ReferenceEquals(window.Settings, window.MapEditor.Settings)
                && ReferenceEquals(window.Settings, window.MapEditor.MapView.Settings)
                && ReferenceEquals(window.Settings, window.MapEditor.ExportPanel.Settings),
                "The window, the sections and the map panels do not share one settings object.");
            window.MechEditor.Settings.Blender = @"C:\Blender\blender.exe";
            Require(window.MapEditor.MapView.Settings.Blender == @"C:\Blender\blender.exe",
                "A change in the mech section was not seen by the map view.");
            window.MapEditor.MapView.Settings.Mech3Ax = @"C:\Mech3AX";
            Require(window.MechEditor.Settings.Mech3Ax == @"C:\Mech3AX",
                "A change in the map view was not seen by the mech section.");
        }
        finally { window.Close(); }
    }

    // Every new and changed window: Enter/Esc buttons, automation names, and everything fits
    // at 800 x 500 with the longest messages (the text scrolls, the buttons never do).
    private static void ButtonsAndSize(string root)
    {
        var folder = Folder(root, "windows-size");
        var maps = Path.Combine(folder, "Maps");
        Directory.CreateDirectory(maps);
        var context = CheckWindows.FakeContext(folder);
        var settingsFile = Path.Combine(folder, "size-settings.json");

        var setup = new SetupWindow(new ModStudioSettings(settingsFile), () => context, false);
        try
        {
            Require(setup.UseButton.IsDefault && setup.SkipButton.IsCancel,
                "Use this folder is not the default button, or Skip does not answer Esc.");
            setup.ReasonText.Text = LongestRefusal;
            setup.WarningText.Text = "This drive has less than 5 GB free. Studio can still use the "
                + "folder, but projects need room. This folder is in OneDrive, which locks and "
                + "uploads large files while Studio writes. You can still use it.";
            RequireFitsAt800x500(setup, setup.ChooseButton, setup.SkipButton, setup.UseButton);
            RequireNames(setup, setup.PathText, setup.FreeSpaceText, setup.WarningText,
                setup.ReasonText, setup.ChooseButton, setup.SkipButton, setup.UseButton);
        }
        finally { if (setup.Choice is null) setup.Close(); }

        var project = new NewProjectWindow(new NewProjectDialogRequest(
            "New mech", maps, new string('x', 61)));
        try
        {
            Require(project.CreateButton.IsDefault && project.CancelButton.IsCancel,
                "Create is not the default button, or Cancel does not answer Esc.");
            // A 60-character taken name puts the longest text on the suggestion button; the
            // window trims it so the button fits.
            var longTaken = new string('x', 60);
            Directory.CreateDirectory(Path.Combine(maps, longTaken));
            project.NameEditor.Text = longTaken;
            Require(project.TakenRow.Visibility == Visibility.Visible
                && ((string)project.SuggestButton.Content).Length <= 41,
                "The suggestion button's text was not trimmed for a 60-character name: "
                + project.SuggestButton.Content);
            project.NameError.Text = LongestRefusal;
            project.TakenRow.Visibility = Visibility.Visible;
            RequireFitsAt800x500(project, project.SuggestButton, project.ChooseFolderButton,
                project.CancelButton, project.CreateButton);
            RequireNames(project, project.NameEditor, project.PathText, project.NameError,
                project.TakenText, project.SuggestButton, project.ChooseFolderButton,
                project.CancelButton, project.CreateButton);
        }
        finally { if (project.Choice is null) project.Close(); }

        var mapDialog = new NewMapWindow(
            new NewMapDialogRequest(MapSupport.Parse(SupportJson), maps));
        try
        {
            Require(mapDialog.OkButton.IsDefault && mapDialog.CancelButton.IsCancel,
                "OK is not the default button, or Cancel does not answer Esc.");
            // The same for the map window: a 60-character taken title on the button.
            var longTitle = new string('y', 60);
            Directory.CreateDirectory(Path.Combine(maps, longTitle));
            mapDialog.TitleEditor.Text = longTitle;
            Require(mapDialog.TakenRow.Visibility == Visibility.Visible
                && ((string)mapDialog.SuggestButton.Content).Length <= 41,
                "The map window's suggestion button text was not trimmed: "
                + mapDialog.SuggestButton.Content);
            mapDialog.TitleEditor.Text = new string('y', 80) + "/bad";
            mapDialog.TitleError.Text = LongestRefusal;
            mapDialog.FolderNameError.Text = LongestRefusal;
            mapDialog.TakenRow.Visibility = Visibility.Visible;
            RequireFitsAt800x500(mapDialog, mapDialog.SuggestButton, mapDialog.ChooseFolderButton,
                mapDialog.OkButton, mapDialog.CancelButton);
            RequireNames(mapDialog, mapDialog.TitleEditor, mapDialog.TitleError, mapDialog.PathText,
                mapDialog.FolderNameError, mapDialog.TakenText, mapDialog.SuggestButton,
                mapDialog.PackIdEditor, mapDialog.PackIdError, mapDialog.BasePicker,
                mapDialog.LayoutPicker, mapDialog.ChooseFolderButton, mapDialog.OkButton,
                mapDialog.CancelButton);
        }
        finally { if (mapDialog.Choice is null) mapDialog.Close(); }

        var missing = new MissingWorkFolderWindow(Path.Combine(@"E:\", new string('w', 97)));
        Require(missing.ChooseButton.IsDefault && missing.CancelButton.IsCancel,
            "Choose folder… is not the default button, or Cancel does not answer Esc.");
        RequireFitsAt800x500(
            missing, missing.ChooseButton, missing.PickerButton, missing.CancelButton);
        RequireNames(missing, missing.FolderText, missing.ChooseButton, missing.PickerButton,
            missing.CancelButton);
        SectionChecks.Click(missing.PickerButton);
        Require(missing.Choice == MissingWorkFolderChoice.Picker, "The picker was not chosen.");
        var closed = new MissingWorkFolderWindow(maps);
        closed.Close();
        Require(closed.Choice == MissingWorkFolderChoice.Cancel, "Closing did not mean Cancel.");

        var plainDialog = new NewMapWindow(
            new NewMapDialogRequest(MapSupport.Parse(SupportJson)));
        try
        {
            Require(plainDialog.OkButton.IsDefault && plainDialog.CancelButton.IsCancel,
                "OK/Cancel lost their Enter/Esc roles without a work folder.");
            RequireFitsAt800x500(plainDialog, plainDialog.OkButton, plainDialog.CancelButton);
        }
        finally { plainDialog.Close(); }
    }

    // Lays the content out as the window does: its own width, and as high as the text needs, up
    // to the window's limit. The frame takes about 16 x 39 of the window.
    private static void RequireFitsAt800x500(Window window, params Button[] buttons)
    {
        Require(window.Width <= 800 && window.MaxHeight <= 500,
            $"{window.Title}: the window can be larger than 800 x 500.");
        var content = (FrameworkElement)window.Content;
        var room = new Size(window.Width - 16, window.MaxHeight - 39);
        content.Measure(room);
        var size = new Size(room.Width, Math.Min(room.Height, content.DesiredSize.Height));
        ViewerChecks.Resize(content, size);
        foreach (var button in buttons)
        {
            var bounds = button.TransformToAncestor(content)
                .TransformBounds(new Rect(button.RenderSize));
            Require(bounds.Width > 0 && bounds.Height > 0 && bounds.Left >= -0.5
                && bounds.Top >= -0.5 && bounds.Right <= size.Width + 0.5
                && bounds.Bottom <= size.Height + 0.5
                && button.RenderSize.Width + 0.5 >= button.DesiredSize.Width
                    - button.Margin.Left - button.Margin.Right,
                $"{window.Title}: {button.Name} does not fit.");
        }
    }

    private static void RequireNames(Window window, params DependencyObject[] controls)
    {
        foreach (var control in controls)
            Require(!string.IsNullOrWhiteSpace(AutomationProperties.GetName(control)),
                $"{window.Title}: {control} is missing AutomationProperties.Name.");
    }

    private static ModStudioLayout MakeLayout(string root) =>
        new(Path.Combine(root, "app"), Path.Combine(root, "app-tools"), "python.exe",
            IsInstalled: false);

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static void SelectRail(RadioButton item)
    {
        ISelectionItemProvider provider = new RadioButtonAutomationPeer(item);
        provider.Select();
    }

    private static void Click(MenuItem item)
    {
        // A real click runs the command itself; raising the event alone doesn't.
        if (item.Command is RoutedCommand command) command.Execute(null, item.CommandTarget);
        else item.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }
}
