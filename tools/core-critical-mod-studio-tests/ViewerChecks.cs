using System.IO;
using System.Numerics;
using System.Reflection;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Viewer;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;

// These checks lay out the real viewer without calling Start, so they need no graphics device.
internal static class ViewerChecks
{
    private static readonly Size WideView = new(1200, 500);
    private static readonly Size NarrowView = new(300, 900);

    public static void SavedCameras()
    {
        Require(ParseCamera("[1,2,3]", "[0,0,-5]", "[0,1,0]") is { } usable
            && usable.Position.SequenceEqual(new double[] { 1, 2, 3 })
            && usable.Look.SequenceEqual(new double[] { 0, 0, -5 }),
            "A usable saved camera was rejected or changed.");
        var unusable = new Dictionary<string, StudioCamera?>
        {
            ["zero look"] = ParseCamera("[1,2,3]", "[0,0,0]", "[0,1,0]"),
            ["zero up"] = ParseCamera("[1,2,3]", "[0,0,-5]", "[0,0,0]"),
            ["parallel look and up"] = ParseCamera("[1,2,3]", "[0,4,0]", "[0,1,0]"),
            ["opposite look and up"] = ParseCamera("[1,2,3]", "[0,-4,0]", "[0,1,0]"),
            ["position beyond float range"] = ParseCamera("[1e300,2,3]", "[0,0,-5]", "[0,1,0]"),
            ["look beyond float range"] = ParseCamera("[1,2,3]", "[0,0,-1e300]", "[0,1,0]")
        };
        foreach (var (problem, camera) in unusable)
            Require(camera is null, $"A saved camera with {problem} was accepted.");
    }

    public static Task CheckFraming(Application application)
    {
        var zUp = new ViewBasis(new Vector3D(0, 0, 1), new Vector3D(0, 1, 0));
        foreach (var basis in new[] { ViewBasis.YUp, zUp })
        {
            foreach (var size in new[] { WideView, NarrowView })
            {
                CheckFit(basis, size, "tall", new Vector3(-1, 0, -1), new Vector3(1, 30, 1));
                CheckFit(basis, size, "wide", new Vector3(-30, 0, -1), new Vector3(30, 2, 1));
                CheckFit(basis, size, "offset", new Vector3(200, -90, 60), new Vector3(204, -80, 63));
                CheckFit(basis, size, "flat", new Vector3(-4, 0, -4), new Vector3(4, 0, 4));
            }
        }
        CheckUnusableScenes();
        CheckViewIsKept();
        CheckUserMovement();
        CheckRepeatedClose();
        CheckInvalidBases();
        return Task.CompletedTask;
    }

    public static async Task CheckProjects(string root)
    {
        const string savedStudio =
            """{"camera":{"position":[3,4,5],"look":[0,0,-7],"up":[0,1,0]}}""";
        var saved = CreateProject(root, "viewer-saved", withSources: true, savedStudio);
        var empty = CreateProject(root, "viewer-empty", withSources: false, studio: null);
        const string secondLodSelected = """{"layout":{"lod":1}}""";
        var twoLods = CreateProject(root, "viewer-lods", withSources: true, secondLodSelected);
        var replacement = CreateProject(root, "viewer-replacement", withSources: false, studio: null);

        // When set, an inspection waits here so that the check can replace its project.
        TaskCompletionSource? release = null;
        var inspectionStarted = NewSignal();
        var bridge = new BridgeClient("bridge.py", async (arguments, _, _) =>
        {
            if (release is not null)
            {
                inspectionStarted.TrySetResult();
                await release.Task;
            }
            return WriteInspection(arguments);
        });

        var window = new CoreCriticalModStudio.MainWindow();
        const BindingFlags privateInstance = BindingFlags.Instance | BindingFlags.NonPublic;
        var type = window.GetType();
        object? Invoke(string name, params object[] arguments) =>
            type.GetMethod(name, privateInstance)!.Invoke(window, arguments);
        void Set(string name, object? value) =>
            type.GetField(name, privateInstance)!.SetValue(window, value);
        bool IsEdited() => (bool)type.GetField("edited", privateInstance)!.GetValue(window)!;
        Task Open(string folder) => (Task)Invoke("UseProject", MechProject.Open(folder))!;
        var view = (StudioViewport)window.FindName("SceneView");
        try
        {
            Set("layout", new ModStudioLayout(root, root, "python.exe", IsInstalled: false));
            Set("createBridge", (Func<ModStudioLayout, BridgeClient>)(_ => bridge));
            Resize((FrameworkElement)window.Content, new Size(1200, 800));
            Require(view.ActualWidth > 0 && view.ActualHeight > 0, "The viewer was not laid out.");

            await Open(saved);
            RequireSavedView(view);

            await Open(empty);
            Require(view.CurrentView is null && view.Camera.Position == new Point3D(20, 12, 20),
                "An empty project kept the previous project's camera.");
            Require(Invoke("SaveCurrentProject") is true, "An empty project could not be saved.");
            Require(ReadSavedCamera(empty) is null, "Saving an empty project stored a placeholder camera.");

            await Open(empty);
            var import = Path.Combine(empty, "import.glb");
            File.WriteAllText(import, "fixture");
            await (Task)Invoke("InspectSource", import, 0, true)!;
            RequireLookingAt(view, new Point3D(1, 6, 0), "The first import was not framed.");
            Require(Invoke("SaveCurrentProject") is true && ReadSavedCamera(empty) is not null,
                "A framed view was not saved.");

            await Open(twoLods);
            RequireLookingAt(view, new Point3D(101, 6, 0), "The selected LOD was not the one framed.");
            Require(!IsEdited() && File.ReadAllText(Path.Combine(twoLods, "studio.json"))
                == secondLodSelected, "Framing marked the project edited or saved it.");
            var framed = view.CurrentView!;
            ((TabControl)window.FindName("LodTabs")).SelectedIndex = 0;
            RequireSameView(view, framed, "Switching LOD moved the camera.");

            await Open(saved);
            RequireSavedView(view);
            Require(Invoke("SaveCurrentProject") is true, "The saved-view project could not be saved.");
            Require(ReadSavedCamera(saved)!.Position.SequenceEqual(new double[] { 3, 4, 5 }),
                "Saving changed the saved view.");

            release = NewSignal();
            var staleInspection = (Task)Invoke("InspectSource",
                Path.Combine(saved, "lod0.glb"), 0, false)!;
            await inspectionStarted.Task;
            await Open(replacement);
            release.SetResult();
            await staleInspection;
            Require(((ListBox)window.FindName("ObjectList")).Items.Count == 0
                && view.CurrentView is null, "A late inspection appeared in the next project.");
        }
        finally
        {
            release?.TrySetResult();
            Set("edited", false);
            Set("busy", false);
            window.Close();
        }
    }

    private static void CheckFit(
        ViewBasis basis, Size size, string shape, Vector3 minimum, Vector3 maximum)
    {
        foreach (bool sizeFirst in new[] { true, false })
        {
            string description = $"{shape} mesh, {size.Width}x{size.Height}, "
                + $"up {basis.Up}, {(sizeFirst ? "size" : "mesh")} first";
            using var view = new StudioViewport(basis);
            view.BeginProject(savedView: null);
            if (sizeFirst) Resize(view, size);
            else view.ShowScene([Box(minimum, maximum)]);
            Require(view.CurrentView is null, $"The view was framed too early: {description}.");
            if (sizeFirst) view.ShowScene([Box(minimum, maximum)]);
            else Resize(view, size);
            Require(view.CurrentView is not null, $"The view was not framed: {description}.");
            Require(Vector3D.DotProduct(view.Camera.UpDirection, basis.Up) > 0,
                $"The framed view is upside down: {description}.");
            RequireCornersInside(view, size, minimum, maximum, description);
        }
    }

    // Uses Helix's own matrices, so it also proves the field of view is passed to CameraFit
    // with the meaning Helix gives it.
    private static void RequireCornersInside(
        StudioViewport view, Size size, Vector3 minimum, Vector3 maximum, string description)
    {
        var projection = view.Camera.CreateViewMatrix()
            * view.Camera.CreateProjectionMatrix(size.Width / size.Height);
        float farthestFromCentre = 0;
        foreach (var corner in Corners(minimum, maximum))
        {
            var clip = Vector4.Transform(new Vector4(corner, 1), projection);
            Require(clip.W > 0 && clip.Z >= 0 && clip.Z <= clip.W,
                $"A corner is outside the clipping planes: {description}.");
            farthestFromCentre = Math.Max(farthestFromCentre,
                Math.Max(Math.Abs(clip.X / clip.W), Math.Abs(clip.Y / clip.W)));
        }
        // 1 is the edge of the view. CameraFit's 1.08 margin puts the outermost corner at 0.926.
        Require(farthestFromCentre is > 0.9f and < 0.95f,
            $"The outermost corner is at {farthestFromCentre}: {description}.");
    }

    private static void CheckUnusableScenes()
    {
        using var view = new StudioViewport();
        view.BeginProject(savedView: null);
        Resize(view, WideView);
        var placeholder = view.Camera.Position;
        var point = new Vector3(5, 5, 5);
        var notANumber = new Vector3(float.NaN);
        var scenes = new Dictionary<string, ViewerMesh[]>
        {
            ["no meshes"] = [],
            ["a single point"] = [Box(point, point)],
            ["no finite points"] = [Box(notANumber, notANumber)],
            ["the largest possible size"] =
                [Box(new Vector3(float.MinValue), new Vector3(float.MaxValue))]
        };
        foreach (var (problem, scene) in scenes)
        {
            view.ShowScene(scene);
            Require(view.CurrentView is null && view.Camera.Position == placeholder,
                $"A scene with {problem} moved the camera.");
        }
        view.ShowScene([Box(Vector3.Zero, Vector3.One)]);
        Require(view.CurrentView is not null, "A valid scene was not framed after unusable ones.");
    }

    private static void CheckViewIsKept()
    {
        using var view = new StudioViewport();
        view.BeginProject(savedView: null);
        Resize(view, WideView);
        var first = Box(Vector3.Zero, Vector3.One);
        view.ShowScene([first]);
        var framed = view.CurrentView!;
        view.SelectItem(first.Item);
        Resize(view, NarrowView);
        view.ShowScene([Box(Vector3.Zero, new Vector3(50))]);
        RequireSameView(view, framed, "Selecting, resizing or loading another LOD moved the camera.");

        var saved = new StudioCamera([3, 4, 5], [0, 0, -7], [0, 1, 0]);
        view.BeginProject(saved);
        view.ShowScene([first]);
        Resize(view, WideView);
        RequireSameView(view, saved, "A saved view was not restored exactly.");
    }

    private static void CheckUserMovement()
    {
        using var view = new StudioViewport();
        view.BeginProject(savedView: null);
        Resize(view, WideView);
        view.Camera.Position = new Point3D(7, 8, 9);
        var chosen = view.CurrentView;
        Require(chosen is not null, "A view the user chose would not be saved.");
        view.ShowScene([Box(Vector3.Zero, Vector3.One)]);
        RequireSameView(view, chosen!, "A late fit replaced the view the user chose.");
    }

    private static void CheckRepeatedClose()
    {
        for (int attempt = 0; attempt < 3; attempt++)
        {
            var view = new StudioViewport();
            view.BeginProject(savedView: null);
            view.ShowScene([Box(Vector3.Zero, Vector3.One)]);
            view.Dispose();
            view.Dispose();
            // Layout and loads can still arrive after closing.
            var closedAt = view.Camera.Position;
            Resize(view, WideView);
            view.ShowScene([Box(Vector3.Zero, Vector3.One)]);
            view.Start();
            Require(view.Camera.Position == closedAt, "A closed viewer still moved its camera.");
        }
    }

    private static void CheckInvalidBases()
    {
        var up = new Vector3D(0, 1, 0);
        foreach (var forward in new[] { new Vector3D(), up, new Vector3D(0, 1, 1) })
        {
            bool refused = false;
            try { _ = new ViewBasis(up, forward); }
            catch (ArgumentException) { refused = true; }
            Require(refused, $"A view basis accepted forward {forward} with up {up}.");
        }
    }

    private static void Resize(FrameworkElement element, Size size)
    {
        element.Measure(size);
        element.Arrange(new Rect(size));
        element.UpdateLayout();
    }

    private static IEnumerable<Vector3> Corners(Vector3 minimum, Vector3 maximum)
    {
        foreach (float x in new[] { minimum.X, maximum.X })
            foreach (float y in new[] { minimum.Y, maximum.Y })
                foreach (float z in new[] { minimum.Z, maximum.Z })
                    yield return new Vector3(x, y, z);
    }

    // Only the corner positions matter here; one triangle keeps the geometry valid.
    private static ViewerMesh Box(Vector3 minimum, Vector3 maximum)
    {
        var geometry = new MeshGeometry3D
        {
            Positions = new(), Normals = new(), Indices = new()
        };
        foreach (var corner in Corners(minimum, maximum))
        {
            geometry.Positions.Add(corner);
            geometry.Normals.Add(Vector3.UnitY);
        }
        for (int index = 0; index < 3; index++) geometry.Indices.Add(index);
        return new ViewerMesh(geometry, new object());
    }

    private static string CreateProject(string root, string name, bool withSources, string? studio)
    {
        var folder = Path.Combine(root, name);
        Directory.CreateDirectory(folder);
        var lods = new JsonArray();
        for (int lod = 0; lod < 2; lod++)
        {
            var entry = new JsonObject { ["parts"] = new JsonObject() };
            if (withSources)
            {
                entry["source"] = $"lod{lod}.glb";
                File.WriteAllText(Path.Combine(folder, $"lod{lod}.glb"), "fixture");
            }
            lods.Add(entry);
        }
        var project = JsonNode.Parse("""
            {"version":1,"model":"hatamoto","motion_donor":"orion","target_height":12.5,
            "donor_height":12.4,"rig":{"bones":[{"name":"Pelvis"}]}}
            """)!;
        project["lods"] = lods;
        File.WriteAllText(Path.Combine(folder, "project.json"), project.ToJsonString());
        if (studio is not null) File.WriteAllText(Path.Combine(folder, "studio.json"), studio);
        return folder;
    }

    // Writes one upright triangle, 2 wide and 12 high. LOD 1 is 100 units to the right of
    // LOD 0, so the camera shows which one was framed.
    private static JsonObject WriteInspection(IReadOnlyList<string> arguments)
    {
        string Argument(string name) => arguments[arguments.ToList().IndexOf(name) + 1];
        int lod = int.Parse(Argument("--lod"));
        var geometry = Argument("--geometry-out");
        int left = lod * 100;
        JsonObject Vertex(int x, int z) => new()
        {
            ["position"] = new JsonArray(x, 0, z),
            ["normal"] = new JsonArray(0, -1, 0),
            ["uv"] = new JsonArray(0, 0)
        };
        var scene = new JsonObject
        {
            ["version"] = 1,
            ["objects"] = new JsonArray(new JsonObject
            {
                ["name"] = "Torso",
                ["material"] = "Paint",
                ["vertices"] = new JsonArray(
                    Vertex(left, 0), Vertex(left + 2, 0), Vertex(left + 1, 12))
            })
        };
        File.WriteAllText(geometry, scene.ToJsonString());
        return new JsonObject
        {
            ["ok"] = true,
            ["lod"] = lod,
            ["geometry"] = geometry,
            ["objects"] = new JsonArray(new JsonObject
            {
                ["name"] = "Torso", ["material"] = "Paint", ["triangles"] = 1
            })
        };
    }

    private static TaskCompletionSource NewSignal() =>
        new(TaskCreationOptions.RunContinuationsAsynchronously);

    private static StudioCamera? ParseCamera(string position, string look, string up)
    {
        var json = $$$"""{"camera":{"position":{{{position}}},"look":{{{look}}},"up":{{{up}}}}}""";
        return StudioViewSettings.Parse(JsonNode.Parse(json)!.AsObject()).Camera;
    }

    private static StudioCamera? ReadSavedCamera(string folder)
    {
        var json = File.ReadAllText(Path.Combine(folder, "studio.json"));
        return StudioViewSettings.Parse(JsonNode.Parse(json)!.AsObject()).Camera;
    }

    private static void RequireSavedView(StudioViewport view) =>
        RequireSameView(view, new StudioCamera([3, 4, 5], [0, 0, -7], [0, 1, 0]),
            "Opening a project changed its saved view.");

    private static void RequireSameView(StudioViewport view, StudioCamera expected, string message)
    {
        var actual = view.CurrentView;
        Require(actual is not null && actual.Position.SequenceEqual(expected.Position)
            && actual.Look.SequenceEqual(expected.Look) && actual.Up.SequenceEqual(expected.Up),
            message);
    }

    // A fitted camera's look vector ends at the centre of the mesh bounds.
    private static void RequireLookingAt(StudioViewport view, Point3D centre, string message)
    {
        var target = view.Camera.Position + view.Camera.LookDirection;
        Require(view.CurrentView is not null && (target - centre).Length < 0.001, message);
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }
}
