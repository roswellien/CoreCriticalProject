using System.IO;
using System.IO.Compression;
using System.Diagnostics;
using System.Numerics;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
using Microsoft.Win32.SafeHandles;
using MW3RemasterLauncher.Core;

if (args.Contains("--fake-bridge-error"))
{
    Console.WriteLine("""{"ok":false,"context":"LOD 1, object Torso","message":"bad: geometry"}""");
    return 1;
}
if (args.Contains("--fake-bridge-delay"))
{
    await Task.Delay(TimeSpan.FromSeconds(30));
    Console.WriteLine("""{"ok":true}""");
    return 0;
}
if (args is [ThemeChecks.Argument, "launcher"]) return ThemeChecks.RunLauncher();
if (args is [ThemeChecks.Argument, "studio"]) return await ThemeChecks.RunStudioAsync();

var root = Path.Combine(Path.GetTempPath(), "ModStudioChecks-" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(root);
int passed = 0;
var failedChecks = new List<string>();
WpfTestApplication? wpf = null;
try
{
    wpf = await WpfTestApplication.StartAsync();
    await CheckAsync("Studio uses the shared launcher theme, embedded fonts and named styles",
        () => wpf.RunAsync("Studio theme", ThemeChecks.CheckStudio, TimeSpan.FromSeconds(20)));
    await CheckAsync("launcher loads the shared theme and embedded fonts in its own process",
        ThemeChecks.CheckLauncherInOwnProcess);
    Check("Studio notices include every bundled font licence", FontNotices);
    Check("project byte preservation, field edit and external-edit protection", ProjectRoundTrip);
    Check("project file handles and concurrent creation", () => ProjectFileAccessChecks.Run(Folder("file-access")));
    Check("project storage and directory creation", () => ProjectKindChecks.RunStorage(Folder("project-storage")));
    Check("project kinds and durable JSON edits", () => ProjectKindChecks.Run(Folder("project-kind-checks")));
    Check("the folder for a new project",
        () => NewProjectFolderChecks.Run(Folder("new-project-folder")));
    Check("the work folder and projects by name", WorkFolderChecks.Run);
    Check("a texture can be loaded again", MapViewChecks.RunTextures);
    await CheckAsync("the map ground is drawn again after leaving the section",
        () => wpf.RunAsync("Ground after leaving",
            application => MapDrawingChecks.RunLeavingAsync(application, Folder("map-draw-leave")),
            TimeSpan.FromSeconds(60)));
    await CheckAsync("the map ground is drawn after a brush stroke",
        () => wpf.RunAsync("Ground after a stroke",
            application => MapDrawingChecks.RunStrokeAsync(application, Folder("map-draw-stroke")),
            TimeSpan.FromSeconds(60)));
    Check("prepared map data", () => MapViewChecks.RunData(Folder("map-data")));
    Check("map ground, camera and picking", () =>
    {
        MapViewChecks.RunGround();
        MapViewChecks.RunCamera();
        MapViewChecks.RunSavedView();
        MapViewChecks.RunPicking();
    });
    await CheckAsync("the isometric view turns with a fixed tilt",
        () => wpf.RunAsync("Isometric view",
            _ => MapViewChecks.RunIsometricTurnAsync(), TimeSpan.FromSeconds(30)));
    Check("map palette matches the browser and the builder", () => MapEditorChecks.RunCatalog());
    Check("placing, moving, copying and deleting map objects",
        () => MapEditorChecks.RunEditing(Folder("map-editing")));
    Check("terrain brushes", SculptChecks.RunBrushes);
    Check("terrain heights in a project", SculptChecks.RunSaving);
    Check("a stroke is one undo step and takes its objects along",
        () => SculptChecks.RunEditing(Folder("terrain-editing")));
    Check("mission goals", () => MapMissionChecks.RunGoals(Folder("map-goals")));
    Check("triggers are labelled by their action", MapMissionChecks.RunTriggerLabels);
    Check("the briefing's limits", () => MapMissionChecks.RunBriefingLimits());
    await CheckAsync("the mission tab",
        () => wpf.RunAsync("Mission tab",
            application => MapMissionChecks.RunPanelAsync(application, Folder("map-ui-mission")),
            TimeSpan.FromSeconds(30)));
    Check("the player's mech loadout", () => MapLoadoutChecks.RunDocument(Folder("map-loadout")));
    Check("the stock values of a loadout", () => MapLoadoutChecks.RunStock(Folder("map-stock")));
    await CheckAsync("map loadout bridge replies",
        () => MapLoadoutChecks.RunBridgeAsync(Folder("map-loadout-bridge")));
    await CheckAsync("the player's mech panel",
        () => wpf.RunAsync("Loadout panel",
            application => MapLoadoutChecks.RunPanelAsync(application, Folder("map-ui-loadout")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("a lancemate's name stays in its map",
        () => wpf.RunAsync("Loadout of another map",
            application => MapLoadoutChecks.RunOtherMapAsync(application, Folder("map-ui-lance")),
            TimeSpan.FromSeconds(30)));
    Check("a map's own lighting", () => MapLightingChecks.RunDocument(Folder("map-lighting")));
    Check("the sun stands where the game has it", MapLightingChecks.RunDirection);
    Check("every lighting field has a name", () => MapLightingChecks.RunNames());
    await CheckAsync("the light tab",
        () => wpf.RunAsync("Light tab",
            application => MapLightingChecks.RunPanelAsync(application, Folder("map-ui-light")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("lighting follows the base",
        () => wpf.RunAsync("Lighting of a base",
            application => MapLightingChecks.RunBaseChangeAsync(application, Folder("map-ui-base")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("an old preset's lighting is corrected once",
        () => wpf.RunAsync("Corrected lighting",
            application => MapLightingChecks.RunCorrectionAsync(
                application, Folder("map-ui-corrected")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("the ground tab checks each stroke",
        () => wpf.RunAsync("Ground tab",
            application => SculptChecks.RunPanelAsync(application, Folder("terrain-ui")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map packs are built, checked and forgotten after an edit",
        () => MapExportChecks.RunExportAsync(Folder("map-export")));
    Check("only the installed map's own mission starts", MapExportChecks.RunChooseMission);
    await CheckAsync("a map counts as running only when the log shows it",
        () => MapExportChecks.RunLogAsync(Folder("map-log")));
    await CheckAsync("a refused map stays installed and doesn't start",
        () => MapExportChecks.RunPlayAsync(Folder("map-play")));
    string? notRun = null;
    if (MapExportChecks.FindRealGame() is { } realGame)
        await CheckAsync("the real game uses a map that Studio installed",
            () => MapExportChecks.RunRealGameAsync(
                Folder("map-real-game"), AppContext.BaseDirectory, realGame));
    else
        notRun = "the real game uses a map that Studio installed";
    Check("settings shared between sections",
        () => MapViewChecks.RunSettings(Folder("map-settings")));
    await CheckAsync("map bridge replies",
        () => MapViewChecks.RunBridgeAsync(Folder("map-bridge")));
    await CheckAsync("map view loads, fails, cancels and ignores late answers",
        () => wpf.RunAsync("Map view", _ => MapViewChecks.RunPanelAsync(Folder("map-view")),
            TimeSpan.FromSeconds(30)));
    Check("map project document model, history, rules and import", () => MapProjectChecks.Run(Folder("map-project")));
    Check("new project template and non-empty folder refusal", NewProject);
    Check("projects refuse launcher install folders before reading or copying", ProjectInstallLocation);
    await CheckAsync("WPF checked exports, read-only input guards and installation lifecycle", WindowExportLifecycle);
    Check("GLB import drops Blender-only LOD selectors", BlenderSelectors);
    await CheckAsync("conversion errors route from bridge failures to fields and LOD rows", ConversionErrorRouting);
    await CheckAsync("WPF pending edits, contextual feedback and conversion guards", WindowEditorFeedback);
    await CheckAsync("damaged studio.json view and non-string bone neither block Save nor crash",
        WindowMalformedProjectData);
    Check("malformed studio.json falls back to the default view", StudioViewFallback);
    Check("saved cameras with unusable directions are ignored", ViewerChecks.SavedCameras);
    await CheckAsync("the first view frames the whole model once and keeps the user's view",
        () => wpf.RunAsync("Viewer framing", ViewerChecks.CheckFraming, TimeSpan.FromSeconds(20)));
    await CheckAsync("project changes keep saved views and discard late inspections",
        () => wpf.RunAsync("Viewer projects", _ => ViewerChecks.CheckProjects(root),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("only the mech section can be used and it fits the minimum window",
        () => wpf.RunAsync("Section rail", SectionChecks.CheckRail, TimeSpan.FromSeconds(20)));
    await CheckAsync("a refused or cancelled open keeps the project, selection and edits",
        () => wpf.RunAsync("Project replacement",
            _ => SectionChecks.CheckProjectReplacement(root), TimeSpan.FromSeconds(30)));
    Check("per-machine settings round trip and validation", PerMachineSettings);
    Check("legacy blender key in studio.json stays untouched", LegacyBlenderKey);
    Check("blend import preflight before the bridge", BlendPreflight);
    Check("cancellation versus bridge deadline status", CancellationStatus);
    Check("installed and source tool layouts", LayoutModes);
    Check("the Mech3AX folder choice", Mech3AxChoice);
    Check("normalized scene and version, size and vertex limits", SceneLimits);
    Check("source normalization and Z-up to Y-up display frame", ViewFrameChecks);
    Check("top-level field edits follow converter constraints", FieldEdits);
    Check("byte-exact LOD isolation for bone assignment", LodIsolation);
    Check("bone choices come from the project rig only", BoneChoices);
    Check("group replacement, visibility preservation and bone-only parts", PartMapping);
    Check("slash-normalized source and owned temp inspection scratch", SourceAndScratch);
    await CheckAsync("bridge arguments, response validation and structured errors", BridgeContract);
    await CheckAsync("content process error and optional deadline", ContentProcess);
    await CheckAsync("bridge convert arguments, deadline, cancellation and response validation",
        BridgeConvertContract);
    await CheckAsync("conversion runs, ordering, collisions, reopen and failure preservation",
        ConversionRunLifecycle);
    await CheckAsync("conversion retention, consecutive saves and studio-only save conflicts",
        ConversionRetentionAndStudioSave);
    await CheckAsync("conversion prune refusals for invalid paths, unverified reports and links",
        ConversionPruneRefusals);
    await CheckAsync("export staging maps both LODs and preserves the complete authored source",
        ExportSourceMapping);
    await CheckAsync("export destinations reject ambiguous, unsafe and aliased paths",
        ExportDestinationRefusals);
    await CheckAsync("export revalidates the selected conversion and saved project",
        ExportConversionRefusals);
    await CheckAsync("export snapshots reject mutation and copy failures without changing earlier runs",
        ExportCopyRefusals);
    await CheckAsync("export rejects stock overlap and linked source/build paths before writes",
        ExportPathRefusals);
    await CheckAsync("pack bridge arguments, paths, deadlines and cancellation", BridgePackContract);
    Check("launcher snapshot validates read-only settings and normalized inputs", LauncherSnapshotContract);
    await CheckAsync("device-path spellings are refused before export and install access",
        DevicePathRefusals);
    await CheckAsync("export composition publishes only unchanged checked bytes and clears failures", PackExportContract);
    await CheckAsync("install admission refuses unsafe inputs before creating storage", InstallAdmissionRefusals);
    await CheckAsync("checked authored packs install through the real temporary library", RealStudioInstallation);
    await CheckAsync("install cancellation, launch argv, warnings and pack order stay session-local", InstallTransactionContract);
    await CheckAsync("Studio observes delayed and faulted sessions and disposes exactly once", StudioSessionObservation);
    Check("campaign project round trip, edits and validation",
        () => CampaignChecks.RunProject(Folder("campaign-project")));
    await CheckAsync("campaign bridge arguments, response validation and errors",
        () => CampaignChecks.RunBridgeAsync(Folder("campaign-bridge")));
    await CheckAsync("campaign exports and install-and-test hooks",
        () => CampaignChecks.RunExportsAndInstallAsync(Folder("campaign-exports")));
    await CheckAsync("campaign rail switching, layout and saved-only controls",
        () => wpf.RunAsync("Campaign rail", CampaignSectionChecks.CheckRailAndLayout,
            TimeSpan.FromSeconds(20)));
    await CheckAsync("campaign editing, map missions, validation and odd JSON round-trip",
        () => wpf.RunAsync("Campaign editing",
            _ => CampaignSectionChecks.CheckProjectEditingAndPersistence(
                Folder("campaign-ui-edit")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("campaign save prompts, failed open and section switching",
        () => wpf.RunAsync("Campaign switching",
            _ => CampaignSectionChecks.CheckSwitchingAndSavePrompts(
                Folder("campaign-ui-switch")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("campaign export, install, cancel, failure and late-result handling",
        () => wpf.RunAsync("Campaign export/install",
            application => CampaignSectionChecks.CheckExportAndInstallLifecycle(
                application, Folder("campaign-ui-export")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map section opens a map project and shows its notes",
        () => wpf.RunAsync("Map open",
            application => MapSectionChecks.CheckOpen(application, Folder("map-ui-open")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map section shows an error's message and its technical details",
        () => wpf.RunAsync("Map error details",
            application => MapSectionChecks.CheckErrorDetails(application, Folder("map-ui-error")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map section edits each field with live rule errors",
        () => wpf.RunAsync("Map fields",
            application => MapSectionChecks.CheckFieldEditsAndErrors(
                application, Folder("map-ui-fields")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map undo and redo from buttons, menu and keys, and the list after undo",
        () => wpf.RunAsync("Map undo/redo",
            application => MapSectionChecks.CheckUndoRedo(application, Folder("map-ui-undo")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map view follows the base and is saved with the project",
        () => wpf.RunAsync("Map view and project",
            application => MapSectionChecks.CheckMapView(application, Folder("map-ui-view")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map objects are edited from the map, the list and the keys",
        () => wpf.RunAsync("Map object editing",
            application => MapSectionChecks.CheckObjectEditing(application, Folder("map-ui-edit")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("the export tab lists what it would leave out",
        () => wpf.RunAsync("Map export tab",
            application => MapExportChecks.RunPanelAsync(application, Folder("map-ui-export")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map object list filter",
        () => wpf.RunAsync("Map filter",
            application => MapSectionChecks.CheckListFilter(application, Folder("map-ui-filter")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("new map for each layout and base, with dialog cancels and a failed create",
        () => wpf.RunAsync("Map new",
            application => MapSectionChecks.CheckNewMap(application, Folder("map-ui-new")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("the New Map dialog",
        () => wpf.RunAsync("New Map dialog", _ => MapSectionChecks.CheckNewMapWindow(),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("the question about a project that is already in the folder",
        () => wpf.RunAsync("Open existing project dialog",
            _ => MapSectionChecks.CheckOpenExistingWindow(), TimeSpan.FromSeconds(30)));
    await CheckAsync("the work folder setup and the new-project windows",
        () => wpf.RunAsync("Work folder windows",
            application => WorkFolderWindowChecks.Run(application, Folder("work-folder-windows")),
            TimeSpan.FromSeconds(60)));
    await CheckAsync("map import with its cancels and failures",
        () => wpf.RunAsync("Map import",
            application => MapSectionChecks.CheckImport(application, Folder("map-ui-import")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map section asks about unsaved changes before any dialog",
        () => wpf.RunAsync("Map save question",
            application => MapSectionChecks.CheckSaveQuestion(application, Folder("map-ui-saveq")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("switching between mech, campaign and map projects in both directions",
        () => wpf.RunAsync("Map switching",
            application => MapSectionChecks.CheckSwitching(application, Folder("map-ui-switch")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("closing with a map project open",
        () => wpf.RunAsync("Map closing",
            application => MapSectionChecks.CheckClosing(application, Folder("map-ui-close")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("map section automation names and minimum-size layout",
        () => wpf.RunAsync("Map layout",
            application => MapSectionChecks.CheckAutomationNamesAndMinSize(
                application, Folder("map-ui-layout")),
            TimeSpan.FromSeconds(30)));
    await CheckAsync("no key changes a map while it is exported",
        () => wpf.RunAsync("Map locked during export",
            application => MapSectionChecks.CheckLockedDuringExport(
                application, Folder("map-ui-locked")),
            TimeSpan.FromSeconds(30)));
    Check("map support metadata matches the real map_support.json and the templates",
        () => MapSectionChecks.CheckSupportAgainstRealFile());
    Console.WriteLine($"Mod Studio checks: {passed} passed, {failedChecks.Count} failed."
        + (notRun is null ? "" : $" 1 NOT RUN: {notRun} (needs {MapExportChecks.RealGameNeeds})."));
    foreach (var name in failedChecks) Console.WriteLine($"FAILED: {name}");
    return failedChecks.Count == 0 ? 0 : 1;
}
catch (Exception error)
{
    Console.Error.WriteLine(error);
    return 1;
}
finally
{
    try { wpf?.Shutdown(); }
    finally { Directory.Delete(root, recursive: true); }
}

void FontNotices()
{
    var layout = ModStudioLayout.Discover(Directory.GetCurrentDirectory(), () => Environment.ProcessPath);
    ThemeChecks.RequireFontNotices(layout.InstallRoot);
}

void ViewFrameChecks()
{
    var identity = ViewFrame.FromNormalization(JsonNode.Parse("""
        {"axes":["+X","+Y","+Z"],"units":1,"offset":[0,0,0]}
        """));
    Require(identity.Position(new Vector3(0, 0, 10)) == new Vector3(0, 10, 0),
        "Source Z height must become viewport Y height.");
    var signed = ViewFrame.FromNormalization(JsonNode.Parse("""
        {"axes":["+X","+Z","-Y"],"units":1,"offset":[0,0,0]}
        """));
    Require(signed.Position(new Vector3(1, 2, 3)) == new Vector3(1, -2, -3),
        "Signed source axes must be applied before the display rotation.");
    var config = JsonNode.Parse("""
        {"axes":["+X","+Z","-Y"],"units":2,"offset":[4,5,6]}
        """)!;
    // Editors can create CLR numeric JsonValues instead of parsed JsonElements.
    config["units"] = 2;
    config["offset"]![0] = 4.0;
    var scaled = ViewFrame.FromNormalization(config);
    Require(scaled.Position(new Vector3(1, 2, 3)) == new Vector3(6, 2, -11),
        "Units and offset must be applied in the game frame before rotation.");
    var normal = scaled.Normal(new Vector3(0, 3, 4));
    Require(Vector3.Distance(normal, new Vector3(0, -0.6f, -0.8f)) < 0.00001f
        && Math.Abs(normal.Length() - 1) < 0.00001f,
        "Normals must rotate and normalize without units or offset.");
    Require(scaled.Normal(Vector3.Zero) == Vector3.Zero, "Zero normals must stay finite.");
    Require(Vector3.Distance(identity.Normal(new Vector3(float.MaxValue, 0, 0)),
        Vector3.UnitX) < 0.00001f, "Large finite normals must normalize without overflow.");
    var extreme = ViewFrame.FromNormalization(JsonNode.Parse("""
        {"axes":["+X","+Y","+Z"],"units":10000,"offset":[1e300,0,-1e300]}
        """));
    var clamped = extreme.Position(new Vector3(float.MaxValue, -float.MaxValue, 0));
    Require(float.IsFinite(clamped.X) && float.IsFinite(clamped.Y) && float.IsFinite(clamped.Z)
        && clamped == new Vector3(float.MaxValue, float.MinValue, float.MaxValue),
        "Large finite positions must clamp to float range instead of becoming Infinity.");
    Require(Vector3.Cross(identity.Normal(Vector3.UnitX), identity.Normal(Vector3.UnitY))
        == identity.Normal(Vector3.UnitZ), "The display rotation must preserve handedness.");

    foreach (var invalid in new string?[]
    {
        null, "{}", "[]", "false",
        """{"axes":["+X","+X","+Z"],"units":1,"offset":[0,0,0]}""",
        """{"axes":["X","+Y","+Z"],"units":1,"offset":[0,0,0]}""",
        """{"axes":[1,"+Y","+Z"],"units":1,"offset":[0,0,0]}""",
        """{"axes":["+X","+Y","+Z"],"units":0,"offset":[0,0,0]}""",
        """{"axes":["+X","+Y","+Z"],"units":10001,"offset":[0,0,0]}""",
        """{"axes":["+X","+Y","+Z"],"units":"2","offset":[4,5,6]}""",
        """{"axes":["+X","+Y","+Z"],"units":2,"offset":[4,5]}""",
        """{"axes":["+X","+Y","+Z"],"units":2,"offset":[4,true,6]}""",
        """{"axes":["+X","+Y","+Z"],"units":1e400,"offset":[0,0,0]}""",
        """{"axes":["+X","+Y","+Z"],"units":2,"offset":[4,5,6],"extra":0}"""
    })
    {
        var fallback = ViewFrame.FromNormalization(invalid is null ? null : JsonNode.Parse(invalid));
        Require(fallback.Position(new Vector3(1, 2, 3)) == new Vector3(1, 3, -2),
            $"Invalid normalization must fall back entirely to identity: {invalid}");
        Require(Vector3.Distance(fallback.Normal(new Vector3(0, 3, 4)),
            new Vector3(0, 0.8f, -0.6f)) < 0.00001f,
            "Fallback normals must still rotate and normalize.");
    }
}

void Check(string name, Action action)
{
    try { action(); }
    catch (Exception error)
    {
        ReportFailure(name, error);
        return;
    }
    passed++;
    Console.WriteLine($"PASS {name}");
}

async Task CheckAsync(string name, Func<Task> action)
{
    try { await action(); }
    catch (Exception error)
    {
        ReportFailure(name, error);
        return;
    }
    passed++;
    Console.WriteLine($"PASS {name}");
}

// The other checks still run after a failure, so that one run shows everything that is broken.
void ReportFailure(string name, Exception error)
{
    failedChecks.Add(name);
    Console.WriteLine($"FAIL {name}");
    Console.WriteLine(error);
}

string Folder(string name)
{
    var path = Path.Combine(root, name);
    Directory.CreateDirectory(path);
    return path;
}

void WriteProject(string name, string projectJson)
{
    var path = Folder(name);
    Directory.CreateDirectory(Path.Combine(path, "source", "payload"));
    File.WriteAllText(Path.Combine(path, "project.json"), projectJson);
    File.WriteAllText(Path.Combine(path, "source", "mech-source.json"), "{}");
    File.WriteAllText(Path.Combine(path, "source", "payload", "pack.json"), "{}");
}

void ProjectRoundTrip()
{
    var failures = new List<string>();
    var cases = new List<(string Name, string Before, string After, Action<MechProject> Edit)>();
    const string authored = """{"version":1,"lods":[{"source":"first.glb","parts":{"Torso":{"bone":"Pelvis","visibility":[1, 2]}}},{}],"model":"authored","axis":"+X","escaped":"\u0041\/B","number":1e+02,"future":{"keep":42}}""";
    cases.Add(("scalar", authored, authored.Replace("first.glb", "second.glb"),
        project => project.Lod(0)["source"] = "second.glb"));
    cases.Add(("bone", authored, authored.Replace("\"Pelvis\"", "\"Torso_Twist\""),
        project => project.Lod(0)["parts"]!["Torso"]!["bone"] = "Torso_Twist"));
    cases.Add(("bone-addition", authored.Replace("\"bone\":\"Pelvis\",", ""),
        authored.Replace("\"bone\":\"Pelvis\",\"visibility\":[1, 2]",
            "\"visibility\":[1, 2],\"bone\":\"Pelvis\""),
        project => project.Lod(0)["parts"]!["Torso"]!["bone"] = "Pelvis"));
    cases.Add(("nested-addition", authored,
        authored.Replace("[1, 2]}}", "[1, 2]},\"Arm\":{\"bone\":\"Upperarm_Left\"}}"),
        project => project.Lod(0)["parts"]!["Arm"] = new JsonObject
        {
            ["bone"] = "Upperarm_Left"
        }));
    cases.Add(("empty-object-addition", authored,
        authored.Replace("},{}]", "},{\"parts\":{\"Arm\":{\"bone\":\"Upperarm_Left\"}}}]"),
        project => project.Lod(1)["parts"] = new JsonObject
        {
            ["Arm"] = new JsonObject { ["bone"] = "Upperarm_Left" }
        }));
    cases.Add(("array-entry", authored, authored.Replace("[1, 2]", "[1, 3]"),
        project => project.Lod(0)["parts"]!["Torso"]!["visibility"]![1] = 3));
    cases.Add(("relaxed-string", authored, authored.Replace("\"authored\"", "\"+Y\""),
        project => project.Project["model"] = "+Y"));
    cases.Add(("escaped-name", authored,
        authored.Replace("\"keep\":42", "\"keep\":42,\"a\\\"/骨\":\"+X\""),
        project => project.Project["future"]!["a\"/骨"] = "+X"));
    cases.Add(("multiple-edits", authored,
        authored.Replace("\"Pelvis\"", "\"Torso_Twist\"")
            .Replace("\"authored\"", "\"changed\"")
            .Replace("\"keep\":42", "\"keep\":42,\"extra\":true"),
        project =>
        {
            project.Lod(0)["parts"]!["Torso"]!["bone"] = "Torso_Twist";
            project.Project["model"] = "changed";
            project.Project["future"]!["extra"] = true;
        }));
    cases.Add(("edit-revert", authored, authored, project =>
    {
        project.Project["model"] = "temporary";
        project.Project["model"] = "authored";
    }));

    // Removing first, middle, last, adjacent or all members exercises comma ownership.
    foreach (var removal in new[]
    {
        (Names: new[] { "a" }, Expected: "{  \"b\":2, \"c\":3 }"),
        (Names: new[] { "b" }, Expected: "{ \"a\":1,  \"c\":3 }"),
        (Names: new[] { "c" }, Expected: "{ \"a\":1, \"b\":2  }"),
        (Names: new[] { "a", "b" }, Expected: "{   \"c\":3 }"),
        (Names: new[] { "b", "c" }, Expected: "{ \"a\":1   }"),
        (Names: new[] { "a", "b", "c" }, Expected: "{    }")
    })
    {
        string before = authored.Replace("{\"keep\":42}", "{ \"a\":1, \"b\":2, \"c\":3 }");
        string after = authored.Replace("{\"keep\":42}", removal.Expected);
        cases.Add(("remove-" + string.Join("-", removal.Names), before, after, project =>
        {
            foreach (var name in removal.Names) ((JsonObject)project.Project["future"]!).Remove(name);
        }));
    }
    string selectors = authored.Replace("\"parts\":", "\"collection\":\"Close\",\"armature\":\"Rig\",\"armature_world\":[],\"parts\":");
    cases.Add(("selectors", selectors, authored,
        project => MechProject.RemoveBlenderSelectorsUnlessBlend(project.Lod(0), "first.glb")));
    cases.Add(("remove-and-add", authored,
        authored.Replace("\"keep\":42", "\"replacement\":\"+X\""), project =>
        {
            ((JsonObject)project.Project["future"]!).Remove("keep");
            project.Project["future"]!["replacement"] = "+X";
        }));

    foreach (bool bom in new[] { false, true })
    foreach (string newline in new[] { "\n", "\r\n" })
    foreach (var scenario in cases)
    {
        RunScenario($"{scenario.Name}-{bom}-{newline.Length}", () =>
        {
            var caseFolder = Folder($"bytes-{scenario.Name}-{bom}-{newline.Length}");
            string Decorate(string text) => text.Insert(1, newline) + newline + " \t";
            byte[] Encode(string text) => (bom ? Encoding.UTF8.GetPreamble() : Array.Empty<byte>())
                .Concat(Encoding.UTF8.GetBytes(Decorate(text))).ToArray();
            var projectPath = Path.Combine(caseFolder, "project.json");
            File.WriteAllBytes(projectPath, Encode(scenario.Before));
            Directory.CreateDirectory(Path.Combine(caseFolder, "source", "payload"));
            var manifests = new[] { "source/mech-source.json", "source/payload/pack.json" };
            foreach (var manifest in manifests)
                File.WriteAllBytes(Path.Combine(caseFolder, manifest), Encode("{\"unknown\":1e+02}"));
            var edited = MechProject.Open(caseFolder);
            scenario.Edit(edited);
            edited.Save();
            Require(Encode(scenario.After).SequenceEqual(File.ReadAllBytes(projectPath)),
                $"{scenario.Name} did not preserve exact untouched bytes.");
            edited.Save();
            Require(Encode(scenario.After).SequenceEqual(File.ReadAllBytes(projectPath)),
                "A repeated save changed bytes.");
            var next = edited;
            next.Project["model"] = "later";
            next.Save();
            Require(Encode(scenario.After.Replace("\"model\":\"authored\"", "\"model\":\"later\"")
                    .Replace("\"model\":\"changed\"", "\"model\":\"later\"")
                    .Replace("\"model\":\"+Y\"", "\"model\":\"later\""))
                .SequenceEqual(File.ReadAllBytes(projectPath)), "Reopened spans were stale.");
            var savedBytes = File.ReadAllBytes(projectPath);
            MechProject.Open(caseFolder).Save();
            Require(savedBytes.SequenceEqual(File.ReadAllBytes(projectPath)),
                "Reopening and saving changed bytes.");
            foreach (var manifest in manifests)
                Require(Encode("{\"unknown\":1e+02}").SequenceEqual(
                    File.ReadAllBytes(Path.Combine(caseFolder, manifest))),
                    $"{scenario.Name} changed {manifest}.");
        });
    }

    foreach (var rejection in new (string Name, Action<MechProject> Edit)[]
    {
        ("object-array", project => project.Project["future"] = new JsonArray()),
        ("object-scalar", project => project.Project["future"] = 1),
        ("array-object", project => project.Lod(0)["parts"]!["Torso"]!["visibility"] = new JsonObject()),
        ("array-scalar", project => project.Lod(0)["parts"]!["Torso"]!["visibility"] = null),
        ("scalar-object", project => project.Project["model"] = new JsonObject()),
        ("scalar-array", project => project.Project["model"] = new JsonArray()),
        ("array-growth", project => ((JsonArray)project.Lod(0)["parts"]!["Torso"]!["visibility"]!).Add(3)),
        ("array-shrink", project => ((JsonArray)project.Lod(0)["parts"]!["Torso"]!["visibility"]!).RemoveAt(0)),
        // A later invalid document must prevent an earlier valid edit being written.
        ("later-document", project => project.Studio["camera"] = new JsonArray())
    })
    {
        RunScenario(rejection.Name, () =>
        {
            var rejectedFolder = Folder("reject-" + rejection.Name);
            var projectPath = Path.Combine(rejectedFolder, "project.json");
            File.WriteAllText(projectPath, authored);
            var edited = MechProject.Open(rejectedFolder);
            edited.Save();
            var studioPath = Path.Combine(rejectedFolder, "studio.json");
            var studioBytes = File.ReadAllBytes(studioPath);
            edited.Project["axis"] = "+Y";
            rejection.Edit(edited);
            Expect<InvalidDataException>(edited.Save);
            Require(File.ReadAllText(projectPath) == authored
                && studioBytes.SequenceEqual(File.ReadAllBytes(studioPath))
                && !Directory.GetFiles(rejectedFolder, "*.tmp").Any(),
                "A refused structural edit wrote a file.");
        });
    }
    foreach (string duplicate in new[]
    {
        authored.Replace("\"version\":1", "\"version\":1,\"version\":1"),
        authored.Replace("\"keep\":42", "\"keep\":42,\"k\\u0065ep\":43"),
        authored.Replace("\"bone\":\"Pelvis\"", "\"bone\":\"Pelvis\",\"bone\":\"Torso\"")
    })
    {
        RunScenario("duplicate-key", () =>
        {
            var duplicateFolder = Folder("duplicate-" + Guid.NewGuid().ToString("N"));
            var projectPath = Path.Combine(duplicateFolder, "project.json");
            File.WriteAllText(projectPath, duplicate);
            Expect<InvalidDataException>(() => MechProject.Open(duplicateFolder));
            Require(File.ReadAllText(projectPath) == duplicate
                && Directory.GetFiles(duplicateFolder).Length == 1,
                "Duplicate-key rejection wrote a file.");
        });
    }
    if (failures.Count != 0) throw new InvalidOperationException(string.Join(Environment.NewLine, failures));

    void RunScenario(string name, Action action)
    {
        try { action(); }
        catch (Exception error) { failures.Add($"{name}: {error.Message}"); }
    }

    var folder = Folder("round-trip");
    string[] paths = ["project.json", "source/mech-source.json", "source/payload/pack.json"];
    string[] texts =
    [
        "{\r\n  \"version\": 1, \"lods\": [{\"source\":\"first.glb\",\"parts\":{}}, {}],"
            + " \"model\":\"authored\", \"future\":{\"keep\":42}\r\n}\r\n",
        "{ \"unknown_source_field\": [1, 2, 3] }\n",
        "{\"visuals\":[],\"unknown_pack_field\":true}\r\n"
    ];
    for (int index = 0; index < paths.Length; index++)
    {
        var path = Path.Combine(folder, paths[index]);
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        File.WriteAllText(path, texts[index],
            new UTF8Encoding(encoderShouldEmitUTF8Identifier: true));
    }
    var bytes = paths.Select(path => File.ReadAllBytes(Path.Combine(folder, path))).ToArray();
    var project = MechProject.Open(folder);
    project.Save();
    for (int index = 0; index < paths.Length; index++)
        Require(bytes[index].SequenceEqual(File.ReadAllBytes(Path.Combine(folder, paths[index]))),
            $"Unedited {paths[index]} changed bytes.");
    Require(File.Exists(Path.Combine(folder, "studio.json")),
        "First save must create studio.json.");

    var expected = project.Project.DeepClone();
    expected["lods"]![0]!["source"] = "second.glb";
    project.Lod(0)["source"] = "second.glb";
    project.Save();
    var reopened = MechProject.Open(folder);
    Require(JsonNode.DeepEquals(expected, reopened.Project),
        "Save changed an unedited project field.");
    for (int index = 1; index < paths.Length; index++)
        Require(bytes[index].SequenceEqual(File.ReadAllBytes(Path.Combine(folder, paths[index]))),
            $"Editing project.json changed {paths[index]}.");

    File.AppendAllText(Path.Combine(folder, "source/mech-source.json"), " ");
    reopened.Project["model"] = "another";
    Expect<IOException>(reopened.Save);
    Require(JsonNode.DeepEquals(expected, MechProject.Open(folder).Project),
        "A conflict must be detected before writing any document.");
}

void BlenderSelectors()
{
    // The HTM-26T template sets "collection" on both LODs; the bridge and converter refuse
    // that selector on a GLB, so replacing the .blend with a GLB must drop it.
    JsonObject TemplateLod() => new()
    {
        ["source"] = "own-model.blend",
        ["collection"] = "Close",
        ["armature"] = "Rig",
        ["armature_world"] = new JsonArray(),
        ["parts"] = new JsonObject()
    };
    var glb = TemplateLod();
    MechProject.RemoveBlenderSelectorsUnlessBlend(glb, @"C:\models\mech.GLB");
    Require(glb["collection"] is null && glb["armature"] is null
        && glb["armature_world"] is null && glb["parts"] is JsonObject,
        "A GLB source kept Blender-only selectors or lost other LOD fields.");
    var blend = TemplateLod();
    MechProject.RemoveBlenderSelectorsUnlessBlend(blend, @"C:\models\other.Blend");
    Require(JsonNode.DeepEquals(blend, TemplateLod()), "A .blend source lost its selectors.");
}

void NewProject()
{
    var template = Folder("template");
    Directory.CreateDirectory(Path.Combine(template, "source", "payload"));
    File.WriteAllText(Path.Combine(template, "project.example.json"),
        """{"version":1,"lods":[{},{}],"model":"authored"}""");
    File.WriteAllText(Path.Combine(template, "README.md"), "Instructions, not project data.");
    File.WriteAllText(Path.Combine(template, "normal-maps.example.json"), "{}");
    File.WriteAllText(Path.Combine(template, "source", "mech-source.json"), "{}");
    File.WriteAllText(Path.Combine(template, "source", "payload", "pack.json"), "{}");
    var target = Path.Combine(root, "created");
    var project = MechProject.Create(target, template);
    Require(project.Project["model"]!.GetValue<string>() == "authored",
        "Template project not loaded.");
    Require(File.Exists(Path.Combine(target, "source", "payload", "pack.json")),
        "Nested template files were not copied.");
    Require(!File.Exists(Path.Combine(target, "project.example.json"))
        && !File.Exists(Path.Combine(target, "normal-maps.example.json"))
        && !File.Exists(Path.Combine(target, "README.md")), "Template examples were copied.");
    Expect<IOException>(() => MechProject.Create(target, template));
    var occupied = Folder("occupied");
    File.WriteAllText(Path.Combine(occupied, "owner.txt"), "keep");
    Expect<IOException>(() => MechProject.Create(occupied, template));
    Require(Directory.GetFiles(occupied).Length == 1, "Refused creation changed the target.");
}

void ProjectInstallLocation()
{
    var install = Folder("project-install-root");
    var template = Folder("guard-template");
    File.WriteAllText(Path.Combine(template, "project.example.json"),
        """{"version":1,"lods":[{},{}],"model":"guard"}""");
    foreach (var target in new[] { install, Path.Combine(install, "ModStudio", "projects", "new") })
    {
        foreach (var action in new Action[] { () => MechProject.Create(target, template, install),
            () => MechProject.Open(target, install),
            () => MechProject.Open(target, install + Path.DirectorySeparatorChar) })
        {
            try { action(); throw new Exception("Accepted project inside install."); }
            catch (IOException error)
            {
                Require(error.Message.Contains("outside the launcher install"), "Install location guard lost guidance.");
            }
        }
    }
    Require(!Directory.EnumerateFileSystemEntries(install).Any(), "Refused project creation wrote inside install.");
    var alias = Path.Combine(root, "project-install-alias");
    Require(TryCreateDirLink(alias, install, out var linkReason),
        "Install guard junction fixture unavailable: " + linkReason);
    try
    {
        foreach (var action in new Action[] { () => MechProject.Open(alias, install),
            () => MechProject.Create(Path.Combine(alias, "new"), template, install) })
        {
            try { action(); throw new Exception("Accepted a project through a linked install alias."); }
            catch (IOException error)
            {
                Require(error.Message.Contains("outside the launcher install")
                    && error.Message.Contains("without linked folders"), "Linked install guard lost guidance.");
            }
        }
        Require(!Directory.EnumerateFileSystemEntries(install).Any(),
            "A project through an install junction created files or folders in the target.");
    }
    finally { Directory.Delete(alias, recursive: false); }
    var beside = install + "-beside";
    MechProject.Create(beside, template, install);
    Require(MechProject.Open(beside, install).Project["model"]!.GetValue<string>() == "guard",
        "A folder beside the install root was refused.");
    // The default install root is found from the running app's folder (the folder itself, the
    // parent of a ModStudio folder, or a source checkout above it). CI builds into a temp folder
    // outside the repository, so test a path under the app's own folder, which is always inside.
    var absent = Path.Combine(AppContext.BaseDirectory, "guard-never-create");
    Expect<IOException>(() => MechProject.Open(absent));
    Expect<IOException>(() => MechProject.Create(absent, template));
    Require(!Directory.Exists(absent), "Default source-layout guard wrote inside its install root.");
}

async Task WindowExportLifecycle()
{
    var fixture = await ExportFixture("window-export");
    fixture.Project.SetDonorHeight(12.4);
    fixture.Project.Save();
    await fixture.Runs.ConvertAsync();
    var reopened = MechProject.Open(fixture.Project.Folder);
    var layout = new ModStudioLayout(Folder("window-app"), "tools", "python", false);
    var calls = new List<string>();
    bool holdBuild = false;
    var buildEntered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
    var bridge = new BridgeClient("fixture-bridge", async (arguments, _, cancellation) =>
    {
        cancellation.ThrowIfCancellationRequested();
        string command = arguments[3];
        calls.Add(command);
        if (command == "build-pack")
        {
            if (holdBuild)
            {
                buildEntered.SetResult();
                await Task.Delay(Timeout.InfiniteTimeSpan, cancellation);
            }
            var output = ArgValue(arguments, "--output")!;
            Directory.CreateDirectory(output);
            var archive = Path.Combine(output, "window.mw3pack");
            File.WriteAllText(archive, "checked window fixture");
            return new JsonObject { ["ok"] = true, ["archive"] = archive };
        }
        return new JsonObject { ["ok"] = true,
            ["pack"] = ArgValue(arguments, "--pack"), ["message"] = "fixture checked" };
    });
    var inputs = new LauncherInputs(new LauncherSettings(), fixture.Stock, Path.Combine(root, "runtime.exe"));
    await wpf!.RunAsync("WPF export/install fixture", async application =>
    {
        var window = CheckWindows.CreateWindow(root);
        // A check that fails with unsaved edits must not wait for a person to answer.
        window.AskToSaveChanges = () => System.Windows.MessageBoxResult.No;
        var section = window.MechEditor;
        var status = section.Status;
        var details = section.Details;
        var exportButton = section.ExportButton;
        var installButton = section.InstallButton;
        var cancelButton = section.CancelButton;
        var model = section.ModelEditor;
        await ExerciseWindow();

        // Puts the saved name back after a refused edit.
        void RestoreModelEditor()
        {
            model.Text = "hatamoto";
            section.HasUnsavedChanges = false;
        }

        async Task ExerciseWindow()
        {
            try
            {
                section.Layout = layout;
                section.CreateBridge = _ => bridge;
                section.ResolveLauncherInputs = () => inputs;
                await section.UseProjectAsync(reopened);
                Require(exportButton.IsEnabled && !installButton.IsEnabled,
                    "Reopening did not resolve a verified conversion, or restored an install-ready export.");
                var projectPath = Path.Combine(reopened.Folder, "project.json");
                var studioPath = Path.Combine(reopened.Folder, "studio.json");
                var savedProject = File.ReadAllBytes(projectPath);
                var savedStudio = File.ReadAllBytes(studioPath);
                var inMemory = reopened.Project.ToJsonString();
                foreach (var mode in new[] { "edited", "pending", "memory", "disk" })
                {
                    section.AcceptCheckedExport(new ExportRun("old", "old.mw3pack", "old"));
                    if (mode is "edited" or "pending") model.Text = "hatamoto_x";
                    if (mode == "pending") section.HasUnsavedChanges = false;
                    if (mode == "memory") reopened.Project["model"] = "hatamoto_x";
                    if (mode == "disk") File.WriteAllText(projectPath,
                        Encoding.UTF8.GetString(savedProject).Replace("hatamoto", "hatamoto_x"));
                    await section.ExportCurrentAsync();
                    Require(section.CheckedExport is null && !installButton.IsEnabled && calls.Count == 0
                        && status.Text.Contains("Save and convert again."), "Unsaved export escaped refusal: " + mode);
                    Require(File.ReadAllBytes(studioPath).SequenceEqual(savedStudio), "Refused export saved studio.json.");
                    reopened.Project["model"] = "hatamoto";
                    File.WriteAllBytes(projectPath, savedProject);
                    RestoreModelEditor();
                }
                Require(reopened.Project.ToJsonString() == inMemory, "Export applied detached editor values.");
                var manifest = Path.Combine(reopened.Folder, "source", "payload", "pack.json");
                File.AppendAllText(manifest, "\n ");
                var external = File.ReadAllBytes(manifest);
                await section.ExportCurrentAsync();
                Require(calls.SequenceEqual(new[] { "build-pack", "check-pack" })
                    && section.CheckedExport is not null && installButton.IsEnabled,
                    "Window did not stage/build/check the reopened conversion.");
                Require(File.ReadAllBytes(projectPath).SequenceEqual(savedProject)
                    && File.ReadAllBytes(studioPath).SequenceEqual(savedStudio)
                    && File.ReadAllBytes(manifest).SequenceEqual(external), "Export wrote an authored document.");
                var checkedRun = section.CheckedExport!;
                holdBuild = true;
                var cancelledExport = section.ExportCurrentAsync();
                await buildEntered.Task;
                Require(section.IsBusy && cancelButton.IsEnabled, "Building did not expose cancellation.");
                SectionChecks.Click(cancelButton);
                await cancelledExport;
                Require(section.CheckedExport is null && !installButton.IsEnabled
                    && status.Text.Contains("Export cancelled"), "Cancelled build retained an install-ready artifact.");
                holdBuild = false;
                section.AcceptCheckedExport(checkedRun);
                Require(installButton.IsEnabled, "A checked export could not be installed.");
                model.Text = "hatamoto_x";
                Require(section.CheckedExport is null && !installButton.IsEnabled, "Field edit retained install success.");
                RestoreModelEditor();
                section.AcceptCheckedExport(checkedRun);
                await section.InspectSourceAsync(Path.Combine(root, "missing.blend"), 0, changeSource: true);
                Require(section.CheckedExport is null, "Failed import preflight retained install success.");
                model.Text = "INVALID";
                section.AcceptCheckedExport(checkedRun);
                SectionChecks.Click(section.ConvertButton);
                Require(section.CheckedExport is null, "Failed conversion validation retained install success.");
                RestoreModelEditor();
                section.ShowError(new BridgeException("model", "pack check diagnostic: all details"));
                Require(section.ModelError.Text == ""
                    && details.Text.Contains("pack check diagnostic: all details"),
                    "Pack error targeted a converter field or discarded full diagnostics.");
                var installed = new PackManifest { Id = "fixture", DirectoryPath = Path.Combine(root, "installed") };
                section.AcceptCheckedExport(checkedRun);
                section.InstallPack = (_, _, _, _) =>
                    Task.FromException<InstallAndTestResult>(new IOException("Simulated install failure"));
                await section.InstallCurrentAsync();
                Require(ReferenceEquals(section.CheckedExport, checkedRun) && installButton.IsEnabled,
                    "Failed installation prevented retry.");
                // The game session keeps logging after launch, so keep the log it was given.
                Action<string>? sessionLog = null;
                var sessionEnded = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
                foreach (var mode in new[] { "cancel", "launch-failure", "launched" })
                {
                    var entered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
                    var finish = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
                    CancellationToken observed = default;
                    section.InstallPack = async (_, progress, log, token) =>
                    {
                        observed = token;
                        sessionLog = log;
                        section.ShowPhase("Installing");
                        progress.Report(new PackInstallProgress("copying", 25, 100));
                        entered.SetResult();
                        await finish.Task;
                        if (mode == "cancel") return new(installed, false, true,
                            "Pack installed at fixture. Installation completed; launch cancelled.", null, null);
                        section.ShowPhase("Starting");
                        application.Dispatcher.Invoke(() =>
                        {
                            Require(!cancelButton.IsEnabled, "Cancellation stayed enabled after launch started.");
                            window.Close();
                            Require(!section.IsClosed, "Window closed while launch was starting.");
                        });
                        if (mode == "launch-failure") return new(installed, false, false,
                            "Pack installed; launch failed. full diagnostic", "full diagnostic", null);
                        return new(installed, true, false, "Pack installed at fixture.", null, sessionEnded.Task);
                    };
                    section.AcceptCheckedExport(checkedRun);
                    var operation = section.InstallCurrentAsync();
                    await entered.Task;
                    Require(section.IsBusy && cancelButton.IsEnabled && !exportButton.IsEnabled
                        && !installButton.IsEnabled && !window.ProjectMenu.IsEnabled,
                        "Install busy state left conflicting controls enabled.");
                    var progressBar = section.OperationProgress;
                    Require(!progressBar.IsIndeterminate && progressBar.Value == 25, "Install bytes did not drive actual progress.");
                    window.Close();
                    Require(!section.IsClosed && status.Text.Contains("before closing"),
                        "Window closed during the install transaction.");
                    if (mode == "cancel")
                    {
                        SectionChecks.Click(cancelButton);
                        Require(observed.IsCancellationRequested && !operation.IsCompleted
                            && section.CancellationNote.Text.Contains("Waiting for installation"),
                            "Cancellation abandoned the transaction or omitted deferred-cancel advice.");
                    }
                    finish.SetResult();
                    await operation;
                    Require(!section.IsBusy && !cancelButton.IsEnabled && window.ProjectMenu.IsEnabled
                        && section.CheckedExport is null,
                        "Install did not clear busy at launch return or retained stale success.");
                    Require(status.Text.Contains(mode == "cancel" ? "launch cancelled" : mode == "launch-failure"
                        ? "Pack installed; launch failed." : "arrival is not yet confirmed"), "Partial completion status was lost: " + mode);
                }
                sessionLog!("Session log while Studio is open.");
                Require(details.Text.Contains("Session log while Studio is open."),
                    "The running game's log was not shown after launch.");
                section.AcceptCheckedExport(checkedRun);
                await section.UseProjectAsync(reopened);
                Require(section.CheckedExport is null && !installButton.IsEnabled, "Project reopen retained install success.");
                window.Close();
                Require(section.IsClosed, "A running game or an unedited project stopped Studio closing.");
                var detailsAtClose = details.Text;
                sessionLog("Session log after Studio closed.");
                Require(details.Text == detailsAtClose, "Session callback touched a closed window.");
                sessionEnded.SetResult();
            }
            finally
            {
                if (!section.IsClosed) window.Close();
            }
        }
    }, TimeSpan.FromSeconds(30));
}

async Task ConversionErrorRouting()
{
    string[] lod0 = ["Torso", "Torso Extra", "Gun", "Gun, material Paint", "Only LOD0"];
    string[] lod1 = ["Torso", "Leg", "morph weights unsupported"];
    var cases = new (string Context, string? Field, string Rows, bool Ambiguous)[]
    {
        ("model", "model", "", false),
        ("motion_donor", "motion_donor", "", false),
        ("target_height", "target_height", "", false),
        ("donor_height", "donor_height", "", false),
        ("LOD 1, object Torso", null, "1:Torso", false),
        ("LOD 0, Torso Extra", null, "0:Torso Extra", false),
        ("LOD 1, object Torso, material Paint", null, "1:Torso", false),
        ("LOD 0, object Torso Extra, corner 3", null, "0:Torso Extra", false),
        ("LOD 1, object Leg, primitive 2", null, "1:Leg", false),
        ("LOD 1, Leg, primitive 0, corner 2", null, "1:Leg", false),
        ("LOD 1, morph weights unsupported", null, "1:morph weights unsupported", false),
        ("LOD 0, object Gun, material Paint", null, "0:Gun, material Paint", false),
        ("Torso", null, "0:Torso|1:Torso", true),
        ("Only LOD0", null, "0:Only LOD0", false),
        ("LOD 0, object Torso Extra unknown", null, "", false),
        ("LOD 1, object Only LOD0", null, "", false),
        ("LOD 2, object Torso", null, "", false),
        ("LOD 0", null, "", false),
        ("rig.bones", null, "", false),
        ("unknown object", null, "", false)
    };
    foreach (var item in cases)
    {
        // Both the returned JSON and the real process-client exception path must retain
        // the converter's context unchanged before the shared UI resolver consumes it.
        foreach (bool processException in new[] { false, true })
        {
            var bridge = new BridgeClient("bridge.py", (_, _, _) =>
            {
                var response = new JsonObject
                {
                    ["ok"] = false, ["context"] = item.Context, ["message"] = "bad: geometry"
                };
                if (processException) throw new ContentToolException(response, "fixture stderr");
                return Task.FromResult(response);
            });
            try
            {
                await bridge.ConvertAsync(Path.Combine(root, "project.json"),
                    Path.Combine(root, "output"), null);
                throw new Exception($"Conversion unexpectedly accepted {item.Context}.");
            }
            catch (BridgeException error)
            {
                Require(error.Context == item.Context && error.Detail == "bad: geometry",
                    $"Bridge error lost context/message: {item.Context}.");
                var target = ConversionErrorTarget.Resolve(error.Context, lod0, lod1);
                var rows = string.Join("|", target.Objects.Select(row => $"{row.Lod}:{row.Name}"));
                Require(target.Field == item.Field && rows == item.Rows
                    && target.IsAmbiguous == item.Ambiguous,
                    $"Wrong target for '{item.Context}': {target.Field}, {rows}, {target.IsAmbiguous}.");
                Require(target.IsKnown == (item.Field is not null || item.Rows.Length > 0),
                    $"Unknown context was guessed: {item.Context}.");
            }
        }
    }
}

async Task WindowEditorFeedback()
{
    WriteProject("window-editors", """
        {"version":1,"model":"hatamoto","motion_donor":"orion","target_height":12.5,
        "donor_height":12.4,"rig":{"bones":[{"name":"Pelvis"}]},
        "lods":[{"parts":{}},{"parts":{}}]}
        """);
    var folder = Path.Combine(root, "window-editors");
    var project = MechProject.Open(folder);
    var originalBytes = File.ReadAllBytes(Path.Combine(folder, "project.json"));
    // When set, an inspection waits here so that the check can look at the busy window.
    TaskCompletionSource? holdInspection = null;
    await wpf!.RunAsync("WPF editor fixture", async _ =>
    {
        // Initialize the real WPF controls without Show/Loaded: no render device,
        // tool discovery, picker or message box is involved.
        var window = CheckWindows.CreateWindow(root);
        // Closing with the edits this check leaves behind must not wait for a person to answer.
        window.AskToSaveChanges = () => System.Windows.MessageBoxResult.No;
        var section = window.MechEditor;
        section.Layout = new ModStudioLayout(root, root, "python.exe", IsInstalled: false);
        section.CreateBridge = _ => new BridgeClient("bridge.py", async (arguments, _, _) =>
        {
            if (holdInspection is not null) await holdInspection.Task;
            return ViewerChecks.WriteInspection(arguments);
        });
        var source = Path.Combine(folder, "fixture.glb");
        try
        {
            await section.UseProjectAsync(project);
            var model = section.ModelEditor;
            var lods = section.LodTabs;
            var status = section.Status;
            var details = section.Details;
            Require(model.Text == "hatamoto" && !section.HasUnsavedChanges,
                "Loading field editors marked the project dirty.");
            lods.SelectedIndex = 1;
            lods.SelectedIndex = 0;
            Require(!section.HasUnsavedChanges, "Switching LODs marked the project dirty.");

            section.ShowConversionError(new BridgeException("model", "stale field failure"));
            var inline = section.ModelError;
            Require(inline.Text == "stale field failure"
                && status.Text.Contains("stale field failure"),
                "Field context did not display inline and status feedback.");
            model.Text = "hatamoto_x";
            Require(section.HasUnsavedChanges && inline.Text == "" && details.Text == ""
                && !status.Text.Contains("stale field failure"),
                "A relevant pending edit did not clear stale inline/details/status feedback.");
            Require(project.Project["model"]!.GetValue<string>() == "hatamoto",
                "A pending edit was committed before Save/Convert.");

            // The fake bridge reports one Torso object for each LOD.
            await section.InspectSourceAsync(source, 0, changeSource: false);
            await section.InspectSourceAsync(source, 1, changeSource: false);
            var row0 = section.Rows(0).Single();
            var row1 = section.Rows(1).Single();
            section.ShowConversionError(new BridgeException("LOD 1, object Torso", "bad geometry"));
            var list = section.ObjectList;
            Require(lods.SelectedIndex == 1 && ReferenceEquals(list.SelectedItem, row1)
                && details.Text.Contains("LOD 1, object Torso: bad geometry"),
                "An inactive LOD error did not switch/select while preserving its full context.");
            section.ShowConversionError(new BridgeException("Torso", "ambiguous geometry"));
            Require(row0.Error == "ambiguous geometry"
                && row1.Error == "ambiguous geometry"
                && status.Text.Contains("Ambiguous"),
                "A bare duplicate name did not mark both LOD rows and disclose ambiguity.");

            holdInspection = new(TaskCreationOptions.RunContinuationsAsynchronously);
            var inspection = section.InspectSourceAsync(source, 0, changeSource: false);
            foreach (var control in new System.Windows.FrameworkElement[] { window.ProjectMenu,
                section.ProjectFields, section.BoneEditor, section.ImportButton,
                section.ConvertButton, section.LodTabs, section.ObjectList })
                Require(!control.IsEnabled,
                    $"Conflicting control {control.Name} stayed enabled while running.");
            Require(!section.ViewportHost.IsHitTestVisible,
                "Viewport selection remained active while running.");
            Require(!section.SaveProject(), "Save ran during another operation.");
            window.Close();
            Require(!section.IsClosed, "The window closed while an operation was running.");
            holdInspection.SetResult();
            await inspection;
            Require(!section.IsBusy && window.ProjectMenu.IsEnabled
                && section.ViewportHost.IsHitTestVisible,
                "The controls stayed disabled after the operation finished.");

            model.Text = "INVALID";
            Require(!section.SaveProject(),
                "Invalid pending editor values did not stop Save.");
            SectionChecks.Click(section.ConvertButton);
            Require(originalBytes.SequenceEqual(File.ReadAllBytes(Path.Combine(folder, "project.json")))
                && !File.Exists(Path.Combine(folder, "studio.json"))
                && !Directory.Exists(Path.Combine(folder, "build"))
                && project.Project["model"]!.GetValue<string>() == "hatamoto",
                "Failed validation wrote a project or started conversion.");

            model.Text = "hatamoto_x";
            var projectPath = Path.Combine(folder, "project.json");
            File.AppendAllText(projectPath, "\n ");
            var externallyChangedBytes = File.ReadAllBytes(projectPath);
            SectionChecks.Click(section.ConvertButton);
            Require(externallyChangedBytes.SequenceEqual(File.ReadAllBytes(projectPath))
                && !File.Exists(Path.Combine(folder, "studio.json"))
                && !Directory.Exists(Path.Combine(folder, "build"))
                && status.Text.Contains("changed on disk", StringComparison.OrdinalIgnoreCase),
                "A save conflict did not stop conversion before output or bookkeeping writes.");
        }
        finally
        {
            holdInspection?.TrySetResult();
            window.Close();
        }
    }, TimeSpan.FromSeconds(20));
}

async Task WindowMalformedProjectData()
{
    // A damaged studio.json view entry opens with the default view; it must not block
    // saving project.json. A hand-edited non-string bone must not crash selection.
    const string studio = """{"layout":null,"camera":{"position":[1,2]}}""";
    WriteProject("window-malformed", """
        {"version":1,"model":"hatamoto","motion_donor":"orion","target_height":12.5,
        "donor_height":12.4,"rig":{"bones":[{"name":"Pelvis"}]},
        "lods":[{"parts":{"Torso":{"bone":5}}},{"parts":{}}]}
        """);
    var folder = Path.Combine(root, "window-malformed");
    File.WriteAllText(Path.Combine(folder, "studio.json"), studio);
    var project = MechProject.Open(folder);
    await wpf!.RunAsync("WPF malformed-data fixture", async _ =>
    {
        var window = CheckWindows.CreateWindow(root);
        // A check that fails with unsaved edits must not wait for a person to answer.
        window.AskToSaveChanges = () => System.Windows.MessageBoxResult.No;
        var section = window.MechEditor;
        section.Layout = new ModStudioLayout(root, root, "python.exe", IsInstalled: false);
        section.CreateBridge = _ => new BridgeClient("bridge.py",
            (arguments, _, _) => Task.FromResult(ViewerChecks.WriteInspection(arguments)));
        try
        {
            await section.UseProjectAsync(project);
            await section.InspectSourceAsync(Path.Combine(folder, "fixture.glb"), 0, changeSource: false);
            var row = section.Rows(0).Single();
            section.ObjectList.SelectedItem = row;
            Require(ReferenceEquals(section.ObjectList.SelectedItem, row)
                && section.BonePicker.SelectedItem is null,
                "Selecting a part with a non-string bone did not leave the picker empty.");

            section.ModelEditor.Text = "hatamoto_x";
            Require(section.SaveProject(),
                "A damaged studio.json view entry blocked saving project.json.");
            Require(File.ReadAllText(Path.Combine(folder, "project.json")).Contains("\"hatamoto_x\"")
                && File.ReadAllText(Path.Combine(folder, "studio.json")) == studio,
                "Save did not write project.json or changed the damaged view entries.");
        }
        finally { window.Close(); }
    }, TimeSpan.FromSeconds(20));
}

void StudioViewFallback()
{
    var settings = StudioViewSettings.Parse(new JsonObject());
    Require(settings.Width is null && settings.Height is null && settings.ObjectsWidth is null
        && settings.Lod == 0 && settings.Camera is null,
        "An empty studio.json did not fall back to the default view.");

    // Null array element, non-integer LOD and wrong types must not throw or escape.
    var malformed = JsonNode.Parse("""
        {
            "layout": {"width": "wide", "height": 600, "objects_width": 1.5, "lod": 1.5},
            "camera": {"position": [null, 1, 2], "look": [0, 0, -1], "up": [0, 1, 0]}
        }
        """)!.AsObject();
    settings = StudioViewSettings.Parse(malformed);
    Require(settings.Width is null && settings.Height == 600 && settings.ObjectsWidth == 1.5
        && settings.Lod == 0 && settings.Camera is null,
        "Malformed values did not fall back per field.");

    var badArrays = JsonNode.Parse("""
        {"camera": {"position": [1, 2], "look": ["x", 0, -1], "up": [0, 1, 0]}}
        """)!.AsObject();
    Require(StudioViewSettings.Parse(badArrays).Camera is null,
        "Wrong-typed camera arrays were accepted.");

    var valid = JsonNode.Parse("""
        {
            "layout": {"width": 1024, "height": 700, "objects_width": 300, "lod": 1},
            "camera": {"position": [20, 12, 20], "look": [-20, -8, -20], "up": [0, 1, 0]}
        }
        """)!.AsObject();
    settings = StudioViewSettings.Parse(valid);
    Require(settings.Width == 1024 && settings.Height == 700 && settings.ObjectsWidth == 300
        && settings.Lod == 1 && settings.Camera is not null
        && settings.Camera.Position[0] == 20 && settings.Camera.Look[2] == -20
        && settings.Camera.Up[1] == 1,
        "Valid view preferences were not parsed.");
}

void PerMachineSettings()
{
    var file = Path.Combine(Folder("settings"), "nested", "settings.json");
    var settings = new ModStudioSettings(file);
    Require(settings.Blender is null && settings.LoadProblem is null,
        "A missing settings file must mean no Blender without a reported problem.");
    Require(settings.FilePath == Path.GetFullPath(file), "The settings file path was not kept.");

    var blender = Path.Combine(root, "Blender 5", "blender.exe");
    settings.Blender = blender;
    settings.Save();
    Require(File.Exists(file), "Save did not create the settings folder and file.");
    var reloaded = new ModStudioSettings(file);
    Require(reloaded.Blender == blender && reloaded.LoadProblem is null,
        "The Blender path did not round-trip through settings.json.");
    reloaded.Blender = null;
    reloaded.Save();
    Require(new ModStudioSettings(file).Blender is null, "Clearing Blender did not round-trip.");

    Expect<ArgumentException>(() => settings.Blender = "blender.exe");
    Expect<ArgumentException>(() => settings.Blender = Path.Combine("relative", "blender.exe"));
    Require(settings.Blender == blender, "A rejected relative path changed the setting.");

    File.WriteAllText(file, "{ not json");
    var broken = new ModStudioSettings(file);
    Require(broken.Blender is null && broken.LoadProblem is not null,
        "A malformed settings file must mean no Blender and report the problem.");
    File.WriteAllText(file, """{"blender": "relative/blender.exe"}""");
    broken = new ModStudioSettings(file);
    Require(broken.Blender is null && broken.LoadProblem is not null,
        "A relative Blender path in the file must not be accepted.");
    File.WriteAllText(file, """{"blender": 42}""");
    Require(new ModStudioSettings(file).Blender is null,
        "A non-string Blender value must mean no Blender.");

    Require(new ModStudioSettings().FilePath
        == Path.Combine(LauncherPaths.DataRoot, "ModStudio", "settings.json"),
        "The default settings path must live under the launcher data root.");
}

void LegacyBlenderKey()
{
    // A shared project must never carry an executable path: an old studio.json with a
    // "blender" key is ignored, and saving must leave the file byte-for-byte untouched.
    var folder = Folder("legacy-blender");
    Directory.CreateDirectory(Path.Combine(folder, "source", "payload"));
    File.WriteAllText(Path.Combine(folder, "project.json"),
        """{"version":1,"lods":[{"source":"a.glb","parts":{}},{}]}""");
    File.WriteAllText(Path.Combine(folder, "source", "mech-source.json"), "{}");
    File.WriteAllText(Path.Combine(folder, "source", "payload", "pack.json"), "{}");
    var studioPath = Path.Combine(folder, "studio.json");
    const string studioText = """
        {
          "blender": "payload/evil.exe",
          "camera": {},
          "layout": {}
        }
        """;
    File.WriteAllText(studioPath, studioText);
    var studioBytes = File.ReadAllBytes(studioPath);

    var project = MechProject.Open(folder);
    project.Save();
    Require(studioBytes.SequenceEqual(File.ReadAllBytes(studioPath)),
        "Saving an unedited project rewrote studio.json.");
    project.Lod(0)["source"] = "b.glb";
    project.Save();
    Require(studioBytes.SequenceEqual(File.ReadAllBytes(studioPath)),
        "Editing another file rewrote studio.json with its legacy blender key.");
    Require(JsonNode.Parse(File.ReadAllText(studioPath))!["blender"]!.GetValue<string>()
        == "payload/evil.exe", "The legacy blender value changed.");
    var exposed = typeof(MechProject)
        .GetMembers(BindingFlags.Public | BindingFlags.Instance)
        .Where(member => member.Name.Contains("blender", StringComparison.OrdinalIgnoreCase))
        .Select(member => member.Name).ToList();
    Require(exposed.Count == 0,
        "MechProject still exposes a blender member: " + string.Join(", ", exposed));
}

void BlendPreflight()
{
    var blend = Path.Combine(root, "mech.blend");
    File.WriteAllText(blend, "fake blend");
    var blender = Path.Combine(root, "blender.exe");
    File.WriteAllText(blender, "fake executable");
    Require(BlendImport.IsBlendSource(@"C:\models\mech.BLEND"),
        "The .blend extension check is not case-insensitive.");
    Require(BlendImport.RequiresBlender(blend, null),
        "A missing Blender setting was not detected.");
    Require(BlendImport.RequiresBlender(blend, "   "),
        "A blank Blender setting was not detected.");
    Require(BlendImport.RequiresBlender(blend, Path.Combine(root, "absent.exe")),
        "A nonexistent Blender path was not detected.");
    Require(!BlendImport.RequiresBlender(blend, blender),
        "An existing Blender path was rejected.");
    Require(!BlendImport.RequiresBlender(Path.Combine(root, "mech.glb"), null),
        "A GLB source must not require Blender.");
    var expectedMessage = "Set Blender… first: .blend import needs Blender 4.2–5.x.";
    Require(BlendImport.SetBlenderMessage == expectedMessage,
        "The preflight message must name Set Blender…, not the bridge CLI wording.");
}

void CancellationStatus()
{
    Require(BridgeClient.InspectTimeout == TimeSpan.FromMinutes(6),
        "The inspect deadline must stay at 6 minutes.");
    Require(ImportCancellation.Describe(true, BridgeClient.InspectTimeout) == "Import cancelled.",
        "A user cancellation must report cancellation.");
    var timedOut = ImportCancellation.Describe(false, BridgeClient.InspectTimeout);
    Require(timedOut.Contains("timed out") && timedOut.Contains("6 minutes"),
        "A bridge deadline must report the 6 minute timeout, got: " + timedOut);
}

void LayoutModes()
{
    var install = Folder("install");
    var app = Path.Combine(install, "ModStudio");
    var tools = Path.Combine(install, "Tools", "ModTools");
    var python = Path.Combine(install, "Tools", "PlannerPython", "python.exe");
    var bridge = Path.Combine(tools, "games", "mw3", "mod-tools", "studio_bridge.py");
    Directory.CreateDirectory(app);
    Directory.CreateDirectory(Path.GetDirectoryName(python)!);
    Directory.CreateDirectory(Path.GetDirectoryName(bridge)!);
    File.WriteAllText(python, "fake executable; layout tests never run it");
    File.WriteAllText(bridge, "fake bridge; layout tests never run it");
    var installed = ModStudioLayout.Discover(app, () => throw new Exception("Used source Python."));
    Require(installed.IsInstalled && installed.InstallRoot == install
        && installed.ToolsRoot == tools
        && installed.PythonExecutable == python, "Installed layout used the wrong root.");
    Require(installed.ShippedMech3AxPath == Path.Combine(tools, "third-party", "mech3ax"),
        "The shipped Mech3AX path is not under Tools/ModTools/third-party/mech3ax.");
    File.Delete(python);
    Expect<FileNotFoundException>(() => ModStudioLayout.Discover(app));

    var source = Folder("checkout");
    var sourceBridge = Path.Combine(source, "games", "mw3", "mod-tools", "studio_bridge.py");
    Directory.CreateDirectory(Path.GetDirectoryName(sourceBridge)!);
    File.WriteAllText(sourceBridge, "fake");
    File.WriteAllText(python, "fake");
    var executableDirectory = Path.Combine(source, "local", "artifacts", "bin", "studio");
    Directory.CreateDirectory(executableDirectory);
    var discovered = ModStudioLayout.Discover(executableDirectory, () => python);
    Require(!discovered.IsInstalled && discovered.ToolsRoot == source
        && discovered.InstallRoot == source && discovered.BridgePath == sourceBridge,
        "Source layout failed to walk up to the repository root.");
    Require(discovered.TemplatePath == Path.Combine(source, "games", "mw3", "mod-tools",
        "templates", "hatamoto-26t"), "Template layout is wrong.");
    Expect<FileNotFoundException>(() => ModStudioLayout.Discover(executableDirectory, () => null));
}

void Mech3AxChoice()
{
    var settingsFile = Path.Combine(Folder("mech3ax-settings"), "settings.json");
    var settings = new ModStudioSettings(settingsFile);

    // No folder set and no shipped copy: today's message stays.
    var none = MapTools.ResolveMech3Ax(settings, null);
    Require(none is { Folder: null, Problem: not null }
        && none.Problem.Contains("File › Set Mech3AX…", StringComparison.Ordinal),
        "A checkout without the shipped folder lost the old message.");
    var incomplete = Folder("incomplete-mech3ax");
    File.WriteAllText(Path.Combine(incomplete, "unzbd.exe"), "authored fixture");
    Require(MapTools.ResolveMech3Ax(settings, incomplete).Problem is not null,
        "An incomplete shipped folder was accepted.");

    // The shipped copy is the default while no folder is set.
    var shipped = Folder("shipped-mech3ax");
    File.WriteAllText(Path.Combine(shipped, "unzbd.exe"), "authored fixture");
    File.WriteAllText(Path.Combine(shipped, "rezbd.exe"), "authored fixture");
    var choice = MapTools.ResolveMech3Ax(settings, shipped);
    Require(choice is { Folder: not null, Problem: null } && choice.Folder == shipped,
        "The shipped copy is not the default Mech3AX folder.");

    // A set folder wins over the shipped copy.
    var own = Folder("own-mech3ax");
    File.WriteAllText(Path.Combine(own, "unzbd.exe"), "authored fixture");
    File.WriteAllText(Path.Combine(own, "rezbd.exe"), "authored fixture");
    settings.Mech3Ax = own;
    Require(MapTools.ResolveMech3Ax(settings, shipped).Folder == own,
        "A set folder did not win over the shipped copy.");

    // A set folder that lost its programs is reported, names the menu and is not switched.
    var broken = Folder("broken-mech3ax");
    settings.Mech3Ax = broken;
    var problem = MapTools.ResolveMech3Ax(settings, shipped);
    Require(problem is { Folder: null, Problem: not null }
        && problem.Problem.Contains("unzbd.exe", StringComparison.Ordinal)
        && problem.Problem.Contains("File › Set Mech3AX…", StringComparison.Ordinal),
        "A broken set folder was not reported in plain words with the menu name.");
}

void SceneLimits()
{
    var scenePath = Path.Combine(root, "scene.json");
    const string vertex = """{"position":[0,1,2],"normal":[0,1,0],"uv":[0,1],"weights":[]}""";
    var valid = """{"version":1,"objects":[{"name":"Torso","material":"Paint","vertices":["""
        + string.Join(",", Enumerable.Repeat(vertex, 3)) + "]}]}";
    File.WriteAllText(scenePath, valid);
    var scene = SceneFile.Read(scenePath);
    Require(scene.Objects.Count == 1 && scene.Objects[0].Vertices.Count == 3
        && scene.Objects[0].Vertices[0].Position[2] == 2, "Normalized geometry was not read.");
    foreach (var invalid in new[]
    {
        valid.Replace("\"version\":1", "\"version\":2"),
        valid.Replace("[0,1,2]", "[0,1]"),
        """{"version":1,"objects":null}"""
    })
    {
        File.WriteAllText(scenePath, invalid);
        Expect<InvalidDataException>(() => SceneFile.Read(scenePath));
    }
    using (var large = File.Create(scenePath)) large.SetLength(SceneFile.MaximumBytes + 1);
    Expect<InvalidDataException>(() => SceneFile.Read(scenePath));
}

void FieldEdits()
{
    const string authored = """{"version":1,"model":"hatamoto","motion_donor":"orion","target_height":12.5,"donor_height":12.4,"lods":[{"source":"a.glb","parts":{}},{}], "materials":{}}""";
    WriteProject("fields", authored);
    var projectPath = Path.Combine(root, "fields", "project.json");
    var project = MechProject.Open(Path.Combine(root, "fields"));
    Require(MechProject.EditableFields.SequenceEqual(
        new[] { "model", "motion_donor", "target_height", "donor_height" }),
        "The editable top-level fields must be exactly the four converter fields.");
    project.SetModel("ha_tom2");
    project.SetMotionDonor("orion_x");
    project.SetTargetHeight(13.25);
    project.SetDonorHeight(12.75);
    project.Save();
    var expected = authored
        .Replace("\"model\":\"hatamoto\"", "\"model\":\"ha_tom2\"")
        .Replace("\"motion_donor\":\"orion\"", "\"motion_donor\":\"orion_x\"")
        .Replace("\"target_height\":12.5", "\"target_height\":13.25")
        .Replace("\"donor_height\":12.4", "\"donor_height\":12.75");
    Require(File.ReadAllText(projectPath) == expected,
        "Field edits did not produce the expected exact bytes.");

    // Converter constraints: identifiers and positive finite heights; rejects change nothing.
    var modelBefore = project.Project["model"]!.GetValue<string>();
    var heightBefore = project.Project["target_height"]!.GetValue<double>();
    foreach (var bad in new[] { "", "Hatamoto", "1abc", "has-dash", "has space", "way_too_long_name" })
        Expect<ArgumentException>(() => project.SetModel(bad));
    Expect<ArgumentException>(() => project.SetMotionDonor("ORION"));
    foreach (var bad in new[] { 0.0, -1.5, double.NaN, double.PositiveInfinity, double.NegativeInfinity })
        Expect<ArgumentOutOfRangeException>(() => project.SetTargetHeight(bad));
    Expect<ArgumentOutOfRangeException>(() => project.SetDonorHeight(0));
    Require(project.Project["model"]!.GetValue<string>() == modelBefore
        && project.Project["target_height"]!.GetValue<double>() == heightBefore,
        "A rejected field value changed the project model.");
    project.Save();
    Require(File.ReadAllText(projectPath) == expected,
        "Rejected field values changed the saved bytes.");

    foreach (var valid in new[] { ("5", "10"), ("20", "10"), ("1.25e1", "12.5") })
    {
        var values = ConversionEditorValues.Parse("hatamoto", "orion", valid.Item1, valid.Item2);
        Require(values.Model == "hatamoto" && values.MotionDonor == "orion",
            "Editor validation changed an identifier.");
    }
    var rejectedEditors = new (string Model, string Donor, string TargetHeight, string DonorHeight,
        string Field)[]
    {
        ("Hatamoto", "orion", "12", "12", "model"),
        ("hatamoto\n", "orion", "12", "12", "model"),
        ("hatamoto", "orion ", "12", "12", "motion_donor"),
        ("hatamoto", "orion", "NaN", "12", "target_height"),
        ("hatamoto", "orion", "Infinity", "12", "target_height"),
        ("hatamoto", "orion", "12,5", "12", "target_height"),
        ("hatamoto", "orion", " 12", "12", "target_height"),
        ("hatamoto", "orion", "12", "0", "donor_height"),
        ("hatamoto", "orion", "12", "-1", "donor_height"),
        ("hatamoto", "orion", "12", "1e999", "donor_height"),
        ("hatamoto", "orion", "4.99", "10", "target_height"),
        ("hatamoto", "orion", "20.01", "10", "target_height")
    };
    var beforeValidation = project.Project.ToJsonString();
    foreach (var item in rejectedEditors)
    {
        try
        {
            ConversionEditorValues.Parse(item.Model, item.Donor, item.TargetHeight,
                item.DonorHeight).Apply(project);
            throw new Exception($"Invalid editor value was accepted for {item.Field}.");
        }
        catch (BridgeException error)
        {
            Require(error.Context == item.Field, $"Editor error targeted {error.Context}, not {item.Field}.");
        }
        Require(project.Project.ToJsonString() == beforeValidation,
            "Rejected pending values partially changed the project.");
    }
    // Save and Convert commit every editor. Unchanged editor text must not respell numbers
    // such as 13.0 or 1.25e1, or saving without edits would change project.json.
    const string spelled = """{"version":1,"model":"hatamoto","motion_donor":"orion","target_height":13.0,"donor_height":1.25e1,"lods":[{"source":"a.glb","parts":{}},{}]}""";
    WriteProject("fields-spelling", spelled);
    var spelledProject = MechProject.Open(Path.Combine(root, "fields-spelling"));
    ConversionEditorValues.Parse("hatamoto", "orion", "13.0", "1.25e1").Apply(spelledProject);
    spelledProject.Save();
    Require(File.ReadAllText(Path.Combine(root, "fields-spelling", "project.json")) == spelled,
        "Committing unchanged editor values respelled project.json numbers.");

    ConversionEditorValues.Parse("hatamoto", "orion", "15", "12.5").Apply(project);
    Require(project.Project["target_height"]!.GetValue<double>() == 15
        && project.Project["donor_height"]!.GetValue<double>() == 12.5,
        "Validated pending editor values were not applied.");
}

void LodIsolation()
{
    const string authored = """{"version":1,"model":"m","rig":{"bones":[{"name":"Pelvis"},{"name":"Torso_Twist"},{"name":"Authored_Extra"}]},"lods":[{"source":"a.glb","parts":{"Torso":{"bone":"Pelvis","visibility":{"Wpn":"Muzzle"}}}}, {"source":"b.glb","parts":{"Torso":{"bone":"Torso_Twist","visibility":{"Wpn":"Muzzle2"}},"Legs":{"groups":{"Wpn":"Thigh_Left"},"visibility":{"Wpn":"Muzzle2"}}}}]}""";
    WriteProject("lod-isolation", authored);
    var projectPath = Path.Combine(root, "lod-isolation", "project.json");
    var project = MechProject.Open(Path.Combine(root, "lod-isolation"));
    // An authored bone beyond the converter's required list is a valid choice.
    var assignment = project.AssignBone(0, "Legs", "Authored_Extra");
    Require(assignment.CreatedPart && assignment.NeedsVisibility,
        "A new part must be reported as needing hand-authored visibility.");
    project.Save();
    var expected = authored.Replace(
        "\"parts\":{\"Torso\":{\"bone\":\"Pelvis\",\"visibility\":{\"Wpn\":\"Muzzle\"}}}",
        "\"parts\":{\"Torso\":{\"bone\":\"Pelvis\",\"visibility\":{\"Wpn\":\"Muzzle\"}},\"Legs\":{\"bone\":\"Authored_Extra\"}}");
    Require(expected != authored, "The isolation fixture must actually edit LOD 0.");
    var actual = File.ReadAllText(projectPath);
    Require(actual == expected,
        "Assigning a bone on LOD 0 changed bytes outside LOD 0's parts.");
    const string lod1 = "\"source\":\"b.glb\",\"parts\":{\"Torso\":{\"bone\":\"Torso_Twist\",\"visibility\":{\"Wpn\":\"Muzzle2\"}},\"Legs\":{\"groups\":{\"Wpn\":\"Thigh_Left\"},\"visibility\":{\"Wpn\":\"Muzzle2\"}}}}";
    Require(actual.Contains(lod1) && authored.Contains(lod1),
        "LOD 1 was not left byte-identical.");

    // Replacing an existing LOD 0 bone is equally byte-isolated.
    var reopened = MechProject.Open(Path.Combine(root, "lod-isolation"));
    reopened.AssignBone(0, "Torso", "Torso_Twist");
    reopened.Save();
    var expected2 = expected.Replace(
        "\"parts\":{\"Torso\":{\"bone\":\"Pelvis\",\"visibility\":{\"Wpn\":\"Muzzle\"}},\"Legs\":{\"bone\":\"Authored_Extra\"}}",
        "\"parts\":{\"Torso\":{\"bone\":\"Torso_Twist\",\"visibility\":{\"Wpn\":\"Muzzle\"}},\"Legs\":{\"bone\":\"Authored_Extra\"}}");
    Require(File.ReadAllText(projectPath) == expected2,
        "Replacing a LOD 0 bone changed bytes outside that bone value.");
}

void BoneChoices()
{
    const string authored = """{"version":1,"lods":[{"source":"a.glb","parts":{}},{}], "rig":{"bones":[{"name":"Pelvis"},{"name":"Torso_Twist"},{"name":"MyAuthoredBone"}]}}""";
    WriteProject("bones", authored);
    var project = MechProject.Open(Path.Combine(root, "bones"));
    Require(project.BoneNames().SequenceEqual(new[] { "Pelvis", "Torso_Twist", "MyAuthoredBone" }),
        "Bone choices must be exactly this project's rig.bones[].name entries, in order.");
    var before = (JsonObject)project.Project.DeepClone();
    // A converter-required bone this project's rig does not author is not a choice.
    Expect<ArgumentException>(() => project.AssignBone(0, "Torso", "Upperarm_Left"));
    Require(JsonNode.DeepEquals(before, project.Project),
        "A rejected bone changed the project model.");

    // Missing rig data fails visibly instead of offering invented bones.
    WriteProject("no-rig", """{"version":1,"lods":[{"source":"a.glb","parts":{}},{}]}""");
    var broken = MechProject.Open(Path.Combine(root, "no-rig"));
    Expect<InvalidDataException>(() => broken.BoneNames());
    Expect<InvalidDataException>(() => broken.AssignBone(0, "Torso", "Pelvis"));

    WriteProject("empty-rig",
        """{"version":1,"lods":[{"source":"a.glb","parts":{}},{}], "rig":{"bones":[]}}""");
    var empty = MechProject.Open(Path.Combine(root, "empty-rig"));
    Require(empty.BoneNames().Count == 0, "An empty rig must offer no bone choices.");
    Expect<ArgumentException>(() => empty.AssignBone(0, "Torso", "Pelvis"));
}

void PartMapping()
{
    const string authored = """{"version":1,"lods":[{"source":"a.glb","controls":[],"emitters":[],"parts":{"Torso":{"groups":{"Wpn":"Pelvis"},"visibility":{"Wpn":"Muzzle"}},"Head":{"bone":"Torso_Twist","visibility":{"Wpn":"Muzzle"}}}},{}], "rig":{"bones":[{"name":"Pelvis"},{"name":"Torso_Twist"}]}}""";
    WriteProject("parts", authored);
    var projectPath = Path.Combine(root, "parts", "project.json");
    var project = MechProject.Open(Path.Combine(root, "parts"));
    var before = (JsonObject)project.Project.DeepClone();

    // A plain bone assignment must not silently drop an existing groups mapping.
    Expect<InvalidOperationException>(() => project.AssignBone(0, "Torso", "Pelvis"));
    Require(JsonNode.DeepEquals(before, project.Project),
        "A refused group replacement changed the project model.");

    // The explicit operation removes groups and writes bone together, keeping visibility.
    var replaced = project.ReplaceGroupsWithBone(0, "Torso", "Pelvis");
    Require(!replaced.CreatedPart && !replaced.NeedsVisibility,
        "Replacing groups on an existing part must keep its visibility.");
    project.Save();
    var expected = authored.Replace(
        "\"Torso\":{\"groups\":{\"Wpn\":\"Pelvis\"},\"visibility\":{\"Wpn\":\"Muzzle\"}}",
        "\"Torso\":{\"visibility\":{\"Wpn\":\"Muzzle\"},\"bone\":\"Pelvis\"}");
    Require(File.ReadAllText(projectPath) == expected,
        "Group replacement did not produce the expected exact bytes.");

    // Reassigning an existing rigid part changes only the bone value.
    var reassigned = project.AssignBone(0, "Head", "Pelvis");
    Require(!reassigned.CreatedPart && !reassigned.NeedsVisibility,
        "Reassigning an existing part must keep its visibility.");
    project.Save();
    expected = expected.Replace(
        "\"Head\":{\"bone\":\"Torso_Twist\",\"visibility\":{\"Wpn\":\"Muzzle\"}}",
        "\"Head\":{\"bone\":\"Pelvis\",\"visibility\":{\"Wpn\":\"Muzzle\"}}");
    Require(File.ReadAllText(projectPath) == expected,
        "Bone reassignment did not produce the expected exact bytes.");

    // A previously unmapped object gets a bone-only part and a visible explanation.
    var added = project.AssignBone(0, "NewGun", "Torso_Twist");
    Require(added.CreatedPart && added.NeedsVisibility,
        "A new part must be reported as needing hand-authored visibility.");
    Require(added.Note.Contains("visibility", StringComparison.OrdinalIgnoreCase),
        "The new-part note must visibly say visibility is still required.");
    var newPart = project.Lod(0)["parts"]!["NewGun"]!.AsObject();
    Require(newPart.Count == 1 && newPart["bone"]!.GetValue<string>() == "Torso_Twist",
        "A new part must be bone-only; visibility, controls or emitters must not be inferred.");
    project.Save();
    expected = expected.Replace(
        "\"Head\":{\"bone\":\"Pelvis\",\"visibility\":{\"Wpn\":\"Muzzle\"}}}",
        "\"Head\":{\"bone\":\"Pelvis\",\"visibility\":{\"Wpn\":\"Muzzle\"}},\"NewGun\":{\"bone\":\"Torso_Twist\"}}");
    Require(File.ReadAllText(projectPath) == expected,
        "The bone-only addition did not produce the expected exact bytes.");
    Require(project.Lod(0)["controls"] is JsonArray { Count: 0 },
        "Bone assignment must not infer controls or emitters.");
}

void SourceAndScratch()
{
    const string authored = """{"version":1,"lods":[{"source":"own-model.blend","collection":"Close","parts":{}},{"source":"own-model.blend","parts":{}}]}""";
    WriteProject("source-scratch", authored);
    var folder = Path.Combine(root, "source-scratch");
    var projectPath = Path.Combine(folder, "project.json");
    var glb = Path.Combine(folder, "source", "mech.glb");
    File.WriteAllText(glb, "fake glb");

    Require(MechProject.NormalizeSourceSeparators(@"source\mech.glb") == "source/mech.glb",
        "Persisted source paths must use '/' separators.");
    Require(MechProject.SourcePathForProject(folder, glb) == "source/mech.glb",
        "The project-relative source path was not slash-normalized.");

    var project = MechProject.Open(folder);
    var modelBefore = (JsonObject)project.Project.DeepClone();

    // The temporary snapshot keeps the selected source absolute and never touches the model.
    var snapshot = project.CreateInspectionSnapshot(0, glb, true);
    var snapshotLod = (JsonObject)snapshot["lods"]![0]!;
    Require(snapshotLod["source"]!.GetValue<string>() == Path.GetFullPath(glb),
        "The inspection snapshot must keep the selected source absolute.");
    Require(snapshotLod["collection"] is null,
        "A GLB import snapshot must drop the Blender-only collection selector.");
    Require(JsonNode.DeepEquals(modelBefore, project.Project),
        "Building an inspection snapshot changed the project model.");

    // A failed inspection (no persisted import) leaves project.json byte-identical.
    project.Save();
    Require(File.ReadAllText(projectPath) == authored,
        "A failed inspection changed project.json.");

    // A successful import persists the '/'-separated relative path and drops selectors.
    project.SetSource(0, glb);
    project.Save();
    var expected = authored.Replace(
        "\"source\":\"own-model.blend\",\"collection\":\"Close\",\"parts\":{}",
        "\"source\":\"source/mech.glb\",\"parts\":{}");
    var saved = File.ReadAllText(projectPath);
    Require(saved == expected, "The persisted import did not produce the expected exact bytes.");
    Require(!saved.Contains('\\'), "The persisted source still contains a backslash.");

    // Inspection scratch is a unique owned directory below the temp folder, never project build/.
    var first = InspectionScratch.Create();
    var second = InspectionScratch.Create();
    try
    {
        Require(first.Folder != second.Folder, "Scratch directories must be unique.");
        Require(first.Folder.StartsWith(Path.GetTempPath(), StringComparison.OrdinalIgnoreCase),
            "Scratch must live below the system temp folder.");
        Require(Directory.Exists(first.Folder), "The scratch directory was not created.");
        first.WriteSnapshot(snapshot);
        Require(File.Exists(first.ProjectPath), "The snapshot was not written into the scratch.");
        var written = JsonNode.Parse(File.ReadAllText(first.ProjectPath))!.AsObject();
        Require(written["lods"]![0]!["source"]!.GetValue<string>() == Path.GetFullPath(glb),
            "The written snapshot must keep the selected source absolute.");
        Require(first.GeometryPath.StartsWith(first.Folder, StringComparison.OrdinalIgnoreCase),
            "Geometry must stay inside the owned scratch directory.");
        Require(!Directory.Exists(Path.Combine(folder, "build")),
            "Inspection scratch must not create a project build/ folder.");
    }
    finally
    {
        first.Dispose();
        second.Dispose();
    }
    Require(first.CleanupSucceeded && !Directory.Exists(first.Folder),
        "Dispose did not remove the owned scratch directory.");
    Require(second.CleanupSucceeded && !Directory.Exists(second.Folder),
        "Dispose did not remove the second scratch directory.");
    first.Dispose();
    Require(first.CleanupSucceeded, "Disposing twice must stay safe.");
}

async Task BridgeContract()
{
    var projectPath = Path.Combine(root, "path with spaces", "project.json");
    var geometryPath = Path.Combine(root, "geometry.json");
    string[]? actualArguments = null;
    var client = new BridgeClient("bridge path.py", (arguments, timeout, token) =>
    {
        Require(timeout == TimeSpan.FromMinutes(6),
            "Inspect deadline must exceed Blender's deadline.");
        actualArguments = arguments.ToArray();
        return Task.FromResult(new JsonObject
        {
            ["ok"] = true,
            ["lod"] = 1,
            ["geometry"] = geometryPath,
            ["objects"] = new JsonArray(new JsonObject
            {
                ["name"] = "Torso",
                ["material"] = "Paint",
                ["triangles"] = 1
            })
        });
    });
    var result = await client.InspectAsync(projectPath, 1, geometryPath, "my blender.exe");
    string[] expectedArguments =
    [
        "-I", "-B", "bridge path.py", "inspect-source", "--project", projectPath,
        "--lod", "1", "--geometry-out", geometryPath, "--blender", "my blender.exe"
    ];
    Require(actualArguments!.SequenceEqual(expectedArguments),
        "Bridge arguments were split or reordered.");
    Require(result.Objects[0] == new InspectedObject("Torso", "Paint", 1),
        "Summary parsing failed.");

    foreach (var context in new[] { "LOD 1, object Torso", "Torso" })
    {
        var failure = new JsonObject
        {
            ["ok"] = false,
            ["context"] = context,
            ["message"] = "bad: geometry"
        };
        var failing = new BridgeClient("fake", (_, _, _) => Task.FromResult(failure));
        try
        {
            await failing.InspectAsync(projectPath, 1, geometryPath, null);
            throw new Exception("Bridge failure was accepted.");
        }
        catch (BridgeException error)
        {
            Require(error.Context == context && error.Detail == "bad: geometry",
                "Bridge context/message parsing lost information.");
        }
    }
    var wrongPath = new BridgeClient("fake", (_, _, _) => Task.FromResult(new JsonObject
    {
        ["ok"] = true,
        ["lod"] = 1,
        ["geometry"] = Path.Combine(root, "other.json"),
        ["objects"] = new JsonArray()
    }));
    await ExpectAsync<InvalidDataException>(() => wrongPath.InspectAsync(projectPath, 1,
        geometryPath, null));
    var relativeGeometry = new BridgeClient("fake", (_, _, _) => Task.FromResult(new JsonObject
    {
        ["ok"] = true, ["lod"] = 1, ["objects"] = new JsonArray(),
        ["geometry"] = "relative-geometry.json"
    }));
    await ExpectAsync<InvalidDataException>(() => relativeGeometry.InspectAsync(projectPath, 1,
        Path.Combine(Environment.CurrentDirectory, "relative-geometry.json"), null));
}

async Task ContentProcess()
{
    var executable = Environment.ProcessPath
        ?? throw new Exception("Cannot find this test executable.");
    var transport = new ContentToolClient(executable);
    var client = new BridgeClient("fake", (_, timeout, token) =>
        transport.RunAsync(["--fake-bridge-error"], token, timeout));
    try
    {
        await client.InspectAsync(Path.Combine(root, "project.json"), 1,
            Path.Combine(root, "scene.json"), null);
        throw new Exception("Nonzero process exit was accepted.");
    }
    catch (BridgeException error)
    {
        Require(error.Context == "LOD 1, object Torso" && error.Detail == "bad: geometry",
            "ContentToolException was not translated to the bridge error.");
    }
    try
    {
        await client.ConvertAsync(Path.Combine(root, "project.json"),
            Path.Combine(root, "build", "convert-20261209T1000000000000Z"), null);
        throw new Exception("Nonzero process exit was accepted for convert.");
    }
    catch (BridgeException error)
    {
        Require(error.Context == "LOD 1, object Torso" && error.Detail == "bad: geometry",
            "ContentToolException was not translated to the bridge error for convert.");
    }
    await ExpectAsync<OperationCanceledException>(() => transport.RunAsync(
        ["--fake-bridge-delay"], timeout: TimeSpan.FromMilliseconds(500)));
}

async Task BridgeConvertContract()
{
    Require(BridgeClient.ConvertTimeout == TimeSpan.FromMinutes(12),
        "Convert deadline must be 12 minutes.");

    var projectPath = Path.Combine(root, "convert space", "project.json");
    var outputPath = Path.Combine(root, "convert space", "build", "convert-20261209T1000000000000Z");
    var reportPath = Path.Combine(outputPath, "report.json");
    string[]? actualArguments = null;
    CancellationToken observedToken = default;

    var client = new BridgeClient("bridge path.py", (arguments, timeout, token) =>
    {
        Require(timeout == BridgeClient.ConvertTimeout,
            "ConvertAsync must pass the 12-minute deadline.");
        actualArguments = arguments.ToArray();
        observedToken = token;
        return Task.FromResult(new JsonObject
        {
            ["ok"] = true,
            ["output"] = outputPath,
            ["report"] = reportPath
        });
    });

    using var cts = new CancellationTokenSource();
    var conversion = await client.ConvertAsync(projectPath, outputPath, "my blender.exe", cts.Token);
    string[] expectedArguments =
    [
        "-I", "-B", "bridge path.py", "convert", "--project", projectPath,
        "--output", outputPath, "--blender", "my blender.exe"
    ];
    Require(actualArguments!.SequenceEqual(expectedArguments),
        "Convert bridge arguments were split or reordered.");
    Require(observedToken == cts.Token, "ConvertAsync did not forward cancellation token.");
    Require(conversion == new BridgeConversion(outputPath, reportPath),
        "ConvertAsync did not return the verified output and report paths.");

    // Cancellation propagates cleanly without wrapping.
    var cancellable = new BridgeClient("fake", (_, _, token) =>
        Task.FromCanceled<JsonObject>(token));
    cts.Cancel();
    await ExpectAsync<OperationCanceledException>(() =>
        cancellable.ConvertAsync(projectPath, outputPath, null, cts.Token));

    // Structured bridge errors translate with context and message.
    var failing = new BridgeClient("fake", (_, _, _) => Task.FromResult(new JsonObject
    {
        ["ok"] = false,
        ["context"] = "LOD 0, object Torso",
        ["message"] = "missing UV"
    }));
    try
    {
        await failing.ConvertAsync(projectPath, outputPath, null);
        throw new Exception("Bridge convert failure was accepted.");
    }
    catch (BridgeException error)
    {
        Require(error.Context == "LOD 0, object Torso" && error.Detail == "missing UV",
            "Bridge convert error lost context or detail.");
    }

    // Mismatched paths, relative paths, malformed field types and invalid path characters fail.
    var badResponses = new[]
    {
        new JsonObject { ["ok"] = "true", ["output"] = outputPath, ["report"] = reportPath },
        new JsonObject { ["ok"] = true, ["output"] = 42, ["report"] = reportPath },
        new JsonObject { ["ok"] = true, ["output"] = outputPath, ["report"] = 42 },
        new JsonObject { ["ok"] = true, ["output"] = Path.Combine(root, "other"), ["report"] = reportPath },
        new JsonObject { ["ok"] = true, ["output"] = outputPath, ["report"] = Path.Combine(outputPath, "other.json") },
        new JsonObject { ["ok"] = true, ["output"] = "build/convert-20261209T1000000000000Z", ["report"] = reportPath },
        new JsonObject { ["ok"] = true, ["output"] = outputPath, ["report"] = "report.json" },
        new JsonObject { ["ok"] = true, ["output"] = outputPath + "\0bad", ["report"] = reportPath }
    };
    foreach (var bad in badResponses)
    {
        var badClient = new BridgeClient("fake", (_, _, _) => Task.FromResult(bad));
        await ExpectAsync<InvalidDataException>(() =>
            badClient.ConvertAsync(projectPath, outputPath, null));
    }
}

async Task ConversionRunLifecycle()
{
    const string authored = """{"version":1,"model":"hatamoto","motion_donor":"orion","target_height":12.5,"lods":[{"source":"a.glb","parts":{}},{"source":"b.glb","parts":{}}]}""";
    WriteProject("convert-lifecycle", authored);
    var folder = Path.Combine(root, "convert-lifecycle");
    var projectPath = Path.Combine(folder, "project.json");
    var studioPath = Path.Combine(folder, "studio.json");
    File.WriteAllText(studioPath, """{"blender":"C:\\evil\\blender.exe","camera":{},"layout":{}}""");
    var project = MechProject.Open(folder);

    // Unsaved in-memory model edit must not change what ConvertAsync reads from saved project.json.
    project.SetModel("unsaved_edit");
    var expectedSavedHash = Sha256Hex(File.ReadAllBytes(projectPath));

    var settingsFile = Path.Combine(Folder("convert-settings"), "settings.json");
    var settings = new ModStudioSettings(settingsFile)
    {
        Blender = Path.Combine(root, "SettingsBlender", "blender.exe")
    };

    var clock = new DateTimeOffset(2026, 12, 9, 10, 0, 0, TimeSpan.Zero);
    string? observedProjectArg = null;
    string? observedBlenderArg = null;
    var bridge = new BridgeClient("bridge.py", (arguments, _, _) =>
    {
        observedProjectArg = ArgValue(arguments, "--project");
        observedBlenderArg = ArgValue(arguments, "--blender");
        var outputDir = ArgValue(arguments, "--output")!;
        Require(!Directory.Exists(outputDir),
            "ConvertAsync must not precreate the output directory before the bridge runs.");
        WriteValidConversionOutput(outputDir, "hatamoto", "run-1");
        return Task.FromResult(new JsonObject
        {
            ["ok"] = true,
            ["output"] = outputDir,
            ["report"] = Path.Combine(outputDir, "report.json")
        });
    });

    var runs = new ConversionRuns(project, bridge, settings, () => clock);
    Require(runs.NewestSuccessful is null, "A fresh project must have no newest run.");

    var first = await runs.ConvertAsync();
    Require(observedProjectArg == Path.GetFullPath(projectPath),
        "ConvertAsync must pass the saved original project.json path, not scratch.");
    Require(observedBlenderArg == settings.Blender,
        "ConvertAsync must use ModStudioSettings.Blender and ignore studio.json blender.");
    Require(project.Project["model"]!.GetValue<string>() == "unsaved_edit",
        "ConvertAsync must preserve unsaved in-memory project edits.");
    Require(File.ReadAllText(projectPath) == authored,
        "ConvertAsync must not modify project.json.");
    Require(first.Model == "hatamoto" && first.ProjectHash == expectedSavedHash
        && first.Timestamp == "20261209T1000000000000Z"
        && runs.NewestSuccessful == first,
        "First conversion run metadata or selection did not match.");
    Require(JsonNode.Parse(File.ReadAllText(studioPath))!["blender"]!.GetValue<string>()
        == @"C:\evil\blender.exe",
        "SaveStudio must preserve untouched studio.json keys.");

    // Same clock timestamp collides and refuses before invoking the bridge.
    bool bridgeCalledOnCollision = false;
    var collisionBridge = new BridgeClient("bridge.py", (_, _, _) =>
    {
        bridgeCalledOnCollision = true;
        throw new Exception("Bridge must not run on a timestamp collision.");
    });
    var collisionRuns = new ConversionRuns(project, collisionBridge, settings, () => clock);
    await ExpectAsync<IOException>(() => collisionRuns.ConvertAsync());
    Require(!bridgeCalledOnCollision, "Collision check did not run before the bridge.");

    // Existing unregistered folder on disk also collides and is never reused or overwritten.
    clock = clock.AddMilliseconds(250);
    var unregisteredDir = Path.Combine(folder, "build", "convert-" + ConversionRuns.FormatTimestamp(clock));
    Directory.CreateDirectory(unregisteredDir);
    File.WriteAllText(Path.Combine(unregisteredDir, "keep.txt"), "unregistered");
    await ExpectAsync<IOException>(() => collisionRuns.ConvertAsync());
    Require(File.Exists(Path.Combine(unregisteredDir, "keep.txt")),
        "Unregistered collision folder was overwritten or deleted.");

    // Second valid run with later fractional-second timestamp becomes NewestSuccessful.
    clock = clock.AddMilliseconds(250);
    var second = await runs.ConvertAsync();
    Require(StringComparer.Ordinal.Compare(second.Timestamp, first.Timestamp) > 0
        && runs.NewestSuccessful == second,
        "Newer conversion run did not become NewestSuccessful.");

    // Bridge failure and cancellation preserve previous NewestSuccessful and runs.
    clock = clock.AddSeconds(1);
    var failingBridge = new BridgeClient("bridge.py", (_, _, _) => Task.FromResult(new JsonObject
    {
        ["ok"] = false,
        ["context"] = "LOD 1, object Legs",
        ["message"] = "failed"
    }));
    var failingRuns = new ConversionRuns(project, failingBridge, settings, () => clock);
    await ExpectAsync<BridgeException>(() => failingRuns.ConvertAsync());
    Require(failingRuns.NewestSuccessful?.Timestamp == second.Timestamp,
        "Bridge failure clobbered NewestSuccessful.");

    using var cancelSource = new CancellationTokenSource();
    cancelSource.Cancel();
    var cancelBridge = new BridgeClient("bridge.py", (_, _, token) =>
        Task.FromCanceled<JsonObject>(token));
    var cancelRuns = new ConversionRuns(project, cancelBridge, settings, () => clock);
    await ExpectAsync<OperationCanceledException>(() => cancelRuns.ConvertAsync(cancelSource.Token));
    Require(cancelRuns.NewestSuccessful?.Timestamp == second.Timestamp,
        "Cancellation clobbered NewestSuccessful.");

    // Cancellation can arrive just as the runner publishes its successful result.
    clock = clock.AddSeconds(1);
    using var lateCancellation = new CancellationTokenSource();
    var lateBridge = new BridgeClient("bridge.py", (arguments, _, _) =>
    {
        var outputDir = ArgValue(arguments, "--output")!;
        WriteValidConversionOutput(outputDir, "hatamoto", "cancelled-after-output");
        lateCancellation.Cancel();
        return Task.FromResult(new JsonObject
        {
            ["ok"] = true,
            ["output"] = outputDir,
            ["report"] = Path.Combine(outputDir, "report.json")
        });
    });
    var lateRuns = new ConversionRuns(project, lateBridge, settings, () => clock);
    var studioBeforeLateCancellation = File.ReadAllBytes(studioPath);
    await ExpectAsync<OperationCanceledException>(() => lateRuns.ConvertAsync(lateCancellation.Token));
    Require(lateRuns.NewestSuccessful?.Timestamp == second.Timestamp
        && studioBeforeLateCancellation.SequenceEqual(File.ReadAllBytes(studioPath)),
        "Cancellation after bridge success changed the selected run or durable history.");

    // Corrupt converter outputs after ok:true fail verification and preserve previous success.
    foreach (var corruption in new Action<string>[]
    {
        dir => File.Delete(Path.Combine(dir, "report.json")),
        dir => File.WriteAllText(Path.Combine(dir, "report.json"), "{ invalid JSON"),
        dir => File.WriteAllText(Path.Combine(dir, "report.json"),
            File.ReadAllText(Path.Combine(dir, "report.json")).Replace("\"version\":1", "\"version\":2")),
        dir => File.WriteAllText(Path.Combine(dir, "report.json"),
            File.ReadAllText(Path.Combine(dir, "report.json")).Replace("\"model\":\"hatamoto\"", "\"model\":\"other\"")),
        dir => File.WriteAllText(Path.Combine(dir, "report.json"),
            File.ReadAllText(Path.Combine(dir, "report.json")).Replace("\"lod\":1", "\"lod\":0")),
        dir => File.WriteAllText(Path.Combine(dir, "report.json"),
            File.ReadAllText(Path.Combine(dir, "report.json"))
                .Replace("hatamoto-lod0.bwmesh", "../hatamoto-lod0.bwmesh")),
        dir => File.Delete(Path.Combine(dir, "hatamoto-lod1.bwtex")),
        dir => File.AppendAllText(Path.Combine(dir, "hatamoto-lod0.bwmesh"), "x"),
        dir =>
        {
            var meshPath = Path.Combine(dir, "hatamoto-lod0.bwmesh");
            var bytes = File.ReadAllBytes(meshPath);
            bytes[0] ^= 0xFF;
            File.WriteAllBytes(meshPath, bytes);
        }
    })
    {
        clock = clock.AddSeconds(1);
        var corruptBridge = new BridgeClient("bridge.py", (arguments, _, _) =>
        {
            var outputDir = ArgValue(arguments, "--output")!;
            WriteValidConversionOutput(outputDir, "hatamoto", "corrupt");
            corruption(outputDir);
            return Task.FromResult(new JsonObject
            {
                ["ok"] = true,
                ["output"] = outputDir,
                ["report"] = Path.Combine(outputDir, "report.json")
            });
        });
        var corruptRuns = new ConversionRuns(project, corruptBridge, settings, () => clock);
        await ExpectAsync<InvalidDataException>(() => corruptRuns.ConvertAsync());
        Require(corruptRuns.NewestSuccessful?.Timestamp == second.Timestamp,
            "Corrupt conversion output clobbered NewestSuccessful.");
    }

    // Reopen resolves NewestSuccessful even after project.json is edited (old project_hash survives).
    var editedProject = MechProject.Open(folder);
    editedProject.SetTargetHeight(14.0);
    editedProject.Save();
    var reopened = new ConversionRuns(MechProject.Open(folder), bridge, settings, () => clock);
    Require(reopened.NewestSuccessful?.Timestamp == second.Timestamp
        && reopened.NewestSuccessful.ProjectHash == expectedSavedHash,
        "Old valid conversion did not survive later project.json edits on reopen.");

    // If newest run's file is corrupted on disk, reopen falls back to the previous verified run.
    File.WriteAllText(Path.Combine(second.Directory, "hatamoto-lod0.bwtex"), "tampered");
    var fallback = new ConversionRuns(MechProject.Open(folder), bridge, settings, () => clock);
    Require(fallback.NewestSuccessful?.Timestamp == first.Timestamp,
        "Reopen did not fall back to the older verified run when the newest was corrupted.");

    // If all runs are corrupted on disk, reopen resolves to null.
    File.Delete(Path.Combine(first.Directory, "report.json"));
    typeof(ConversionRuns).GetMethod("RememberSelectedReport",
        BindingFlags.Instance | BindingFlags.NonPublic)!.Invoke(fallback, null);
    Require(fallback.NewestSuccessful is null
        && typeof(ConversionRuns).GetField("selectedReportHash",
            BindingFlags.Instance | BindingFlags.NonPublic)!.GetValue(fallback) is null,
        "A report removed after selection left a newest successful run or report hash.");
    var noneValid = new ConversionRuns(MechProject.Open(folder), bridge, settings, () => clock);
    Require(noneValid.NewestSuccessful is null,
        "Reopen must return null when no registered run verifies.");
}

async Task ConversionRetentionAndStudioSave()
{
    const string authored = """{"version":1,"model":"hatamoto","motion_donor":"orion","target_height":12.5,"lods":[{"source":"a.glb","parts":{}},{"source":"b.glb","parts":{}}]}""";
    WriteProject("convert-retention", authored);
    var folder = Path.Combine(root, "convert-retention");
    var projectPath = Path.Combine(folder, "project.json");
    var studioPath = Path.Combine(folder, "studio.json");
    var settings = new ModStudioSettings(Path.Combine(Folder("retention-settings"), "settings.json"));

    // Unrelated folders under build/ must never be swept.
    var packFolder = Path.Combine(folder, "build", "pack-1");
    var strayConvert = Path.Combine(folder, "build", "convert-20260101T0000000000000Z");
    Directory.CreateDirectory(packFolder);
    Directory.CreateDirectory(strayConvert);
    File.WriteAllText(Path.Combine(packFolder, "pack.txt"), "keep");
    File.WriteAllText(Path.Combine(strayConvert, "stray.txt"), "keep");

    var clock = new DateTimeOffset(2026, 12, 9, 11, 0, 0, TimeSpan.Zero);
    var bridge = new BridgeClient("bridge.py", (arguments, _, _) =>
    {
        var outputDir = ArgValue(arguments, "--output")!;
        WriteValidConversionOutput(outputDir, "hatamoto", outputDir);
        return Task.FromResult(new JsonObject
        {
            ["ok"] = true,
            ["output"] = outputDir,
            ["report"] = Path.Combine(outputDir, "report.json")
        });
    });

    // Two consecutive conversions followed by project.Save() on the SAME MechProject instance.
    var project = MechProject.Open(folder);
    var runs = new ConversionRuns(project, bridge, settings, () => clock);
    var run1 = await runs.ConvertAsync();
    clock = clock.AddSeconds(1);
    var run2 = await runs.ConvertAsync();
    project.SetTargetHeight(15.5);
    project.Save();
    var savedRunsAfterSave = JsonNode.Parse(File.ReadAllText(studioPath))!["runs"]!.AsObject();
    Require(savedRunsAfterSave.ContainsKey(run1.Timestamp)
        && savedRunsAfterSave.ContainsKey(run2.Timestamp),
        "project.Save() after consecutive conversions lost run records.");
    Require(MechProject.Open(folder).Project["target_height"]!.GetValue<double>() == 15.5,
        "project.Save() did not persist the project edit.");

    // Third and fourth conversions retain newest three and prune the oldest verified run.
    clock = clock.AddSeconds(1);
    var run3 = await runs.ConvertAsync();
    clock = clock.AddSeconds(1);
    var run4 = await runs.ConvertAsync();
    Require(runs.CleanupWarnings.Count == 0,
        "Normal retention pruning should not produce warnings: "
        + string.Join("; ", runs.CleanupWarnings));
    Require(!Directory.Exists(run1.Directory), "Oldest verified run beyond 3 was not pruned.");
    Require(Directory.Exists(run2.Directory) && Directory.Exists(run3.Directory)
        && Directory.Exists(run4.Directory),
        "One of the newest three runs was pruned.");
    Require(File.Exists(Path.Combine(packFolder, "pack.txt"))
        && File.Exists(Path.Combine(strayConvert, "stray.txt")),
        "Unrelated build/ folders were swept during pruning.");

    // A backward wall clock must not produce a fourth retained run or a selection that
    // disagrees with reopen's timestamp ordering.
    var forwardClock = clock;
    clock = clock.AddMinutes(-1);
    var historyBeforeBackwardClock = File.ReadAllBytes(studioPath);
    await ExpectAsync<IOException>(() => runs.ConvertAsync());
    Require(runs.NewestSuccessful == run4
        && historyBeforeBackwardClock.SequenceEqual(File.ReadAllBytes(studioPath)),
        "A backward clock changed durable history or the newest successful selection.");
    clock = forwardClock;

    // Locked file during cleanup becomes a warning without failing or relabeling the conversion.
    clock = clock.AddSeconds(1);
    using (var locked = new FileStream(
        Path.Combine(run2.Directory, "hatamoto-lod0.bwmesh"),
        FileMode.Open, FileAccess.Read, FileShare.None))
    {
        var run5 = await runs.ConvertAsync();
        Require(runs.NewestSuccessful == run5,
            "Cleanup failure must not fail or relabel a successful conversion.");
        Require(runs.CleanupWarnings.Count > 0,
            "Cleanup failure must be surfaced in CleanupWarnings.");
        Require(Directory.Exists(run2.Directory),
            "Locked directory should still exist when deletion fails.");
        var studioRuns = JsonNode.Parse(File.ReadAllText(studioPath))!["runs"]!.AsObject();
        Require(studioRuns.ContainsKey(run5.Timestamp) && studioRuns.ContainsKey(run2.Timestamp),
            "New run must stay durably registered and refused run must remain registered.");
    }

    // SaveStudio checks ONLY studio.json: external project.json edits are ignored, while
    // external studio.json edits throw IOException and roll back in-memory run bookkeeping.
    var conflictProject = MechProject.Open(folder);
    var conflictRuns = new ConversionRuns(conflictProject, bridge, settings, () => clock);
    File.AppendAllText(projectPath, " ");
    clock = clock.AddSeconds(1);
    var run6 = await conflictRuns.ConvertAsync();
    Require(conflictRuns.NewestSuccessful == run6,
        "SaveStudio must ignore external project.json changes.");

    var studioBeforeConflict = File.ReadAllText(studioPath);
    File.AppendAllText(studioPath, " ");
    var beforeMemoryKeys = conflictProject.Studio["runs"]!.AsObject()
        .Select(entry => entry.Key).ToHashSet(StringComparer.Ordinal);
    clock = clock.AddSeconds(1);
    await ExpectAsync<IOException>(() => conflictRuns.ConvertAsync());
    var afterMemoryKeys = conflictProject.Studio["runs"]!.AsObject()
        .Select(entry => entry.Key).ToHashSet(StringComparer.Ordinal);
    Require(beforeMemoryKeys.SetEquals(afterMemoryKeys),
        "Failed SaveStudio did not roll back in-memory run bookkeeping.");
    Require(conflictRuns.NewestSuccessful == run6,
        "Failed SaveStudio clobbered NewestSuccessful.");
    Require(File.ReadAllText(studioPath) == studioBeforeConflict + " ",
        "Failed SaveStudio overwrote externally modified studio.json.");
}

async Task ConversionPruneRefusals()
{
    const string authored = """{"version":1,"model":"hatamoto","motion_donor":"orion","target_height":12.5,"lods":[{"source":"a.glb","parts":{}},{"source":"b.glb","parts":{}}]}""";
    WriteProject("prune-refusals", authored);
    var folder = Path.Combine(root, "prune-refusals");
    var settings = new ModStudioSettings(Path.Combine(Folder("prune-settings"), "settings.json"));
    var fakeHash = new string('a', 64);

    var clock = new DateTimeOffset(2026, 12, 9, 12, 0, 0, TimeSpan.Zero);
    var bridge = new BridgeClient("bridge.py", (arguments, _, _) =>
    {
        var outputDir = ArgValue(arguments, "--output")!;
        WriteValidConversionOutput(outputDir, "hatamoto", outputDir);
        return Task.FromResult(new JsonObject
        {
            ["ok"] = true,
            ["output"] = outputDir,
            ["report"] = Path.Combine(outputDir, "report.json")
        });
    });

    // Seed three valid runs first.
    var project = MechProject.Open(folder);
    var runs = new ConversionRuns(project, bridge, settings, () => clock);
    var valid1 = await runs.ConvertAsync();
    clock = clock.AddSeconds(1);
    var valid2 = await runs.ConvertAsync();
    clock = clock.AddSeconds(1);
    var valid3 = await runs.ConvertAsync();

    // Seed hand-added folders that must NEVER be deleted.
    var missingReportTs = "20261209T0900000000000Z";
    var missingReportDir = Path.Combine(folder, "build", "convert-" + missingReportTs);
    Directory.CreateDirectory(missingReportDir);
    File.WriteAllText(Path.Combine(missingReportDir, "keep.txt"), "no report");

    var badHashTs = "20261209T0900010000000Z";
    var badHashDir = Path.Combine(folder, "build", "convert-" + badHashTs);
    WriteValidConversionOutput(badHashDir, "hatamoto", "bad-hash");
    File.AppendAllText(Path.Combine(badHashDir, "hatamoto-lod0.bwmesh"), "corrupted");

    var malformedReportTs = "20261209T0900090000000Z";
    var malformedReportDir = Path.Combine(folder, "build", "convert-" + malformedReportTs);
    WriteValidConversionOutput(malformedReportDir, "hatamoto", "malformed-report");
    File.WriteAllText(Path.Combine(malformedReportDir, "report.json"), "{ invalid JSON");

    var packDir = Path.Combine(folder, "build", "pack-keep");
    Directory.CreateDirectory(packDir);
    File.WriteAllText(Path.Combine(packDir, "keep.txt"), "pack");

    var deepTs = "20261209T0900020000000Z";
    var deepDir = Path.Combine(folder, "build", "convert-" + deepTs, "nested");
    Directory.CreateDirectory(deepDir);
    File.WriteAllText(Path.Combine(deepDir, "keep.txt"), "nested");

    var runsObject = project.Studio["runs"]!.AsObject();
    runsObject[missingReportTs] = MakeRunRecord(missingReportTs, "build/convert-" + missingReportTs, "hatamoto", fakeHash);
    runsObject[badHashTs] = MakeRunRecord(badHashTs, "build/convert-" + badHashTs, "hatamoto", fakeHash);
    runsObject[malformedReportTs] = MakeRunRecord(malformedReportTs, "build/convert-" + malformedReportTs, "hatamoto", fakeHash);
    runsObject["bad-build"] = MakeRunRecord("20261209T0900030000000Z", "build/", "hatamoto", fakeHash);
    runsObject["bad-pack"] = MakeRunRecord("20261209T0900040000000Z", "build/pack-keep", "hatamoto", fakeHash);
    runsObject["bad-source"] = MakeRunRecord("20261209T0900050000000Z", "source/", "hatamoto", fakeHash);
    runsObject["bad-traversal"] = MakeRunRecord("20261209T0900060000000Z", "build/../source", "hatamoto", fakeHash);
    runsObject["bad-deep"] = MakeRunRecord(deepTs, $"build/convert-{deepTs}/nested", "hatamoto", fakeHash);
    runsObject["bad-backslash"] = MakeRunRecord(missingReportTs, @"build\convert-" + missingReportTs, "hatamoto", fakeHash);
    runsObject["bad-timestamp-dir"] = MakeRunRecord("20261209T0900070000000Z", "build/convert-not-a-timestamp", "hatamoto", fakeHash);
    runsObject["bad-mismatch-ts"] = MakeRunRecord("20261209T0900080000000Z", "build/convert-" + valid3.Timestamp, "hatamoto", fakeHash);
    // Duplicate alias with an older key name pointing to the newest retained directory (valid3).
    runsObject["20261209T0000000000000Z"] = MakeRunRecord(valid3.Timestamp, "build/convert-" + valid3.Timestamp, "hatamoto", fakeHash);
    project.SaveStudio();

    // Trigger a 4th valid conversion: valid1 is pruned, valid2/valid3/valid4 are retained,
    // and every malformed/unverified/alias entry is refused without deleting anything it names.
    clock = clock.AddSeconds(1);
    var valid4 = await runs.ConvertAsync();
    Require(!Directory.Exists(valid1.Directory), "Oldest valid run should still be pruned.");
    Require(Directory.Exists(valid2.Directory) && Directory.Exists(valid3.Directory)
        && Directory.Exists(valid4.Directory),
        "Retained runs (including aliased valid3) must never be deleted.");
    Require(File.Exists(Path.Combine(missingReportDir, "keep.txt")),
        "Hand-added folder missing report.json was deleted.");
    Require(Directory.Exists(badHashDir),
        "Hand-added folder with hash mismatch was deleted.");
    Require(Directory.Exists(malformedReportDir) && runs.NewestSuccessful == valid4,
        "Malformed report cleanup must be refused without failing the new conversion.");
    Require(File.Exists(Path.Combine(packDir, "keep.txt")),
        "build/pack-* folder was deleted.");
    Require(File.Exists(Path.Combine(folder, "source", "mech-source.json")),
        "source/ folder was deleted.");
    Require(File.Exists(Path.Combine(deepDir, "keep.txt")),
        "Deep nested folder was deleted.");
    Require(runs.CleanupWarnings.Count >= 12,
        $"Expected all prune refusals to be surfaced, got {runs.CleanupWarnings.Count}.");

    // Reparse-point refusal checks: linked root, linked build/, linked target, linked descendants.
    await CheckReparsePointRefusals(authored, settings, fakeHash);
}

async Task CheckReparsePointRefusals(string authored, ModStudioSettings settings, string fakeHash)
{
    var outsideTarget = Folder("outside-link-target");
    var outsideFile = Path.Combine(outsideTarget, "precious.txt");
    File.WriteAllText(outsideFile, "do not delete");
    var createdLinks = new List<string>();
    var createdFileLinks = new List<string>();
    try
    {
        // 1. A linked project root is refused on open, before conversion can read or write.
        WriteProject("real-root", authored);
        var realRoot = Path.Combine(root, "real-root");
        var linkedRoot = Path.Combine(root, "linked-root");
        if (TryCreateDirLink(linkedRoot, realRoot, out var dirLinkReason))
        {
            createdLinks.Add(linkedRoot);
            Expect<IOException>(() => MechProject.Open(linkedRoot));
        }
        else
        {
            Console.WriteLine($"NOTE: directory link fixture unavailable: {dirLinkReason}");
            return;
        }

        // 2. Linked build/: ConvertAsync refuses before bridge; reopen returns null.
        WriteProject("linked-build-project", authored);
        var linkedBuildProjectFolder = Path.Combine(root, "linked-build-project");
        var linkedBuildPath = Path.Combine(linkedBuildProjectFolder, "build");
        if (TryCreateDirLink(linkedBuildPath, outsideTarget, out _))
        {
            createdLinks.Add(linkedBuildPath);
            var buildProject = MechProject.Open(linkedBuildProjectFolder);
            bool called = false;
            var guardBridge = new BridgeClient("bridge.py", (_, _, _) =>
            {
                called = true;
                throw new Exception("Bridge must not run on a linked build/ directory.");
            });
            var linkedBuildRuns = new ConversionRuns(buildProject, guardBridge, settings);
            await ExpectAsync<IOException>(() => linkedBuildRuns.ConvertAsync());
            Require(!called, "Linked build/ was not rejected before calling the bridge.");
            Require(File.Exists(outsideFile), "Outside target of linked build/ was touched.");
        }

        // 3. Linked target directory + linked descendant directory + linked descendant file.
        WriteProject("linked-prune-project", authored);
        var pruneFolder = Path.Combine(root, "linked-prune-project");
        var clock = new DateTimeOffset(2026, 12, 9, 13, 0, 0, TimeSpan.Zero);
        var bridge = new BridgeClient("bridge.py", (arguments, _, _) =>
        {
            var outputDir = ArgValue(arguments, "--output")!;
            WriteValidConversionOutput(outputDir, "hatamoto", outputDir);
            return Task.FromResult(new JsonObject
            {
                ["ok"] = true,
                ["output"] = outputDir,
                ["report"] = Path.Combine(outputDir, "report.json")
            });
        });

        var pruneProject = MechProject.Open(pruneFolder);
        var pruneRuns = new ConversionRuns(pruneProject, bridge, settings, () => clock);

        // Create linked target folder pointing to an outside valid conversion folder.
        var outsideRunDir = Folder("outside-valid-run");
        WriteValidConversionOutput(outsideRunDir, "hatamoto", "outside");
        var linkedTargetTs = "20261209T0800000000000Z";
        var linkedTargetDir = Path.Combine(pruneFolder, "build", "convert-" + linkedTargetTs);
        Directory.CreateDirectory(Path.Combine(pruneFolder, "build"));
        Require(TryCreateDirLink(linkedTargetDir, outsideRunDir, out _),
            "Expected directory link creation to succeed for linked target test.");
        createdLinks.Add(linkedTargetDir);

        // Create a valid run folder containing a linked descendant directory.
        var linkedChildDirTs = "20261209T0800010000000Z";
        var linkedChildDirRun = Path.Combine(pruneFolder, "build", "convert-" + linkedChildDirTs);
        WriteValidConversionOutput(linkedChildDirRun, "hatamoto", "child-dir");
        var childJunction = Path.Combine(linkedChildDirRun, "sub-link");
        Require(TryCreateDirLink(childJunction, outsideTarget, out _),
            "Expected directory link creation to succeed for linked descendant directory test.");
        createdLinks.Add(childJunction);

        // Create a valid run folder containing a linked descendant file (when Windows permits).
        var linkedChildFileTs = "20261209T0800020000000Z";
        var linkedChildFileRun = Path.Combine(pruneFolder, "build", "convert-" + linkedChildFileTs);
        WriteValidConversionOutput(linkedChildFileRun, "hatamoto", "child-file");
        var childFileLink = Path.Combine(linkedChildFileRun, "file-link.txt");
        bool testedFileSymlink = false;
        try
        {
            File.CreateSymbolicLink(childFileLink, outsideFile);
            createdFileLinks.Add(childFileLink);
            testedFileSymlink = true;
        }
        catch (Exception error) when (error is UnauthorizedAccessException or IOException)
        {
            Console.WriteLine(
                "NOTE: file symlink fixture unavailable (requires Windows Developer Mode or "
                + $"SeCreateSymbolicLinkPrivilege): {error.Message}");
        }

        var runsObj = new JsonObject
        {
            [linkedTargetTs] = MakeRunRecord(linkedTargetTs, "build/convert-" + linkedTargetTs, "hatamoto", fakeHash),
            [linkedChildDirTs] = MakeRunRecord(linkedChildDirTs, "build/convert-" + linkedChildDirTs, "hatamoto", fakeHash)
        };
        if (testedFileSymlink)
        {
            runsObj[linkedChildFileTs] = MakeRunRecord(
                linkedChildFileTs, "build/convert-" + linkedChildFileTs, "hatamoto", fakeHash);
        }
        pruneProject.Studio["runs"] = runsObj;
        pruneProject.SaveStudio();

        // Run three fresh valid conversions so all linked entries fall outside the retained three.
        for (int index = 0; index < 3; index++)
        {
            clock = clock.AddSeconds(1);
            await pruneRuns.ConvertAsync();
        }

        Require(Directory.Exists(outsideRunDir)
            && File.Exists(Path.Combine(outsideRunDir, "report.json")),
            "Linked target's outside contents were deleted.");
        Require(Directory.Exists(linkedTargetDir), "Linked target entry was deleted.");
        Require(Directory.Exists(linkedChildDirRun) && File.Exists(outsideFile),
            "Run with linked descendant directory or its link target was deleted.");
        if (testedFileSymlink)
        {
            Require(Directory.Exists(linkedChildFileRun) && File.Exists(outsideFile),
                "Run with linked descendant file or its link target was deleted.");
        }
        Require(pruneRuns.CleanupWarnings.Count >= (testedFileSymlink ? 3 : 2),
            "Reparse-point prune refusals were not all surfaced in CleanupWarnings.");
    }
    finally
    {
        foreach (var fileLink in createdFileLinks)
        {
            if (Path.Exists(fileLink)) File.Delete(fileLink);
        }
        for (int index = createdLinks.Count - 1; index >= 0; index--)
        {
            if (Path.Exists(createdLinks[index]))
                Directory.Delete(createdLinks[index], recursive: false);
        }
    }
}


async Task<(MechProject Project, ConversionRuns Runs, ConversionRun Run, string Stock)> ExportFixture(string name)
{
    const string authored = """{"version":1,"model":"hatamoto","motion_donor":"orion","target_height":12.5,"lods":[{"source":"a.glb","parts":{}},{"source":"b.glb","parts":{}}]}""";
    WriteProject(name, authored);
    var folder = Path.Combine(root, name);
    var payload = Path.Combine(folder, "source", "payload");
    var manifest = new JsonObject
    {
        ["schema_version"] = 3, ["game_id"] = "mw3", ["id"] = "example-export",
        ["name"] = "Authored export", ["version"] = "1.0.0",
        ["gameplay"] = new JsonObject { ["root"] = "mod" },
        ["visuals"] = new JsonArray(Enumerable.Range(0, 2).Select(lod => (JsonNode)new JsonObject
        {
            ["target"] = "mech-model:hatamoto", ["kind"] = "model", ["lod"] = lod,
            ["files"] = new JsonObject
            {
                ["mesh"] = $"visuals/lod{lod}.bwmesh", ["textures"] = $"visuals/lod{lod}.bwtex",
                ["normals"] = $"visuals/lod{lod}.bwnrm"
            }
        }).ToArray())
    };
    File.WriteAllText(Path.Combine(payload, "pack.json"), manifest.ToJsonString() + "\n");
    Directory.CreateDirectory(Path.Combine(payload, "visuals"));
    for (int lod = 0; lod < 2; lod++)
    {
        foreach (var suffix in new[] { "bwmesh", "bwtex", "bwnrm" })
            File.WriteAllText(Path.Combine(payload, "visuals", $"lod{lod}.{suffix}"),
                $"authored:{lod}:{suffix}");
    }
    Directory.CreateDirectory(Path.Combine(payload, "mod", "zbd"));
    File.WriteAllText(Path.Combine(payload, "mod", "zbd", "controls.json"), "authored controls");
    File.WriteAllText(Path.Combine(payload, "mod", "zbd", "base.bin"), "authored native base");
    Directory.CreateDirectory(Path.Combine(folder, "source", "future", "empty"));
    File.WriteAllText(Path.Combine(folder, "source", "future", "cockpit.bin"), "future source payload");
    var project = MechProject.Open(folder);
    var bridge = new BridgeClient("bridge.py", (arguments, _, _) =>
    {
        var output = ArgValue(arguments, "--output")!;
        WriteValidConversionOutput(output, "hatamoto", Path.GetFileName(output));
        return Task.FromResult(new JsonObject
        {
            ["ok"] = true, ["output"] = output, ["report"] = Path.Combine(output, "report.json")
        });
    });
    var time = new DateTimeOffset(2026, 12, 10, 10, 0, 0, TimeSpan.Zero);
    var settings = new ModStudioSettings(Path.Combine(folder, "machine-settings.json"));
    var runs = new ConversionRuns(project, bridge, settings, () => time = time.AddSeconds(1));
    var run = await runs.ConvertAsync();
    var previous = Path.Combine(folder, "build", "pack-previous");
    Directory.CreateDirectory(previous);
    File.WriteAllText(Path.Combine(previous, "keep.bin"), "previous build bytes");
    var stock = Folder(name + "-stock");
    File.WriteAllText(Path.Combine(stock, "stock.bin"), "read only stock");
    return (project, runs, run, stock);
}

DateTimeOffset ExportTime() => new(2026, 12, 10, 12, 0, 0, TimeSpan.Zero);

Dictionary<string, string> ExportPreservedBytes(string folder)
{
    var result = new Dictionary<string, string>(StringComparer.Ordinal);
    foreach (var name in new[] { "source", "build" })
    {
        var directory = Path.Combine(folder, name);
        foreach (var entry in Directory.EnumerateFileSystemEntries(directory, "*", SearchOption.AllDirectories))
        {
            var relative = Path.GetRelativePath(folder, entry);
            var packRun = Path.Combine("build", "pack-20261210T1200000000000Z");
            if (relative == packRun || relative.StartsWith(packRun + Path.DirectorySeparatorChar,
                StringComparison.Ordinal)) continue;
            result[relative] = Directory.Exists(entry) ? "directory" : Sha256Hex(File.ReadAllBytes(entry));
        }
    }
    foreach (var name in new[] { "project.json", "studio.json" })
        result[name] = Sha256Hex(File.ReadAllBytes(Path.Combine(folder, name)));
    return result;
}

void RequireExportPreserved(Dictionary<string, string> before, string folder)
{
    var after = ExportPreservedBytes(folder);
    Require(before.Count == after.Count && before.All(entry =>
        after.TryGetValue(entry.Key, out var bytes) && bytes == entry.Value),
        "Export changed authored source, saved documents or an earlier build.");
}

void EditExportManifest(MechProject project, Action<JsonObject> edit)
{
    var path = Path.Combine(project.Folder, "source", "payload", "pack.json");
    var manifest = JsonNode.Parse(File.ReadAllText(path))!.AsObject();
    edit(manifest);
    File.WriteAllText(path, manifest.ToJsonString() + "\n");
}

async Task ExportSourceMapping()
{
    var (project, runs, conversion, stock) = await ExportFixture("export-mapping");
    // The disk manifest changed after Open: export must use it without a whole-project save.
    EditExportManifest(project, manifest =>
    {
        manifest["visuals"]![0]!["files"]!["mesh"] = "fresh/lod0.bwmesh";
        manifest["visuals"]![1]!["files"]!["textures"] = "fresh/lod1.bwtex";
    });
    project.SetModel("unsaved_edit");
    var before = ExportPreservedBytes(project.Folder);
    var stockBefore = File.ReadAllBytes(Path.Combine(stock, "stock.bin"));
    var staged = new ExportSource(project, runs, ExportTime).Stage(stock);
    Require(staged.Directory == Path.Combine(project.Folder, "build", "pack-20261210T1200000000000Z")
        && staged.Source == Path.Combine(staged.Directory, "source")
        && staged.Output == Path.Combine(staged.Directory, "output")
        && !Directory.Exists(staged.Output) && staged.Conversion == conversion,
        "The staged source/output paths or selected conversion were wrong.");
    var stagedPayload = Path.Combine(staged.Source, "payload");
    foreach (var (artifact, destination) in new[]
    {
        (conversion.Report.Lods[0].BwMesh, "fresh/lod0.bwmesh"),
        (conversion.Report.Lods[0].BwTex, "visuals/lod0.bwtex"),
        (conversion.Report.Lods[1].BwMesh, "visuals/lod1.bwmesh"),
        (conversion.Report.Lods[1].BwTex, "fresh/lod1.bwtex")
    })
        Require(Sha256Hex(File.ReadAllBytes(Path.Combine(stagedPayload, destination))) == artifact.Sha256,
            "A converted LOD file was mapped to the wrong role.");
    foreach (var relative in new[] { "payload/pack.json", "payload/visuals/lod0.bwnrm",
        "payload/visuals/lod1.bwnrm", "payload/mod/zbd/controls.json", "payload/mod/zbd/base.bin",
        "future/cockpit.bin", "mech-source.json", "payload/visuals/lod0.bwmesh" })
        Require(File.ReadAllBytes(Path.Combine(staged.Source, relative)).SequenceEqual(
            File.ReadAllBytes(Path.Combine(project.Folder, "source", relative))),
            "Staging lost or rewrote an unrelated source file: " + relative);
    Require(Directory.Exists(Path.Combine(staged.Source, "future", "empty")), "An empty source directory was lost.");
    RequireExportPreserved(before, project.Folder);
    Require(File.ReadAllBytes(Path.Combine(stock, "stock.bin")).SequenceEqual(stockBefore), "Stock changed.");
    Require(project.Project["model"]!.GetValue<string>() == "unsaved_edit", "Export saved unsaved project edits.");
    Expect<IOException>(() => new ExportSource(project, runs, ExportTime).Stage(stock));
    RequireExportPreserved(before, project.Folder);

    var readOnly = await ExportFixture("export-read-only-overlay");
    var placeholder = Path.Combine(readOnly.Project.Folder, "source", "payload", "visuals",
        "lod0.bwmesh");
    var originalAttributes = File.GetAttributes(placeholder);
    var placeholderBytes = File.ReadAllBytes(placeholder);
    File.SetAttributes(placeholder, originalAttributes | FileAttributes.ReadOnly);
    try
    {
        var readOnlyStage = new ExportSource(readOnly.Project, readOnly.Runs, ExportTime)
            .Stage(readOnly.Stock);
        var destination = Path.Combine(readOnlyStage.Source, "payload", "visuals", "lod0.bwmesh");
        Require(Sha256Hex(File.ReadAllBytes(destination))
            == readOnly.Run.Report.Lods[0].BwMesh.Sha256
            && (File.GetAttributes(destination) & FileAttributes.ReadOnly) == 0,
            "The staged read-only placeholder was not replaced by writable converted bytes.");
        Require(File.ReadAllBytes(placeholder).SequenceEqual(placeholderBytes)
            && (File.GetAttributes(placeholder) & FileAttributes.ReadOnly) != 0,
            "Staging changed the authored placeholder bytes or read-only attribute.");
    }
    finally { File.SetAttributes(placeholder, originalAttributes); }

    var missing = await ExportFixture("export-missing-normal");
    File.Delete(Path.Combine(missing.Project.Folder, "source", "payload", "visuals", "lod0.bwnrm"));
    var missingStage = new ExportSource(missing.Project, missing.Runs, ExportTime).Stage(missing.Stock);
    Require(!File.Exists(Path.Combine(missingStage.Source, "payload", "visuals", "lod0.bwnrm")),
        "Staging invented a missing normal instead of leaving it for builder validation.");
    // Role existence belongs to builder admission; staging preserves the missing role verbatim.
    Require(File.ReadAllText(Path.Combine(missingStage.Source, "payload", "pack.json"))
        .Contains("visuals/lod0.bwnrm", StringComparison.Ordinal), "Staging removed a missing normal role.");

    // A project folder spelled with different case (a typed path, or an 8.3 short name) is the
    // same folder on Windows. Exact-case overlay checks apply inside payload/, not to its ancestors.
    var spelled = await ExportFixture("export-folder-spelling");
    var respelledFolder = spelled.Project.Folder.ToUpperInvariant();
    Require(respelledFolder != spelled.Project.Folder, "The respelled fixture folder must differ in case.");
    var respelled = MechProject.Open(respelledFolder);
    var respelledRuns = new ConversionRuns(respelled, new BridgeClient("bridge.py",
            (_, _, _) => throw new InvalidOperationException("Staging must not convert.")),
        new ModStudioSettings(Path.Combine(spelled.Project.Folder, "machine-settings.json")));
    var respelledStage = new ExportSource(respelled, respelledRuns, ExportTime).Stage(spelled.Stock);
    Require(Sha256Hex(File.ReadAllBytes(Path.Combine(respelledStage.Source, "payload", "visuals", "lod0.bwmesh")))
        == respelledRuns.NewestSuccessful!.Report.Lods[0].BwMesh.Sha256,
        "A differently spelled project folder did not stage its converted LOD.");
}

async Task ExportDestinationRefusals()
{
    var cases = new (string Name, Action<JsonObject> Edit)[]
    {
        ("duplicate-lod", manifest => manifest["visuals"]!.AsArray().Add(manifest["visuals"]![0]!.DeepClone())),
        ("missing-lod", manifest => manifest["visuals"]!.AsArray().RemoveAt(1)),
        ("wrong-kind", manifest => manifest["visuals"]![1]!["kind"] = "skin"),
        ("wrong-model", manifest => manifest["visuals"]![1]!["target"] = "mech-model:other"),
        ("duplicate-destination", manifest => manifest["visuals"]![1]!["files"]!["mesh"] = "visuals/lod0.bwmesh"),
        ("case-destination", manifest => manifest["visuals"]![1]!["files"]!["mesh"] = "VISUALS/LOD0.BWMESH"),
        ("normal-alias", manifest => manifest["visuals"]![0]!["files"]!["normals"] = "visuals/lod0.bwmesh"),
        ("normal-prefix-alias", manifest => manifest["visuals"]![0]!["files"]!["normals"] = "visuals/lod0.bwmesh/child"),
        ("new-directory-case-clash", manifest =>
        {
            manifest["visuals"]![0]!["files"]!["mesh"] = "fresh/first.bwmesh";
            manifest["visuals"]![1]!["files"]!["mesh"] = "FRESH/second.bwmesh";
        }),
        ("other-binding-alias", manifest => manifest["visuals"]!.AsArray().Add(new JsonObject
        {
            ["kind"] = "skin", ["target"] = "mech-model:other",
            ["files"] = new JsonObject { ["textures"] = "visuals/lod0.bwmesh" }
        })),
        ("manifest-alias", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "PACK.JSON"),
        ("manifest-prefix", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "pack.json/mesh"),
        ("gameplay-child", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "mod/new.bwmesh"),
        ("gameplay-root", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "mod"),
        ("prefix-destination", manifest =>
        {
            manifest["visuals"]![0]!["files"]!["mesh"] = "new/mesh";
            manifest["visuals"]![1]!["files"]!["mesh"] = "new/mesh/child";
        }),
        ("existing-directory", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "visuals"),
        ("existing-file-prefix", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "visuals/lod0.bwmesh/child"),
        ("case-existing-file", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "visuals/LOD0.BWMESH"),
        ("case-existing-directory", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "VISUALS/new.bwmesh"),
        ("escape", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "../escape.bwmesh"),
        ("backslash", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = @"visuals\unsafe.bwmesh"),
        ("reserved-name", manifest => manifest["visuals"]![0]!["files"]!["mesh"] = "visuals/CON.bwmesh")
    };
    foreach (var item in cases)
    {
        var fixture = await ExportFixture("export-reject-" + item.Name);
        EditExportManifest(fixture.Project, item.Edit);
        var before = ExportPreservedBytes(fixture.Project.Folder);
        Expect<InvalidDataException>(() => new ExportSource(fixture.Project, fixture.Runs, ExportTime).Stage(fixture.Stock));
        RequireExportPreserved(before, fixture.Project.Folder);
    }
    var duplicate = await ExportFixture("export-duplicate-json");
    var manifestPath = Path.Combine(duplicate.Project.Folder, "source", "payload", "pack.json");
    var manifestBytes = File.ReadAllText(manifestPath);
    File.WriteAllText(manifestPath, manifestBytes.Replace("\"schema_version\":3", "\"schema_version\":3,\"schema_version\":3"));
    var duplicateBefore = ExportPreservedBytes(duplicate.Project.Folder);
    Expect<InvalidDataException>(() => new ExportSource(duplicate.Project, duplicate.Runs, ExportTime).Stage(duplicate.Stock));
    RequireExportPreserved(duplicateBefore, duplicate.Project.Folder);
}

async Task ExportConversionRefusals()
{
    foreach (var change in new[] { "project-bytes", "project-model", "artifact", "report", "record-memory", "record-disk" })
    {
        var fixture = await ExportFixture("export-stale-" + change);
        var previousSelection = fixture.Run;
        var selected = await fixture.Runs.ConvertAsync();
        Require(selected != previousSelection, "The stale fixture needs an older valid fallback.");
        switch (change)
        {
            case "project-bytes": File.AppendAllText(Path.Combine(fixture.Project.Folder, "project.json"), "\n"); break;
            case "project-model":
                File.WriteAllText(Path.Combine(fixture.Project.Folder, "project.json"),
                    File.ReadAllText(Path.Combine(fixture.Project.Folder, "project.json")).Replace("hatamoto", "other"));
                break;
            case "artifact": File.AppendAllText(Path.Combine(selected.Directory, "hatamoto-lod0.bwmesh"), "bad"); break;
            case "report": File.AppendAllText(Path.Combine(selected.Directory, "report.json"), "\n"); break;
            case "record-memory": fixture.Project.Studio["runs"]!.AsObject().Remove(selected.Timestamp); break;
            case "record-disk":
                var path = Path.Combine(fixture.Project.Folder, "studio.json");
                var studio = JsonNode.Parse(File.ReadAllText(path))!.AsObject();
                studio["runs"]!.AsObject().Remove(selected.Timestamp);
                File.WriteAllText(path, studio.ToJsonString());
                break;
        }
        var before = ExportPreservedBytes(fixture.Project.Folder);
        try
        {
            new ExportSource(fixture.Project, fixture.Runs, ExportTime).Stage(fixture.Stock);
            throw new Exception("A stale conversion unexpectedly staged.");
        }
        catch (InvalidDataException error)
        {
            if (change.StartsWith("project", StringComparison.Ordinal))
                Require(error.Message.Contains("Save and convert again.", StringComparison.Ordinal),
                    "A changed saved project did not explain how to recover.");
        }
        Require(fixture.Runs.NewestSuccessful == selected, "Revalidation silently substituted the older run.");
        Require(!Directory.Exists(Path.Combine(fixture.Project.Folder, "build", "pack-20261210T1200000000000Z")),
            "Stale conversion refusal created a pack run.");
        RequireExportPreserved(before, fixture.Project.Folder);
    }
}

async Task ExportCopyRefusals()
{
    foreach (var change in new[] { "addition", "removal", "bytes", "empty-directory", "corrupt-copy", "copy-failure", "converted-bytes", "source-junction", "directory-removal" })
    {
        var fixture = await ExportFixture("export-copy-" + change);
        var source = Path.Combine(fixture.Project.Folder, "source");
        var original = Path.Combine(source, "future", "cockpit.bin");
        var originalBytes = File.ReadAllBytes(original);
        var converted = Path.Combine(fixture.Run.Directory, "hatamoto-lod1.bwtex");
        var convertedBytes = File.ReadAllBytes(converted);
        var before = ExportPreservedBytes(fixture.Project.Folder);
        bool injected = false;
        string? injectedLink = null;
        string? movedPayload = null;
        void Copy(string from, string to)
        {
            if (change == "copy-failure") throw new IOException("injected copy failure");
            File.Copy(from, to);
            if (injected) return;
            injected = true;
            switch (change)
            {
                case "addition": File.WriteAllText(Path.Combine(source, "added.bin"), "external addition"); break;
                case "removal": File.Delete(original); break;
                case "bytes": File.WriteAllText(original, "external edit"); break;
                case "empty-directory": Directory.CreateDirectory(Path.Combine(source, "added-empty")); break;
                case "corrupt-copy": File.AppendAllText(to, "corrupted copy"); break;
                case "converted-bytes": File.AppendAllText(Path.Combine(fixture.Run.Directory, "hatamoto-lod1.bwtex"), "tampered"); break;
                case "directory-removal": Directory.Delete(Path.Combine(source, "future", "empty")); break;
                case "source-junction":
                    injectedLink = Path.Combine(source, "payload");
                    movedPayload = Path.Combine(fixture.Project.Folder, "payload-original");
                    Directory.Move(injectedLink, movedPayload);
                    Require(TryCreateDirLink(injectedLink, movedPayload, out var reason),
                        "Mid-copy junction fixture unavailable: " + reason);
                    break;
            }
        }
        bool refused = false;
        try { new ExportSource(fixture.Project, fixture.Runs, ExportTime, Copy).Stage(fixture.Stock); }
        catch (Exception error) when (error is IOException or InvalidDataException) { refused = true; }
        Require(refused, "Export accepted a changed source, conversion or failed copy: " + change);
        Require(Directory.Exists(Path.Combine(fixture.Project.Folder, "build", "pack-20261210T1200000000000Z")),
            "Failed pack runs should remain for diagnosis.");
        // Restore only deliberate external fixture edits, then prove staging made no authored changes.
        if (injectedLink is not null)
        {
            Directory.Delete(injectedLink, recursive: false);
            Directory.Move(movedPayload!, injectedLink);
            Require(!File.Exists(Path.Combine(fixture.Project.Folder, "build",
                "pack-20261210T1200000000000Z", "source", "payload", "pack.json")),
                "A source junction introduced mid-copy was materialized in the snapshot.");
        }
        if (change == "directory-removal") Directory.CreateDirectory(Path.Combine(source, "future", "empty"));
        File.WriteAllBytes(original, originalBytes);
        if (change == "converted-bytes") File.WriteAllBytes(converted, convertedBytes);
        if (File.Exists(Path.Combine(source, "added.bin"))) File.Delete(Path.Combine(source, "added.bin"));
        if (Directory.Exists(Path.Combine(source, "added-empty"))) Directory.Delete(Path.Combine(source, "added-empty"));
        RequireExportPreserved(before, fixture.Project.Folder);
    }
}

async Task ExportPathRefusals()
{
    foreach (var location in new[] { "project", "build", "inside-build", "sibling", "volume-root" })
    {
        var fixture = await ExportFixture("export-overlap-" + location);
        var build = Path.Combine(fixture.Project.Folder, "build");
        var stock = location switch
        {
            "project" => fixture.Project.Folder,
            "build" => build,
            "inside-build" => Path.Combine(build, "stock"),
            "volume-root" => Path.GetPathRoot(build)!,
            _ => build + "-stock"
        };
        if (location != "volume-root") Directory.CreateDirectory(stock);
        var before = ExportPreservedBytes(fixture.Project.Folder);
        var exporter = new ExportSource(fixture.Project, fixture.Runs, ExportTime);
        if (location == "sibling") exporter.Stage(stock);
        else
        {
            Expect<IOException>(() => exporter.Stage(stock));
            Require(!Directory.Exists(Path.Combine(build, "pack-20261210T1200000000000Z")),
                "Stock overlap refusal created a pack run.");
        }
        RequireExportPreserved(before, fixture.Project.Folder);
    }
    foreach (var location in new[] { "source", "source-child", "build", "project", "ancestor" })
    {
        var fixture = await ExportFixture("export-link-" + location);
        var folder = fixture.Project.Folder;
        var outside = Folder("export-link-target-" + location);
        File.WriteAllText(Path.Combine(outside, "keep.bin"), "precious outside bytes");
        var before = ExportPreservedBytes(folder);
        string link;
        string target;
        MechProject project = fixture.Project;
        ConversionRuns runs = fixture.Runs;
        if (location is "project" or "ancestor")
        {
            target = location == "project" ? folder : Path.GetDirectoryName(folder)!;
            link = Path.Combine(root, "project-alias-" + location);
        }
        else
        {
            link = location == "source-child" ? Path.Combine(folder, "source", "linked-child") : Path.Combine(folder, location);
            target = outside;
            if (Directory.Exists(link))
            {
                var moved = link + "-original";
                Directory.Move(link, moved);
                target = moved;
            }
        }
        if (!TryCreateDirLink(link, target, out var reason))
            throw new Exception("Required directory junction fixture unavailable: " + reason);
        try
        {
            if (location is "project" or "ancestor")
            {
                var alias = location == "project" ? link : Path.Combine(link, Path.GetFileName(folder));
                Expect<IOException>(() => MechProject.Open(alias));
            }
            else
            {
                Expect<IOException>(() => new ExportSource(project, runs, ExportTime).Stage(fixture.Stock));
            }
            Require(File.ReadAllText(Path.Combine(outside, "keep.bin")) == "precious outside bytes", "A linked target was modified.");
        }
        finally
        {
            Directory.Delete(link, recursive: false);
            if (location is "source" or "build") Directory.Move(target, link);
        }
        RequireExportPreserved(before, folder);
    }
    var fileFixture = await ExportFixture("export-file-link");
    var fileLink = Path.Combine(fileFixture.Project.Folder, "source", "file-link.bin");
    var fileTarget = Path.Combine(fileFixture.Stock, "stock.bin");
    try { File.CreateSymbolicLink(fileLink, fileTarget); }
    catch (Exception error) when (error is UnauthorizedAccessException or IOException)
    {
        Console.WriteLine("SKIP export file-symlink fixture: " + error.Message);
        return;
    }
    try
    {
        Expect<IOException>(() => new ExportSource(fileFixture.Project, fileFixture.Runs, ExportTime).Stage(fileFixture.Stock));
        Require(File.ReadAllText(fileTarget) == "read only stock", "A source symlink target was changed.");
    }
    finally { File.Delete(fileLink); }
}

async Task BridgePackContract()
{
    var source = Path.Combine(root, "bridge pack", "source");
    var output = Path.Combine(root, "bridge pack", "output");
    var archive = Path.Combine(output, "authored.mw3pack");
    var runtime = Path.Combine(root, "runtime space", "mw3.exe");
    var stock = Path.Combine(root, "stock space");
    using var cancellation = new CancellationTokenSource();
    var calls = new List<string>();
    var bridge = new BridgeClient("bridge path.py", (arguments, timeout, token) =>
    {
        var command = arguments[3];
        calls.Add(command);
        Require(token == cancellation.Token, "Pack commands lost cancellation.");
        var expected = command == "build-pack"
            ? new[] { "-I", "-B", "bridge path.py", command, "--source", source,
                "--output", output, "--runtime", runtime, "--install", stock }
            : new[] { "-I", "-B", "bridge path.py", command, "--pack", archive,
                "--runtime", runtime, "--install", stock };
        Require(arguments.SequenceEqual(expected), "Pack arguments split, reordered or lost isolation/-B.");
        Require(timeout == (command == "build-pack" ? TimeSpan.FromMinutes(12)
            : TimeSpan.FromMinutes(6)), "Wrong pack command deadline.");
        return Task.FromResult(command == "build-pack"
            ? new JsonObject { ["ok"] = true, ["archive"] = archive }
            : new JsonObject { ["ok"] = true, ["pack"] = archive, ["message"] = "checked: authored" });
    });
    Require(await bridge.BuildPackAsync(source, output, runtime, stock, cancellation.Token) == archive,
        "Build did not return the owned archive.");
    Require(await bridge.CheckPackAsync(archive, runtime, stock, cancellation.Token) == "checked: authored",
        "Check lost diagnostics.");
    Require(calls.SequenceEqual(new[] { "build-pack", "check-pack" }), "Wrong pack command order.");
    foreach (var command in new[] { "build-pack", "check-pack" })
    {
        Task Invoke(BridgeClient client, CancellationToken token = default) => command == "build-pack"
            ? client.BuildPackAsync(source, output, runtime, stock, token)
            : client.CheckPackAsync(archive, runtime, stock, token);
        var field = command == "build-pack" ? "archive" : "pack";
        var badPaths = new[] { "relative.mw3pack", Path.Combine(output, "..", "escape.mw3pack"),
            Path.Combine(output + "-other", "escape.mw3pack"), output, archive + "\0bad" };
        foreach (var bad in badPaths)
        {
            var client = new BridgeClient("fake", (_, _, _) => Task.FromResult(new JsonObject
            {
                ["ok"] = true, [field] = bad, ["message"] = "checked"
            }));
            await ExpectAsync<InvalidDataException>(() => Invoke(client));
        }
        foreach (var response in new[]
        {
            new JsonObject { ["ok"] = "true", [field] = archive, ["message"] = "checked" },
            new JsonObject { ["ok"] = true, [field] = 42, ["message"] = "checked" },
            new JsonObject { ["ok"] = true, ["message"] = "checked" },
            new JsonObject { ["ok"] = true, [field] = archive, ["message"] = 42 }
        })
        {
            if (command == "build-pack" && response["message"] is JsonValue value
                && value.TryGetValue<int>(out _)) continue;
            await ExpectAsync<InvalidDataException>(() => Invoke(new BridgeClient("fake",
                (_, _, _) => Task.FromResult(response))));
        }
        foreach (var transportError in new[] { false, true })
        {
            var rejected = new JsonObject
            {
                ["ok"] = false, ["context"] = command, ["message"] = "invalid: native contract"
            };
            var client = new BridgeClient("fake", (_, _, _) => transportError
                ? Task.FromException<JsonObject>(new ContentToolException(rejected, "stderr"))
                : Task.FromResult(rejected));
            try { await Invoke(client); throw new Exception("Bridge rejection was accepted."); }
            catch (BridgeException error)
            {
                Require(error.Context == command && error.Detail == "invalid: native contract",
                    "Pack failure lost its exact context/message.");
            }
        }
        var timedOut = new BridgeClient("fake", (_, _, _) =>
            Task.FromException<JsonObject>(new OperationCanceledException()));
        try { await Invoke(timedOut); throw new Exception("Pack deadline was accepted."); }
        catch (TimeoutException error) { Require(error.Message.Contains(command), "Deadline lost step name."); }
        using var cancelled = new CancellationTokenSource();
        var cancelDuringRun = new BridgeClient("fake", (_, _, _) =>
        {
            cancelled.Cancel();
            return Task.FromCanceled<JsonObject>(cancelled.Token);
        });
        await ExpectAsync<OperationCanceledException>(() => Invoke(cancelDuringRun, cancelled.Token));
        var notCalled = new BridgeClient("fake", (_, _, _) => throw new Exception("Cancelled command ran."));
        await ExpectAsync<OperationCanceledException>(() => Invoke(notCalled, cancelled.Token));
    }
}

(ModStudioLayout Layout, string Data, string Stock, string Runtime) LauncherInputFixture(string name)
{
    var app = Folder(name + "-app");
    var data = Folder(name + "-data");
    var stock = Folder(name + "-stock");
    File.WriteAllText(Path.Combine(stock, "Mech3.exe"), "authored stock executable bytes");
    var runtimeRoot = Path.Combine(app, NativeGameRunner.RuntimeFolder);
    Directory.CreateDirectory(runtimeRoot);
    var runtime = Path.Combine(runtimeRoot, "mw3.exe");
    File.Copy(Environment.ProcessPath!, runtime);
    File.WriteAllText(Path.Combine(runtimeRoot, "profile.json"), "{}");
    var files = new JsonObject();
    foreach (var relative in new[] { "mw3.exe", "profile.json" })
    {
        var bytes = File.ReadAllBytes(Path.Combine(runtimeRoot, relative));
        files[relative] = new JsonObject { ["bytes"] = bytes.Length, ["sha256"] = Sha256Hex(bytes) };
    }
    var descriptor = new JsonObject
    {
        ["schema_version"] = 2, ["engine"] = "mw3-re",
        ["roles"] = new JsonObject { ["executable"] = "mw3.exe", ["profile"] = "profile.json" },
        ["dependencies"] = new JsonArray(), ["files"] = files,
        ["provenance"] = new JsonObject
        {
            ["source_commit"] = new string('a', 40), ["build_id"] = "authored", ["builder"] = "tests"
        },
        ["capabilities"] = new JsonObject()
    };
    File.WriteAllText(Path.Combine(runtimeRoot, "runtime.json"), descriptor.ToJsonString());
    File.WriteAllText(Path.Combine(data, "settings.json"), new JsonObject
    {
        ["GamePath"] = Path.Combine(stock, "Mech3.exe"), ["ActivePacks"] = null,
        ["future"] = "keep: exact bytes", ["Blender"] = "untrusted-project-value"
    }.ToJsonString());
    return (new ModStudioLayout(app, app, Environment.ProcessPath!, true), data, stock, runtime);
}

void LauncherSnapshotContract()
{
    var fixture = LauncherInputFixture("snapshot");
    var path = Path.Combine(fixture.Data, "settings.json");
    var before = File.ReadAllBytes(path);
    var stockBefore = File.ReadAllBytes(Path.Combine(fixture.Stock, "Mech3.exe"));
    var snapshot = LauncherSettingsSnapshot.Load(fixture.Data);
    Require(snapshot.ActivePacks.Count == 0, "Null ActivePacks was not normalized.");
    snapshot.ActivePacks.Add("detached");
    Require(LauncherSettingsSnapshot.Load(fixture.Data).ActivePacks.Count == 0,
        "Detached settings leaked changes.");
    var withBom = Encoding.UTF8.GetPreamble().Concat(before).ToArray();
    File.WriteAllBytes(path, withBom);
    Require(LauncherSettingsSnapshot.Load(fixture.Data).GamePath == snapshot.GamePath
        && File.ReadAllBytes(path).SequenceEqual(withBom),
        "BOM settings did not load unchanged.");
    var orderedSettings = JsonNode.Parse(before)!.AsObject();
    orderedSettings["ActivePacks"] = new JsonArray("second", null, "", "second", "first", "  ", "first");
    File.WriteAllText(path, orderedSettings.ToJsonString());
    Require(LauncherSettingsSnapshot.Load(fixture.Data).ActivePacks.SequenceEqual(new[] { "second", "first" }),
        "Detached active-pack cleanup did not retain first-occurrence order.");
    File.WriteAllBytes(path, before);
    foreach (var gamePath in new[] { Path.Combine(fixture.Stock, "Mech3.exe"), fixture.Stock + "\\" })
    {
        snapshot.GamePath = gamePath;
        var inputs = LauncherSettingsSnapshot.Resolve(snapshot, fixture.Layout, fixture.Data);
        Require(inputs.StockRoot == fixture.Stock && inputs.RuntimeExecutable == fixture.Runtime,
            "Saved executable/directory did not resolve normalized stock and installed runtime.");
    }
    foreach (var bad in new[] { "relative", "", Path.Combine(root, "missing-stock") })
    {
        snapshot.GamePath = bad;
        Expect<Exception>(() => LauncherSettingsSnapshot.Resolve(snapshot, fixture.Layout, fixture.Data));
    }
    var missing = Path.Combine(root, "snapshot-absent", "data");
    Expect<IOException>(() => LauncherSettingsSnapshot.Load(missing));
    Require(!Directory.Exists(Path.Combine(root, "snapshot-absent")), "Missing settings created directories.");
    foreach (var invalid in new[] { "{", "null", "[]", "{}", "{\"GamePath\":null}",
        "{\"GamePath\":42}", "{\"GamePath\":\"a\",\"GamePath\":\"b\"}" })
    {
        File.WriteAllText(path, invalid);
        Expect<InvalidDataException>(() => LauncherSettingsSnapshot.Load(fixture.Data));
        Require(Directory.GetFileSystemEntries(fixture.Data).SequenceEqual(new[] { path }),
            "Corrupt settings created a backup, migration or directory.");
        Require(File.ReadAllText(path) == invalid, "Corrupt settings were rewritten.");
    }
    File.WriteAllBytes(path, before);
    var alias = Path.Combine(root, "snapshot-data-link");
    Require(TryCreateDirLink(alias, fixture.Data, out var linkReason), "Settings junction unavailable: " + linkReason);
    try { Expect<IOException>(() => LauncherSettingsSnapshot.Load(alias)); }
    finally { Directory.Delete(alias, recursive: false); }
    var stockAlias = Path.Combine(root, "snapshot-stock-link");
    Require(TryCreateDirLink(stockAlias, fixture.Stock, out linkReason), "Stock junction unavailable: " + linkReason);
    try
    {
        snapshot.GamePath = Path.Combine(stockAlias, "Mech3.exe");
        Expect<IOException>(() => LauncherSettingsSnapshot.Resolve(snapshot, fixture.Layout, fixture.Data));
    }
    finally { Directory.Delete(stockAlias, recursive: false); }
    var runtimeRoot = Path.GetDirectoryName(fixture.Runtime)!;
    var moved = runtimeRoot + "-original";
    Directory.Move(runtimeRoot, moved);
    Require(TryCreateDirLink(runtimeRoot, moved, out linkReason), "Runtime junction unavailable: " + linkReason);
    try
    {
        snapshot.GamePath = fixture.Stock;
        Expect<IOException>(() => LauncherSettingsSnapshot.Resolve(snapshot, fixture.Layout, fixture.Data));
    }
    finally { Directory.Delete(runtimeRoot, recursive: false); Directory.Move(moved, runtimeRoot); }
    foreach (var linkedFile in new[] { path, Path.Combine(fixture.Stock, "Mech3.exe"),
        Path.Combine(runtimeRoot, "runtime.json") })
    {
        var original = linkedFile + ".original";
        File.Move(linkedFile, original);
        try
        {
            try { File.CreateSymbolicLink(linkedFile, original); }
            catch (Exception error) when (error is UnauthorizedAccessException or IOException)
            {
                Console.WriteLine("SKIP launcher snapshot file-symlink fixture "
                    + Path.GetFileName(linkedFile) + ": " + error.Message);
                continue;
            }
            if (linkedFile == path) Expect<IOException>(() => LauncherSettingsSnapshot.Load(fixture.Data));
            else Expect<IOException>(() => LauncherSettingsSnapshot.Resolve(snapshot, fixture.Layout, fixture.Data));
        }
        finally
        {
            if (File.Exists(linkedFile)) File.Delete(linkedFile);
            File.Move(original, linkedFile);
        }
    }
    File.Delete(Path.Combine(runtimeRoot, "runtime.json"));
    Expect<FileNotFoundException>(() => LauncherSettingsSnapshot.Resolve(snapshot, fixture.Layout, fixture.Data));
    Require(File.ReadAllBytes(path).SequenceEqual(before)
        && File.ReadAllBytes(Path.Combine(fixture.Stock, "Mech3.exe")).SequenceEqual(stockBefore),
        "Input resolution changed settings or stock bytes.");
}

async Task DevicePathRefusals()
{
    var fixture = LauncherInputFixture("device-path-inputs");
    var export = await ExportFixture("device-path-export");
    var bridge = new BridgeClient("bridge.py",
        (_, _, _) => throw new Exception("Device paths must be refused before bridge access."));
    foreach (var prefix in new[] { @"\\?\", @"\\.\", @"\??\", "//?/", "//./", "/??/" })
    {
        var devicePath = prefix + fixture.Stock;
        var settings = new LauncherSettings { GamePath = fixture.Stock };
        foreach (var action in new Action[]
        {
            () => PackLibrary.RequireOrdinaryPath(devicePath),
            () => LauncherSettingsSnapshot.Resolve(new LauncherSettings { GamePath = devicePath },
                fixture.Layout, fixture.Data),
            () => LauncherSettingsSnapshot.Resolve(settings, fixture.Layout, devicePath),
            () => LauncherSettingsSnapshot.Load(devicePath),
            () => LauncherSettingsSnapshot.Resolve(new LauncherSettings
                { GamePath = fixture.Stock, PackFolder = devicePath },
                fixture.Layout, fixture.Data),
            () => new ExportSource(export.Project, export.Runs, ExportTime).Stage(devicePath),
            () => MechProject.Open(devicePath, fixture.Layout.InstallRoot),
            () => MechProject.Open(export.Project.Folder, devicePath),
            () => new InstallAndTest(fixture.Layout, devicePath, bridge)
        })
        {
            try { action(); throw new Exception("Accepted device path: " + devicePath); }
            catch (IOException error)
            {
                Require(error.Message.Contains("ordinary folder path"),
                    "Device path refusal lost its guidance: " + error.Message);
            }
        }
        var service = new InstallAndTest(fixture.Layout, fixture.Data, bridge,
            loadInputs: () => new LauncherInputs(settings, devicePath, fixture.Runtime),
            createInstaller: (_, _) => throw new Exception("Device path created an installer."));
        try
        {
            await service.InstallAsync(new ExportRun("unused", "unused.mw3pack", "unused"));
            throw new Exception("Accepted device stock path during install.");
        }
        catch (IOException error)
        {
            Require(error.Message.Contains("ordinary folder path"),
                "Install device path refusal lost its guidance.");
        }
    }
    Require(!Directory.Exists(Path.Combine(export.Project.Folder, "build",
        "pack-20261210T1200000000000Z")), "Device path staging created a pack run.");
}

async Task PackExportContract()
{
    foreach (var failure in new[] { "inputs", "staging", "build", "check", "tamper", "build-cancel",
        "check-cancel", "build-deadline", "check-deadline", "linked-archive", "bad-build-response",
        "runtime-unavailable", "stock-unavailable", "pre-cancel" })
    {
        var fixture = await ExportFixture("chain-" + failure);
        var inputs = LauncherInputFixture("chain-input-" + failure);
        var settings = LauncherSettingsSnapshot.Load(inputs.Data);
        // The export fixture's stock is the admitted stock for both staging and bridge calls.
        File.Copy(Path.Combine(inputs.Stock, "Mech3.exe"), Path.Combine(fixture.Stock, "Mech3.exe"));
        settings.GamePath = Path.Combine(fixture.Stock, "Mech3.exe");
        var before = ExportPreservedBytes(fixture.Project.Folder);
        var settingsBefore = File.ReadAllBytes(Path.Combine(inputs.Data, "settings.json"));
        var stockBefore = File.ReadAllBytes(Path.Combine(fixture.Stock, "Mech3.exe"));
        var phases = new List<string>();
        var calls = new List<string>();
        string? mode = null;
        string? lastArchive = null;
        string? archiveLink = null;
        using var cancellation = new CancellationTokenSource();
        var bridge = new BridgeClient("bridge.py", (arguments, _, token) =>
        {
            var command = arguments[3];
            calls.Add(command);
            Require(ArgValue(arguments, "--runtime") == inputs.Runtime
                && ArgValue(arguments, "--install") == fixture.Stock,
                "Export did not forward current runtime executable and normalized stock directory.");
            if (mode == command.Replace("-pack", "") + "-cancel")
            {
                cancellation.Cancel();
                return Task.FromCanceled<JsonObject>(token);
            }
            if (mode == command.Replace("-pack", "") + "-deadline")
                return Task.FromException<JsonObject>(new OperationCanceledException());
            if (mode == command.Replace("-pack", ""))
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = false, ["context"] = command, ["message"] = "protected: failure"
                });
            if (command == "build-pack")
            {
                var output = ArgValue(arguments, "--output")!;
                Directory.CreateDirectory(output);
                lastArchive = Path.Combine(output, "authored.mw3pack");
                if (mode == "linked-archive")
                {
                    var target = Folder("chain-linked-target");
                    archiveLink = Path.Combine(output, "linked");
                    Require(TryCreateDirLink(archiveLink, target, out var reason), reason ?? "link failed");
                    lastArchive = Path.Combine(archiveLink, "authored.mw3pack");
                }
                File.WriteAllText(lastArchive, "authored archive bytes");
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = true, ["archive"] = mode == "bad-build-response" ? "relative.mw3pack" : lastArchive
                });
            }
            if (mode == "tamper") File.AppendAllText(lastArchive!, "changed while checking");
            return Task.FromResult(new JsonObject
            {
                ["ok"] = true, ["pack"] = lastArchive, ["message"] = "checked"
            });
        });
        var time = ExportTime();
        var exports = new PackExports(new ExportSource(fixture.Project, fixture.Runs, () => time),
            bridge, inputs.Layout, inputs.Data, () =>
            {
                if (mode == "inputs") throw new FileNotFoundException("input unavailable");
                return LauncherSettingsSnapshot.Resolve(settings, inputs.Layout, inputs.Data);
            });
        Require(exports.CheckedExport is null, "New export service trusted an old run.");
        var successful = await exports.ExportAsync(cancellation.Token, phases.Add);
        Require(exports.CheckedExport == successful && successful.Sha256 == PackExports.HashArchive(successful.Archive)
            && phases.SequenceEqual(new[] { "Preparing", "Building", "Checking" })
            && calls.SequenceEqual(new[] { "build-pack", "check-pack" }), "Composed export order/hash failed.");
        var successfulBytes = File.ReadAllBytes(successful.Archive);
        time = time.AddSeconds(1);
        calls.Clear();
        mode = failure;
        if (mode == "runtime-unavailable") File.Delete(Path.Combine(Path.GetDirectoryName(inputs.Runtime)!, "runtime.json"));
        if (mode == "stock-unavailable") File.Delete(Path.Combine(fixture.Stock, "Mech3.exe"));
        if (mode == "pre-cancel") cancellation.Cancel();
        if (mode == "staging") File.WriteAllText(Path.Combine(fixture.Project.Folder, "source", "payload", "pack.json"), "{}");
        try { await exports.ExportAsync(cancellation.Token); throw new Exception("Failed export was accepted: " + mode); }
        catch (Exception error) when (error is IOException or InvalidDataException or OperationCanceledException or TimeoutException)
        {
            if (mode.EndsWith("-cancel")) Require(error is OperationCanceledException, "Cancellation became timeout.");
            if (mode.EndsWith("-deadline")) Require(error is TimeoutException, "Deadline became cancellation.");
            if (mode is "build" or "check") Require(error.Message.Contains("protected: failure"), "Failure message lost.");
        }
        finally { if (archiveLink is not null) Directory.Delete(archiveLink, recursive: false); }
        Require(exports.CheckedExport is null, "A failed export retained install-ready success: " + mode);
        Require(File.ReadAllBytes(successful.Archive).SequenceEqual(successfulBytes), "Retry changed earlier archive bytes.");
        var beforeStaging = mode is "inputs" or "runtime-unavailable" or "stock-unavailable" or "pre-cancel";
        Require(calls.Count == (beforeStaging || mode == "staging" ? 0 : mode.StartsWith("check") || mode == "tamper" ? 2 : 1),
            "A failed step did not stop the chain: " + mode);
        var expectedRuns = beforeStaging ? 2 : 3; // Includes the pre-existing pack-previous fixture.
        Require(Directory.GetDirectories(Path.Combine(fixture.Project.Folder, "build"), "pack-*").Length == expectedRuns,
            "Failed export runs were pruned or created before input admission.");
        if (mode == "stock-unavailable") File.WriteAllBytes(Path.Combine(fixture.Stock, "Mech3.exe"), stockBefore);
        Require(File.ReadAllBytes(Path.Combine(inputs.Data, "settings.json")).SequenceEqual(settingsBefore)
            && File.ReadAllBytes(Path.Combine(fixture.Stock, "Mech3.exe")).SequenceEqual(stockBefore),
            "Export modified launcher settings or stock bytes.");
        if (mode != "staging")
        {
            // Compare the authored files and documents; pack runs are intentionally retained.
            foreach (var entry in before.Where(entry => !entry.Key.StartsWith("build")))
            {
                var path = Path.Combine(fixture.Project.Folder, entry.Key);
                Require((Directory.Exists(path) ? "directory" : Sha256Hex(File.ReadAllBytes(path))) == entry.Value,
                    "Export changed authored bytes: " + entry.Key);
            }
        }
    }
}

ExportRun StudioCheckedArchive(string directory, string id = "studio-authored")
{
    Directory.CreateDirectory(directory);
    var archive = Path.Combine(directory, id + ".mw3pack");
    // CI builds into a temp folder outside the checkout, so the app folder may not sit under
    // the repository. The checks run from the repository root, so find it from there.
    var layout = ModStudioLayout.Discover(Directory.GetCurrentDirectory(), () => Environment.ProcessPath);
    var fixture = Path.Combine(layout.InstallRoot, "tests", "fixtures", "packs", "valid", "gameplay-and-visuals");
    ZipFile.CreateFromDirectory(fixture, archive);
    using (var zip = ZipFile.Open(archive, ZipArchiveMode.Update))
    {
        var original = zip.GetEntry("pack.json")!;
        JsonObject manifest;
        using (var reader = new StreamReader(original.Open()))
            manifest = JsonNode.Parse(reader.ReadToEnd())!.AsObject();
        original.Delete();
        manifest["id"] = id;
        manifest["name"] = "Authored Studio fixture";
        using var writer = new StreamWriter(zip.CreateEntry("pack.json").Open());
        writer.Write(manifest.ToJsonString());
    }
    return new ExportRun(directory, archive, PackExports.HashArchive(archive));
}

BridgeClient StudioChecker(Action<IReadOnlyList<string>, CancellationToken>? inspect = null) =>
    new("studio-bridge.py", (arguments, timeout, token) =>
    {
        Require(arguments.Take(4).SequenceEqual(new[] { "-I", "-B", "studio-bridge.py", "check-pack" })
            && timeout == BridgeClient.CheckTimeout, "Install admission did not rerun isolated checking.");
        inspect?.Invoke(arguments, token);
        return Task.FromResult(new JsonObject
        {
            ["ok"] = true, ["pack"] = ArgValue(arguments, "--pack"), ["message"] = "checked authored fixture"
        });
    });

async Task InstallAdmissionRefusals()
{
    foreach (var refusal in new[] { "missing-settings", "runtime", "stock", "library", "data-inside-stock",
        "stock-inside-data", "mods-inside-stock", "stock-inside-mods", "data-link", "mods-link", "modular",
        "running", "tamper-before", "tamper-during", "check-failure", "check-cancel", "pre-cancel" })
    {
        var fixture = LauncherInputFixture("admission-" + refusal);
        var settings = LauncherSettingsSnapshot.Load(fixture.Data);
        var data = fixture.Data;
        var stock = fixture.Stock;
        var export = StudioCheckedArchive(Folder("admission-export-" + refusal));
        string? link = null;
        if (refusal == "library") settings.PackFolder = Path.Combine(root, "missing-library");
        if (refusal == "data-inside-stock") data = Path.Combine(stock, "studio-data");
        if (refusal == "stock-inside-data") data = Path.GetDirectoryName(stock)!;
        if (refusal == "mods-inside-stock") settings.PackFolder = stock;
        if (refusal == "stock-inside-mods")
        {
            settings.PackFolder = Folder("admission-parent-library");
            var destination = Path.Combine(settings.PackFolder, "mods", "stock");
            Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
            Directory.Move(stock, destination);
            stock = destination;
            settings.GamePath = Path.Combine(stock, "Mech3.exe");
        }
        if (refusal == "data-link")
        {
            data = Path.Combine(root, "admission-linked-data");
            Require(TryCreateDirLink(data, fixture.Data, out var reason), "Data junction unavailable: " + reason);
            link = data;
        }
        if (refusal == "mods-link")
        {
            settings.PackFolder = Folder("admission-linked-library");
            link = Path.Combine(settings.PackFolder, "mods");
            Require(TryCreateDirLink(link, Folder("admission-mods-target"), out var reason), "Mods junction unavailable: " + reason);
        }
        if (refusal == "modular") settings.ModularContentProfile = "authored-modular-profile";
        if (refusal == "tamper-before") File.AppendAllText(export.Archive, "tampered");
        if (refusal == "missing-settings") File.Delete(Path.Combine(fixture.Data, "settings.json"));
        if (refusal == "runtime") File.Delete(Path.Combine(Path.GetDirectoryName(fixture.Runtime)!, "runtime.json"));
        if (refusal == "stock") File.Delete(Path.Combine(stock, "Mech3.exe"));
        var settingsPath = Path.Combine(fixture.Data, "settings.json");
        var settingsBytes = File.Exists(settingsPath) ? File.ReadAllBytes(settingsPath) : null;
        var stockPath = Path.Combine(stock, "Mech3.exe");
        var stockBytes = File.Exists(stockPath) ? File.ReadAllBytes(stockPath) : null;
        // Top-level inventories catch mods, coordination, sessions and profile roots without
        // traversing any deliberately linked folder in these fixtures.
        var watched = new[] { data, settings.PackFolder }.Where(path => !string.IsNullOrWhiteSpace(path)
            && Directory.Exists(path)).Distinct(StringComparer.OrdinalIgnoreCase).ToArray();
        var before = watched.ToDictionary(path => path,
            path => Directory.GetFileSystemEntries(path).Order(StringComparer.Ordinal).ToArray());
        int factories = 0;
        int checkerCalls = 0;
        using var cancellation = new CancellationTokenSource();
        if (refusal == "pre-cancel") cancellation.Cancel();
        var checker = StudioChecker((_, _) =>
        {
            checkerCalls++;
            if (refusal == "tamper-during") File.AppendAllText(export.Archive, "changed while checking");
            if (refusal == "check-failure") throw new BridgeException("checker", "protected: checker refused");
            if (refusal == "check-cancel") cancellation.Cancel();
        });
        var service = new InstallAndTest(fixture.Layout, data, checker,
            loadInputs: () => refusal == "missing-settings"
                ? LauncherSettingsSnapshot.Resolve(fixture.Layout, fixture.Data)
                : LauncherSettingsSnapshot.Resolve(settings, fixture.Layout, fixture.Data),
            runningGames: () => refusal == "running" ? new[] { 701, 702 } : Array.Empty<int>(),
            createInstaller: (_, _) => { factories++; throw new Exception("Refused admission constructed an installer."); });
        try
        {
            await service.InstallAsync(export, cancellation: cancellation.Token);
            throw new Exception("Unsafe install admission succeeded: " + refusal);
        }
        catch (Exception error) when (error is IOException or InvalidDataException
            or InvalidOperationException or OperationCanceledException)
        {
            if (refusal == "modular") Require(error.Message == NativeGameRunner.ModularExtraArgumentsRefusal,
                "Studio did not preserve the runner's exact modular profile refusal.");
            if (refusal == "running") Require(error is GameAlreadyRunningException
                && error.Message == new GameAlreadyRunningException(new[] { 701, 702 }).Message,
                "Studio did not preserve the exact running-game refusal.");
        }
        finally { if (link is not null) Directory.Delete(link, recursive: false); }
        Require(factories == 0, "Refusal created pack storage: " + refusal);
        Require(checkerCalls == (refusal is "tamper-during" or "check-failure" or "check-cancel" ? 1 : 0),
            "A refused guard did not stop before subsequent checking: " + refusal);
        foreach (var path in watched)
        {
            var expected = before[path].Where(entry => entry != link).ToArray();
            if (path == link) continue;
            Require(Directory.GetFileSystemEntries(path).Order(StringComparer.Ordinal).SequenceEqual(expected),
                "Install refusal created storage, a probe or a lock: " + refusal);
        }
        Require(settingsBytes is null || File.ReadAllBytes(settingsPath).SequenceEqual(settingsBytes), "Refusal rewrote settings.");
        Require(stockBytes is null || File.ReadAllBytes(stockPath).SequenceEqual(stockBytes), "Refusal changed stock bytes.");
    }
}

async Task RealStudioInstallation()
{
    foreach (var custom in new[] { false, true })
    {
        var fixture = LauncherInputFixture("real-install-" + custom);
        var settingsPath = Path.Combine(fixture.Data, "settings.json");
        var settings = JsonNode.Parse(File.ReadAllText(settingsPath))!.AsObject();
        var library = custom ? Folder("real-install-library") : fixture.Data;
        settings["PackFolder"] = custom ? library : "";
        settings["ActivePacks"] = new JsonArray("studio-authored", "studio-authored", "", null, "   ");
        File.WriteAllText(settingsPath, settings.ToJsonString());
        var settingsBefore = File.ReadAllBytes(settingsPath);
        var stockBefore = File.ReadAllBytes(Path.Combine(fixture.Stock, "Mech3.exe"));
        var export = StudioCheckedArchive(Folder("real-install-export-" + custom));
        byte[] authoredMesh;
        using (var zip = ZipFile.OpenRead(export.Archive))
        using (var stream = zip.GetEntry("visuals/thor_close.bwmesh")!.Open())
        using (var bytes = new MemoryStream())
        {
            stream.CopyTo(bytes);
            authoredMesh = bytes.ToArray();
        }
        var progress = new StudioProgress();
        var process = new StudioProcess();
        var completion = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
        var checker = StudioChecker((arguments, _) => Require(ArgValue(arguments, "--runtime") == fixture.Runtime
            && ArgValue(arguments, "--install") == fixture.Stock, "Install checker lost current runtime or normalized stock."));
        var service = new InstallAndTest(fixture.Layout, fixture.Data, checker,
            runningGames: () => Array.Empty<int>(),
            // The owner may be playing MW3. Suppress only this test fixture's global
            // game-presence probe; the real PackManager transaction still handles authored bytes.
            createInstaller: (data, resolvedLibrary) => new StudioRealInstaller(new PackManager(data,
                entryTicks: new PackEntryTicks(data, gameIsRunning: () => false), packLibraryRoot: resolvedLibrary)),
            launch: (saved, directories, _, arguments) =>
            {
                Require(saved.ActivePacks.SequenceEqual(new[] { "studio-authored" }), "Snapshot retained duplicate or blank IDs.");
                Require(arguments.SequenceEqual(new[] { "--open-ia" }), "Studio did not request Instant Action.");
                Require(directories.SequenceEqual(new[] { Path.Combine(library, "mods", "studio-authored") }),
                    "Session launch did not use the installed pack from the resolved library.");
                return new StudioLaunch(process, completion.Task);
            });
        var result = await service.InstallAsync(export, progress);
        Require(result.Launched && result.InstalledPack.DirectoryPath == Path.Combine(library, "mods", "studio-authored")
            && result.InstalledPack.SchemaVersion == 3
            && File.ReadAllBytes(Path.Combine(result.InstalledPack.DirectoryPath, "visuals", "thor_close.bwmesh")).SequenceEqual(authoredMesh),
            "Production PackManager did not install the authored pack in the resolved library.");
        Require(progress.Values.Any(value => value.IsComplete), "Real installation did not report completed progress.");
        Require(result.Message.Contains(result.InstalledPack.DirectoryPath)
            && result.Message.Contains("Refresh or restart"), "Install result omitted location or launcher refresh advice.");
        Require(process.DisposeCount == 0, "A live observed process was disposed immediately after launch.");
        completion.SetResult(0);
        await result.SessionObservation!;
        Require(process.DisposeCount == 1, "Real installation launch process was not disposed exactly once.");
        Require(File.ReadAllBytes(settingsPath).SequenceEqual(settingsBefore)
            && File.ReadAllBytes(Path.Combine(fixture.Stock, "Mech3.exe")).SequenceEqual(stockBefore),
            "Real installation changed saved pack order/settings or stock bytes.");
        if (custom) Require(!Directory.Exists(Path.Combine(fixture.Data, "mods")), "Custom library install fell back to data mods.");
    }
}

async Task InstallTransactionContract()
{
    foreach (var mode in new[] { "success", "cancel-during-install", "install-failure", "launch-failure", "running-race", "cancel-before-launch" })
    {
        var fixture = LauncherInputFixture("transaction-" + mode);
        var settings = LauncherSettingsSnapshot.Load(fixture.Data);
        settings.ActivePacks = new List<string> { "first", null!, "", "first", "new", "last", "new", "   " };
        var savedOrder = settings.ActivePacks.ToArray();
        var export = StudioCheckedArchive(Folder("transaction-export-" + mode));
        var installed = new PackManifest { Id = "new", DirectoryPath = Path.Combine(fixture.Data, "mods", "new") };
        typeof(PackManifest).GetProperty(nameof(PackManifest.DefaultTickWarnings))!.SetValue(installed,
            new[] { new PackEntryWarning("authored-entry", "default tick warning") });
        var events = new List<string>();
        var logs = new List<string>();
        var transaction = new TaskCompletionSource<PackManifest>(TaskCreationOptions.RunContinuationsAsynchronously);
        var process = new StudioProcess();
        int runningChecks = 0;
        using var cancellation = new CancellationTokenSource();
        var installer = new StudioInstaller
        {
            Directories = new[] { Path.Combine(fixture.Data, "mods", "first"), installed.DirectoryPath,
                Path.Combine(fixture.Data, "mods", "last"), installed.DirectoryPath.ToUpperInvariant() },
            RefreshAction = ids =>
            {
                events.Add("refresh");
                Expect<IOException>(() =>
                {
                    using var writer = File.Open(export.Archive, FileMode.Open, FileAccess.Write, FileShare.ReadWrite);
                });
                Require(ids.SequenceEqual(new[] { "first", "new", "last" }), "Refresh lost first-occurrence pack order.");
                ids.Add("installer-local-edit");
            },
            InstallAction = (_, _) => { events.Add("install"); return transaction.Task; }
        };
        var service = new InstallAndTest(fixture.Layout, fixture.Data, StudioChecker((_, _) => events.Add("check")),
            loadInputs: () => LauncherSettingsSnapshot.Resolve(settings, fixture.Layout, fixture.Data),
            runningGames: () =>
            {
                runningChecks++;
                if (runningChecks == 2 && mode == "cancel-before-launch") cancellation.Cancel();
                return runningChecks == 2 && mode == "running-race" ? new[] { 909 } : Array.Empty<int>();
            },
            createInstaller: (data, library) =>
            {
                events.Add("factory");
                Require(data == fixture.Data && library == fixture.Data, "Factory confused application and data/library roots.");
                return installer;
            },
            launch: (_, directories, _, arguments) =>
            {
                events.Add("launch");
                if (mode == "launch-failure") throw new IOException("protected launch failure");
                Require(arguments.SequenceEqual(new[] { "--open-ia" })
                    && directories.SequenceEqual(new[] { installer.Directories[0], installer.Directories[2], installed.DirectoryPath }),
                    "Session-local pack list did not append the new pack exactly once in order.");
                return new StudioLaunch(process, Task.FromResult(0));
            });
        var pending = service.InstallAsync(export, log: logs.Add, cancellation: cancellation.Token);
        Require(events.SequenceEqual(new[] { "check", "factory", "refresh", "install" }) && !pending.IsCompleted,
            "Install did not await its non-cancellable transaction after admission.");
        if (mode == "cancel-during-install")
        {
            cancellation.Cancel();
            Require(!pending.IsCompleted, "Cancellation abandoned the installation transaction.");
        }
        if (mode == "install-failure")
        {
            transaction.SetException(new IOException("protected install failure"));
            await ExpectAsync<IOException>(() => pending);
            Require(!events.Contains("launch"), "Failed installation launched the game.");
            process.Dispose();
            continue;
        }
        transaction.SetResult(installed);
        var result = await pending;
        Require(result.InstalledPack == installed && result.Warnings.Single().Reason == "default tick warning"
            && logs.Any(line => line.Contains("default tick warning")), "Install warnings were not surfaced.");
        Require(settings.ActivePacks.SequenceEqual(savedOrder), "Install reordered or rewrote the snapshot's active pack list.");
        if (mode is "cancel-during-install" or "cancel-before-launch")
        {
            Require(result.Cancelled && !result.Launched && !events.Contains("launch")
                && result.Message.Contains("Installation completed"), "Deferred cancellation lost installed success or launched.");
            process.Dispose();
        }
        else if (mode is "launch-failure" or "running-race")
        {
            var expected = mode == "launch-failure" ? "protected launch failure"
                : new GameAlreadyRunningException(new[] { 909 }).Message;
            Require(!result.Launched && result.LaunchFailure == expected
                && result.Message.Contains("Pack installed; launch failed"), "Partial launch failure lost installed result or exact error.");
            process.Dispose();
        }
        else
        {
            Require(result.Launched && !result.Cancelled && result.LaunchFailure is null, "Successful installation did not launch.");
            await result.SessionObservation!;
            Require(process.DisposeCount == 1, "Completed session was not disposed exactly once.");
        }
    }
}

async Task StudioSessionObservation()
{
    foreach (var mode in new[] { "delayed", "faulted", "fallback", "fallback-faulted", "closed-log" })
    {
        var fixture = LauncherInputFixture("observation-" + mode);
        var export = StudioCheckedArchive(Folder("observation-export-" + mode));
        var installed = new PackManifest { Id = "observed", DirectoryPath = Path.Combine(fixture.Data, "mods", "observed") };
        var process = new StudioProcess();
        var completion = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
        var fallback = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
        int fallbackCalls = 0;
        var logs = new List<string>();
        using var cancellation = new CancellationTokenSource();
        var service = new InstallAndTest(fixture.Layout, fixture.Data, StudioChecker(),
            runningGames: () => Array.Empty<int>(),
            createInstaller: (_, _) => new StudioInstaller { InstallAction = (_, _) => Task.FromResult(installed) },
            launch: (_, _, _, _) => new StudioLaunch(process, mode.StartsWith("fallback") ? null : completion.Task),
            waitForCompletion: observed =>
            {
                Require(ReferenceEquals(observed, process), "Fallback waited for another process.");
                fallbackCalls++;
                return fallback.Task;
            });
        Action<string> log = mode == "closed-log" ? _ => throw new ObjectDisposedException("closed window") : logs.Add;
        var result = await service.InstallAsync(export, log: log, cancellation: cancellation.Token);
        cancellation.Cancel();
        Require(result.Launched && !result.SessionObservation!.IsCompleted && process.DisposeCount == 0,
            "UI cancellation stopped observation or disposed a running process.");
        if (mode.StartsWith("fallback"))
        {
            Require(fallbackCalls == 1, "Missing session task did not use the launcher process-wait fallback exactly once.");
            if (mode == "fallback-faulted") fallback.SetException(new IOException("protected fallback fault"));
            else fallback.SetResult(0);
        }
        else
        {
            Require(fallbackCalls == 0, "Captured session completion incorrectly used process fallback.");
            if (mode is "faulted" or "closed-log") completion.SetException(new IOException("protected session fault"));
            else completion.SetResult(0);
        }
        await result.SessionObservation!;
        Require(process.DisposeCount == 1, "Session observation did not dispose the returned Process exactly once.");
        if (mode.Contains("faulted")) Require(logs.Any(line => line.Contains("Could not read game exit status")),
            "Faulted observation was not caught and logged.");
    }
}

bool TryCreateDirLink(string linkPath, string targetPath, out string? reason)
{
    if (NativeJunctions.TryCreateDirectoryJunction(linkPath, targetPath, out reason))
        return true;
    try
    {
        Directory.CreateSymbolicLink(linkPath, Path.GetFullPath(targetPath));
        reason = null;
        return true;
    }
    catch (Exception error)
    {
        reason = $"{reason}; symlink fallback: {error.Message}";
        return false;
    }
}

static string? ArgValue(IReadOnlyList<string> arguments, string flag)
{
    for (int index = 0; index < arguments.Count - 1; index++)
    {
        if (arguments[index] == flag) return arguments[index + 1];
    }
    return null;
}

static string Sha256Hex(byte[] bytes) =>
    Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

static JsonObject MakeRunRecord(string timestamp, string directory, string model, string hash) =>
    new()
    {
        ["timestamp"] = timestamp,
        ["directory"] = directory,
        ["model"] = model,
        ["project_hash"] = hash
    };

static void WriteValidConversionOutput(string outputDirectory, string model, string salt)
{
    Directory.CreateDirectory(outputDirectory);
    var lods = new JsonArray();
    for (int lod = 0; lod <= 1; lod++)
    {
        var meshName = $"{model}-lod{lod}.bwmesh";
        var texName = $"{model}-lod{lod}.bwtex";
        var meshBytes = Encoding.UTF8.GetBytes($"mesh:{model}:{lod}:{salt}");
        var texBytes = Encoding.UTF8.GetBytes($"tex:{model}:{lod}:{salt}");
        File.WriteAllBytes(Path.Combine(outputDirectory, meshName), meshBytes);
        File.WriteAllBytes(Path.Combine(outputDirectory, texName), texBytes);
        lods.Add(new JsonObject
        {
            ["lod"] = lod,
            ["bwmesh"] = new JsonObject
            {
                ["path"] = meshName,
                ["sha256"] = Sha256Hex(meshBytes),
                ["bytes"] = meshBytes.LongLength
            },
            ["bwtex"] = new JsonObject
            {
                ["path"] = texName,
                ["sha256"] = Sha256Hex(texBytes),
                ["bytes"] = texBytes.LongLength
            },
            ["warnings"] = new JsonArray()
        });
    }

    var report = new JsonObject
    {
        ["version"] = 1,
        ["model"] = model,
        ["motion_donor"] = "orion",
        ["target_height"] = 12.5,
        ["lods"] = lods,
        ["warnings"] = new JsonArray()
    };
    File.WriteAllText(Path.Combine(outputDirectory, "report.json"), report.ToJsonString());
}

static void Require(bool condition, string message)
{
    if (!condition) throw new Exception(message);
}

static void Expect<T>(Action action) where T : Exception
{
    try { action(); }
    catch (T) { return; }
    throw new Exception($"Expected {typeof(T).Name}.");
}

static async Task ExpectAsync<T>(Func<Task> action) where T : Exception
{
    try { await action(); }
    catch (T) { return; }
    throw new Exception($"Expected {typeof(T).Name}.");
}

internal static class NativeJunctions
{
    private const uint GenericWrite = 0x40000000;
    private const uint FileShareAll = 0x00000007;
    private const uint OpenExisting = 3;
    private const uint FileFlagBackupSemantics = 0x02000000;
    private const uint FileFlagOpenReparsePoint = 0x00200000;
    private const uint FsctlSetReparsePoint = 0x000900A4;
    private const uint IoReparseTagMountPoint = 0xA0000003;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFileW(
        string fileName,
        uint desiredAccess,
        uint shareMode,
        IntPtr securityAttributes,
        uint creationDisposition,
        uint flagsAndAttributes,
        IntPtr templateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool DeviceIoControl(
        SafeFileHandle device,
        uint ioControlCode,
        byte[] inBuffer,
        int inBufferSize,
        IntPtr outBuffer,
        int outBufferSize,
        out int bytesReturned,
        IntPtr overlapped);

    public static bool TryCreateDirectoryJunction(
        string junctionPath, string targetPath, out string? unavailableReason)
    {
        unavailableReason = null;
        if (!OperatingSystem.IsWindows())
        {
            try
            {
                Directory.CreateSymbolicLink(junctionPath, Path.GetFullPath(targetPath));
                return true;
            }
            catch (Exception error)
            {
                unavailableReason = error.Message;
                return false;
            }
        }

        Directory.CreateDirectory(junctionPath);
        try
        {
            using var handle = CreateFileW(
                junctionPath,
                GenericWrite,
                FileShareAll,
                IntPtr.Zero,
                OpenExisting,
                FileFlagBackupSemantics | FileFlagOpenReparsePoint,
                IntPtr.Zero);
            if (handle.IsInvalid)
            {
                int win32Error = Marshal.GetLastWin32Error();
                Directory.Delete(junctionPath, recursive: false);
                unavailableReason = $"CreateFileW failed with Win32 error {win32Error}.";
                return false;
            }

            var fullTarget = Path.GetFullPath(targetPath);
            var substituteName = @"\??\" + fullTarget;
            var subBytes = Encoding.Unicode.GetBytes(substituteName);
            var printBytes = Encoding.Unicode.GetBytes(fullTarget);
            int reparseDataLength = 8 + subBytes.Length + 2 + printBytes.Length + 2;
            var buffer = new byte[8 + reparseDataLength];

            BitConverter.GetBytes(IoReparseTagMountPoint).CopyTo(buffer, 0);
            BitConverter.GetBytes((ushort)reparseDataLength).CopyTo(buffer, 4);
            BitConverter.GetBytes((ushort)0).CopyTo(buffer, 6);
            BitConverter.GetBytes((ushort)0).CopyTo(buffer, 8);
            BitConverter.GetBytes((ushort)subBytes.Length).CopyTo(buffer, 10);
            BitConverter.GetBytes((ushort)(subBytes.Length + 2)).CopyTo(buffer, 12);
            BitConverter.GetBytes((ushort)printBytes.Length).CopyTo(buffer, 14);
            Buffer.BlockCopy(subBytes, 0, buffer, 16, subBytes.Length);
            Buffer.BlockCopy(printBytes, 0, buffer, 16 + subBytes.Length + 2, printBytes.Length);

            if (!DeviceIoControl(
                    handle,
                    FsctlSetReparsePoint,
                    buffer,
                    buffer.Length,
                    IntPtr.Zero,
                    0,
                    out _,
                    IntPtr.Zero))
            {
                int win32Error = Marshal.GetLastWin32Error();
                handle.Dispose();
                Directory.Delete(junctionPath, recursive: false);
                unavailableReason = $"DeviceIoControl failed with Win32 error {win32Error}.";
                return false;
            }

            return true;
        }
        catch (Exception error)
        {
            if (Directory.Exists(junctionPath))
                Directory.Delete(junctionPath, recursive: false);
            unavailableReason = error.Message;
            return false;
        }
    }
}


internal sealed class StudioInstaller : IStudioPackInstaller
{
    public IReadOnlyList<string> Directories { get; set; } = Array.Empty<string>();
    public Action<List<string>> RefreshAction { get; set; } = _ => { };
    public Func<string, IProgress<PackInstallProgress>?, Task<PackManifest>> InstallAction { get; set; } =
        (_, _) => throw new Exception("Unexpected installation.");
    public void Refresh(List<string> activePacks) => RefreshAction(activePacks);
    public IReadOnlyList<string> ActiveDirectories => Directories;
    public Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress) => InstallAction(archive, progress);
}

internal sealed class StudioProcess : Process
{
    public int DisposeCount { get; private set; }
    protected override void Dispose(bool disposing)
    {
        if (disposing) DisposeCount++;
        base.Dispose(disposing);
    }
}

internal sealed class StudioProgress : IProgress<PackInstallProgress>
{
    public List<PackInstallProgress> Values { get; } = new();
    public void Report(PackInstallProgress value) => Values.Add(value);
}

internal sealed class StudioRealInstaller(PackManager manager) : IStudioPackInstaller
{
    public void Refresh(List<string> activePacks) => manager.RefreshPacks(activePacks);
    public IReadOnlyList<string> ActiveDirectories => manager.GetActivePackDirectories();
    public Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress) =>
        manager.InstallPackAsync(archive, progress);
}
