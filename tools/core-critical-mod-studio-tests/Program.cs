using System.IO;
using System.Reflection;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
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

var root = Path.Combine(Path.GetTempPath(), "ModStudioChecks-" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(root);
int passed = 0;
try
{
    Check("project byte preservation, field edit and external-edit protection", ProjectRoundTrip);
    Check("new project template and non-empty folder refusal", NewProject);
    Check("GLB import drops Blender-only LOD selectors", BlenderSelectors);
    Check("error context object name extraction", ErrorContextNames);
    Check("malformed studio.json falls back to the default view", StudioViewFallback);
    Check("per-machine settings round trip and validation", PerMachineSettings);
    Check("legacy blender key in studio.json stays untouched", LegacyBlenderKey);
    Check("blend import preflight before the bridge", BlendPreflight);
    Check("cancellation versus bridge deadline status", CancellationStatus);
    Check("installed and source tool layouts", LayoutModes);
    Check("normalized scene and version, size and vertex limits", SceneLimits);
    await CheckAsync("bridge arguments, response validation and structured errors", BridgeContract);
    await CheckAsync("content process error and optional deadline", ContentProcess);
    Console.WriteLine($"Mod Studio checks: {passed} passed.");
    return 0;
}
catch (Exception error)
{
    Console.Error.WriteLine(error);
    return 1;
}
finally
{
    Directory.Delete(root, recursive: true);
}

void Check(string name, Action action)
{
    action();
    passed++;
    Console.WriteLine($"PASS {name}");
}

async Task CheckAsync(string name, Func<Task> action)
{
    await action();
    passed++;
    Console.WriteLine($"PASS {name}");
}

string Folder(string name)
{
    var path = Path.Combine(root, name);
    Directory.CreateDirectory(path);
    return path;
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

void ErrorContextNames()
{
    // The converter reports per-object errors in three context forms; only the object
    // name may remain so the matching list row is selected.
    Require(ErrorContext.ObjectName("LOD 1, object Torso, material Paint") == "Torso",
        "The trailing ', material ...' part was not stripped.");
    Require(ErrorContext.ObjectName("LOD 0, object Gun") == "Gun",
        "The 'LOD n, object X' form was not extracted.");
    Require(ErrorContext.ObjectName("Torso") == "Torso",
        "A bare object name was changed.");
    Require(ErrorContext.ObjectName("LOD 0") == "LOD 0",
        "A context without an object must stay unchanged.");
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
        "-I", "bridge path.py", "inspect-source", "--project", projectPath,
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
    await ExpectAsync<OperationCanceledException>(() => transport.RunAsync(
        ["--fake-bridge-delay"], timeout: TimeSpan.FromMilliseconds(500)));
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
