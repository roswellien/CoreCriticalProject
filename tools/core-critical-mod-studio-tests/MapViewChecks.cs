using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using CoreCriticalModStudio.Viewer;

/// <summary>Checks the prepared map data, the map commands and the map view's calculations.</summary>
internal static class MapViewChecks
{
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new InvalidOperationException(message);
    }

    private static void Expect<T>(Action action, string expectedText) where T : Exception
    {
        try { action(); }
        catch (T error)
        {
            Require(error.Message.Contains(expectedText, StringComparison.OrdinalIgnoreCase),
                $"Expected '{expectedText}' in: {error.Message}");
            return;
        }
        throw new InvalidOperationException($"Expected {typeof(T).Name}: {expectedText}");
    }

    private static bool Near(double actual, double expected, double tolerance = 0.01) =>
        Math.Abs(actual - expected) <= tolerance;

    // Two triangles make a 100 m square that rises from 0 m in the west to 50 m in the east.
    private static JsonObject SlopeDocument() => JsonNode.Parse("""
        {
          "vertices": [[0, 0, 0], [100, 50, 0], [100, 50, 100], [0, 0, 100]],
          "faces": [[0, 1, 2], [0, 2, 3]],
          "face_textures": ["grass", null],
          "face_uvs": [[[0, 0], [1, 0], [1, 1]], null],
          "vertex_places": [[0, 0], [100, 0], [100, 100], [0.0312, 100]],
          "locked_vertices": [3],
          "area": {"min_x": 0, "max_x": 100, "min_z": 0, "max_z": 100}
        }
        """)!.AsObject();

    internal static MapData SlopeData(string folder) =>
        MapData.Read(WritePreview(folder, SlopeDocument()));

    // The scenery document of the prepared cache, empty unless the check gives one.
    internal const string EmptyScenery = """{"vertices": [], "faces": [], "parts": []}""";

    /// <summary>The viewer loads a texture again for each new scene or graphics device.</summary>
    public static void RunTextures()
    {
        byte[] image = [1, 2, 3];
        var texture = ImageTexture.Create(image);
        for (int turn = 1; turn <= 2; turn++)
        {
            var info = texture.Load();
            var copy = new MemoryStream();
            info.Texture.CopyTo(copy);
            texture.Complete(info, true);
            Require(copy.ToArray().SequenceEqual(image), $"Load {turn} of a texture has no image.");
        }
    }

    private static void WritePng(string path)
    {
        var pixels = BitmapSource.Create(
            2, 2, 96, 96, PixelFormats.Bgr24, null, new byte[16], stride: 8);
        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(pixels));
        using var stream = File.Create(path);
        encoder.Save(stream);
    }

    internal static MapPreviewFiles WritePreview(
        string folder, JsonObject terrain, string? scenery = null)
    {
        Directory.CreateDirectory(Path.Combine(folder, "textures"));
        Directory.CreateDirectory(Path.Combine(folder, "recon"));
        File.WriteAllText(Path.Combine(folder, "terrain.json"), terrain.ToJsonString());
        File.WriteAllText(Path.Combine(folder, "objects.json"),
            """{"bunker": {"vertices": [[0,0,0],[4,0,0],[0,3,0]], "faces": [[0,1,2]]}}""");
        File.WriteAllText(Path.Combine(folder, "scenery.json"), scenery ?? EmptyScenery);
        WritePng(Path.Combine(folder, "textures", "grass.png"));
        WritePng(Path.Combine(folder, "recon", "recon.png"));
        File.WriteAllText(Path.Combine(folder, "recon", "calibration.json"),
            """{"name": "c1", "bitmap": "map.bmp", "mpp": -4, "offset": [10, 0, 20]}""");
        return new MapPreviewFiles("c1", Path.Combine(folder, "terrain.json"),
            Path.Combine(folder, "objects.json"), Path.Combine(folder, "scenery.json"),
            Path.Combine(folder, "textures"), [], Path.Combine(folder, "recon"));
    }

    public static void RunData(string root)
    {
        var data = MapData.Read(WritePreview(Path.Combine(root, "good"), SlopeDocument()));
        Require(data.Terrain.Mesh.Triangles.SequenceEqual([0, 1, 2, 0, 2, 3])
            && data.Terrain.Mesh.Vertices[1] == new Vector3(100, 50, 0),
            "The terrain mesh changed while it was read.");
        Require(data.Terrain.TriangleTextures.SequenceEqual(["grass", null])
            && data.Terrain.TriangleTextureCoordinates[0]![2] == new Vector2(1, 1)
            && data.Terrain.TriangleTextureCoordinates[1] is null,
            "Triangle textures or their coordinates were lost.");
        Require(data.Terrain.LockedVertices.SetEquals([3]) && data.Terrain.Area.Contains(100, 0)
            && !data.Terrain.Area.Contains(100.1, 0), "Locked points or the map area were lost.");
        Require(data.ObjectShapes["bunker"].Vertices.Length == 3
            && data.Recon is { MetresPerPixel: -4, OffsetX: 10, OffsetZ: 20 },
            "An object shape or the map picture's position was lost.");
        Require(data.TextureFile("grass") is not null && data.TextureFile("missing") is null
            && data.TextureFile("../recon/recon") is null,
            "A texture name could lead out of its folder, or a texture was not found.");

        CheckDamaged(root, "index", terrain => terrain["faces"]![0]![0] = 4, "out of range");
        CheckDamaged(root, "negative", terrain => terrain["faces"]![0]![0] = -1, "out of range");
        CheckDamaged(root, "quad", terrain => terrain["faces"]![0]!.AsArray().Add(1), "triangle");
        CheckDamaged(root, "pair", terrain => terrain["vertices"]![0]!.AsArray().RemoveAt(2),
            "three coordinates");
        CheckDamaged(root, "huge", terrain => terrain["vertices"]![0]![0] = 1e30, "out of range");
        CheckDamaged(root, "textures", terrain => terrain["face_textures"]!.AsArray().RemoveAt(0),
            "wrong number of entries");
        CheckDamaged(root, "field", terrain => terrain.Remove("area"), "terrain.json");
        CheckDamaged(root, "area", terrain => terrain["area"]!["max_x"] = 0, "area is empty");
        CheckDamaged(root, "type", terrain => terrain["vertices"] = "none", "terrain.json");
        CheckDamaged(root, "locked", terrain => terrain["locked_vertices"]![0] = 99, "out of range");

        var files = WritePreview(Path.Combine(root, "twice"), SlopeDocument());
        const string shape = """{"vertices": [[0,0,0],[4,0,0],[0,3,0]], "faces": [[0,1,2]]}""";
        File.WriteAllText(files.ObjectsFile, $$"""{"bunker": {{shape}}, "bunker": {{shape}}}""");
        Expect<InvalidDataException>(() => MapData.Read(files), "objects.json");
    }

    private static void CheckDamaged(
        string root, string name, Action<JsonObject> damage, string expectedText)
    {
        var terrain = SlopeDocument();
        damage(terrain);
        var files = WritePreview(Path.Combine(root, name), terrain);
        Expect<InvalidDataException>(() => MapData.Read(files), expectedText);
    }

    public static void RunGround()
    {
        var mesh = new MapMesh(
            [new(0, 0, 0), new(100, 50, 0), new(100, 50, 100), new(0, 0, 100)],
            [0, 1, 2, 0, 2, 3]);
        var ground = new MapGround(mesh);
        Require(Near(ground.HeightAt(50, 50)!.Value, 25) && Near(ground.HeightAt(0, 0)!.Value, 0)
            && Near(ground.HeightAt(100, 100)!.Value, 50), "A slope has a wrong height.");
        Require(ground.HeightAt(-1, 50) is null && ground.HeightAt(50, 101) is null,
            "There is ground beside the map.");
        var hit = ground.FirstHit(new Vector3(20, 500, 70), new Vector3(0, -1, 0));
        Require(hit is { } below && Near(below.Y, 10), "A straight look down missed the ground.");
        // A level look from the west meets the slope where it is as high as the eye.
        hit = ground.FirstHit(new Vector3(-50, 30, 50), new Vector3(1, 0, 0));
        Require(hit is { } slope && Near(slope.X, 60, 0.1), "A level look missed the slope.");
        Require(ground.FirstHit(new Vector3(20, 500, 70), new Vector3(0, 1, 0)) is null
            && ground.FirstHit(new Vector3(-500, 30, -500), new Vector3(1, 0, 0)) is null,
            "A look away from the ground met it.");
        ground.SetHeight(0, 100);
        Require(Near(ground.HeightAt(0, 0)!.Value, 100) && mesh.Vertices[0].Y == 0,
            "A changed height isn't used, or it changed the stock ground.");

        // A bridge at 40 m above ground at 0 m.
        var bridge = new MapGround(new MapMesh(
            [new(0, 0, 0), new(100, 0, 0), new(0, 0, 100), new(0, 40, 0), new(100, 40, 0),
                new(0, 40, 100)], [0, 1, 2, 3, 4, 5]));
        Require(Near(bridge.HeightAt(10, 10)!.Value, 40)
            && Near(bridge.HeightAt(10, 10, below: 5)!.Value, 0),
            "The ground under a bridge can't be found.");

        CheckAgainstEveryTriangle();
        Require(new MapGround(new MapMesh([], [])).HeightAt(0, 0) is null,
            "An empty map has ground.");
    }

    // The search grid must find the same ground as testing every triangle would.
    private static void CheckAgainstEveryTriangle()
    {
        const int side = 30;
        var random = new Random(890);
        var vertices = new Vector3[side * side];
        for (int index = 0; index < vertices.Length; index++)
            vertices[index] = new Vector3(
                index % side * 40 - 600, random.Next(-50, 150), index / side * 40 - 600);
        var triangles = new List<int>();
        for (int row = 0; row < side - 1; row++)
        {
            for (int column = 0; column < side - 1; column++)
            {
                int corner = row * side + column;
                triangles.AddRange([corner, corner + 1, corner + side]);
                triangles.AddRange([corner + 1, corner + side + 1, corner + side]);
            }
        }
        var whole = new MapGround(new MapMesh(vertices, [.. triangles]));
        var single = triangles.Chunk(3)
            .Select(triangle => new MapGround(new MapMesh(vertices, triangle))).ToArray();
        for (int attempt = 0; attempt < 200; attempt++)
        {
            var origin = new Vector3(random.Next(-900, 900), random.Next(160, 900),
                random.Next(-900, 900));
            var direction = Vector3.Normalize(new Vector3(random.NextSingle() * 2 - 1,
                -random.NextSingle(), random.NextSingle() * 2 - 1));
            var expected = single.Select(ground => ground.FirstHit(origin, direction))
                .Where(hit => hit is not null)
                .Select(hit => (double)Vector3.Distance(hit!.Value, origin))
                .DefaultIfEmpty(-1).Min();
            var actual = whole.FirstHit(origin, direction);
            double distance = actual is { } found ? Vector3.Distance(found, origin) : -1;
            Require(Near(distance, expected, 0.5),
                $"Look {attempt} met the ground at {distance} m instead of {expected} m.");
        }
    }

    public static void RunCamera()
    {
        // As large as c1: 4,864 m from west to east and 5,632 m from north to south.
        var area = new MapArea(-3840, 1024, -2816, 2816);
        var wide = MapCamera.Fit(MapViewMode.Top, area, 0, 2, true);
        var narrow = MapCamera.Fit(MapViewMode.Top, area, 0, 0.5, false);
        Require(wide.Width >= 5632 * 2 && narrow.Width >= 4864 && narrow.Width < 6000,
            "The top view doesn't show the whole map, or wastes most of the window.");
        Require(wide.Up == new Vector3D(0, 0, 1) && narrow.Up == new Vector3D(0, 0, -1)
            && wide.Look.X == 0 && wide.Look.Z == 0
            && Near(wide.Position.X, -1408), "North is not at the top of the top view.");
        foreach (var mode in new[] { MapViewMode.Free, MapViewMode.Isometric })
        {
            var pose = MapCamera.Fit(mode, area, 0, 1.5, true);
            var target = pose.Position + pose.Look;
            Require(pose.Position.Y > 0 && Near(target.X, -1408, 1) && Near(target.Y, 0, 1)
                && Near(target.Z, 0, 1), $"The {mode} view doesn't look at the map's middle.");
            var aimed = MapCamera.Aim(pose, new Point3D(5, 6, 7), 60, mode);
            var aimedAt = aimed.Position + aimed.Look;
            Require(Near(aimedAt.X, 5) && Near(aimedAt.Y, 6) && Near(aimedAt.Z, 7)
                && aimed.Width == 60 && Near(Vector3D.AngleBetween(aimed.Look, pose.Look), 0, 0.1),
                $"Looking at an object turned the {mode} view or missed the object.");
        }

        foreach (var mode in Enum.GetValues<MapViewMode>()) CheckPointer(mode, area);
        foreach (var mode in Enum.GetValues<MapViewMode>())
        {
            var narrowest = MapCamera.Fit(mode, area, 0, 0.2, true);
            Require(narrowest.Look.Length + 4000 < 30000,
                $"The {mode} view of a narrow window is further away than it can draw.");
        }
        Require(MapCamera.Aim(wide, new Point3D(0, 0, 0), 60, MapViewMode.Top).Position.Y > 2000,
            "Looking at an object from the top puts hills behind the camera.");

        // As the game's MissionMap::point: pixel = -(place - offset) / metres per pixel.
        var eastAtMinusX = MapCamera.ReconCorners(new MapRecon("", 2, 100, 50), 10, 20, 3);
        Require(eastAtMinusX[0] == new Point3D(100, 3, 50)
            && eastAtMinusX[2] == new Point3D(80, 3, 10),
            "The mission map picture has a wrong size or place.");
        var eastAtPlusX = MapCamera.ReconCorners(new MapRecon("", -2, 100, 50), 10, 20, 3);
        Require(eastAtPlusX[2] == new Point3D(120, 3, 90),
            "A negative scale doesn't turn the picture by 180 degrees.");
    }

    // The pointer must find the place that the 3D library draws under it, so positions are
    // compared with the library's own camera matrices.
    private static void CheckPointer(MapViewMode mode, MapArea area)
    {
        var window = new Size(1200, 700);
        double aspect = window.Width / window.Height;
        var pose = MapCamera.Fit(mode, area, 0, aspect, true);
        HelixToolkit.Wpf.SharpDX.ProjectionCamera camera = mode == MapViewMode.Free
            ? new HelixToolkit.Wpf.SharpDX.PerspectiveCamera { FieldOfView = MapCamera.FieldOfView }
            : new HelixToolkit.Wpf.SharpDX.OrthographicCamera { Width = pose.Width };
        camera.Position = pose.Position;
        camera.LookDirection = pose.Look;
        camera.UpDirection = pose.Up;
        camera.NearPlaneDistance = 1;
        camera.FarPlaneDistance = 30000;
        var matrix = camera.CameraInternal.CreateViewMatrix()
            * camera.CameraInternal.CreateProjectionMatrix((float)aspect);
        foreach (var place in new Point3D[] { new(-1408, 0, 0), new(500, 40, -900), new(-3000, -20, 2000) })
        {
            var drawn = Vector4.Transform(
                new Vector4((float)place.X, (float)place.Y, (float)place.Z, 1), matrix);
            var expected = new Point((drawn.X / drawn.W + 1) / 2 * window.Width,
                (1 - drawn.Y / drawn.W) / 2 * window.Height);
            var shown = MapCamera.ToScreen(pose, mode, place, window)!.Value;
            Require((shown - expected).Length < 0.5,
                $"{mode}: {place} shows at {expected}, but the editor looks for it at {shown}.");
            var (origin, direction) = MapCamera.RayThrough(pose, mode, shown, window);
            var toPlace = new Vector3((float)place.X, (float)place.Y, (float)place.Z) - origin;
            double miss = Vector3.Cross(toPlace, direction).Length();
            Require(miss < 1, $"{mode}: the line of sight passes {miss} m beside {place}.");

            // One window unit to the right must be as many metres as the editor says.
            var sideways = Vector3D.CrossProduct(pose.Look, new Vector3D(0, 1, 0));
            if (sideways.Length < 1e-6) continue;
            sideways.Normalize();
            double metres = MapCamera.MetresPerUnit(pose, mode, place, window);
            var beside = MapCamera.ToScreen(pose, mode, place + sideways * metres, window)!.Value;
            Require(Math.Abs((beside - shown).Length - 1) < 0.01,
                $"{mode}: the size of a window unit at {place} is wrong.");
        }
        Require(mode != MapViewMode.Free || MapCamera.ToScreen(pose, mode,
            pose.Position - pose.Look, window) is null, "A place behind the camera shows.");
    }

    /// <summary>The isometric view turns around the map, and its tilt never changes.</summary>
    public static Task RunIsometricTurnAsync()
    {
        var area = new MapArea(-2000, 2000, -2000, 2000);
        var fitted = MapCamera.Fit(MapViewMode.Isometric, area, 0, 1.5, true);
        double tilt = TiltOf(fitted);
        Require(MapCamera.LockIsometricTilt(fitted) == fitted, "A right view was corrected.");

        // North starts at the top, is at the bottom after half a turn, and comes back.
        var window = new Size(900, 600);
        var middle = new Point3D(0, 0, 0);
        double NorthOnScreen(MapCameraPose pose) =>
            MapCamera.ToScreen(pose, MapViewMode.Isometric, new Point3D(0, 0, 500), window)!.Value.Y
            - MapCamera.ToScreen(pose, MapViewMode.Isometric, middle, window)!.Value.Y;
        Require(NorthOnScreen(fitted) < 0
            && NorthOnScreen(MapCamera.Turn(fitted, middle, 180)) > 0
            && (MapCamera.Turn(fitted, middle, 360).Position - fitted.Position).Length < 0.01,
            "North points the wrong way after turning the isometric view.");

        // Poses from a project that was saved before the tilt was locked.
        foreach (var look in new Vector3D[] { new(0, -3000, 0), new(100, -50, 0), new(5, 80, -60) })
        {
            var saved = new MapCameraPose(
                new Point3D(10, 900, 20), look, new Vector3D(0.3, 1, 0), 700);
            var corrected = MapCamera.LockIsometricTilt(saved);
            var moved = corrected.Position + corrected.Look - (saved.Position + saved.Look);
            Require(Near(TiltOf(corrected), tilt, 0.01) && corrected.Up == new Vector3D(0, 1, 0)
                && moved.Length < 0.01 && corrected.Width == 700,
                "A tilted or rolled isometric view wasn't corrected, or it lost its place.");
        }

        var view = new MapViewport();
        view.Measure(window);
        view.Arrange(new Rect(window));
        try
        {
            view.SetMode(MapViewMode.Isometric);
            view.FitMap();
            var before = view.CurrentPose;
            view.BeginTurn(400);
            view.TurnTo(400);
            Require((view.CurrentPose.Position - before.Position).Length < 0.01,
                "A drag straight up or down changed the isometric view.");
            foreach (double pointerX in new[] { 430.0, 900, -2000, 517 })
            {
                view.TurnTo(pointerX);
                Require(Near(TiltOf(view.CurrentPose), tilt, 0.01)
                    && view.CurrentPose.Up == new Vector3D(0, 1, 0),
                    "Turning the isometric view changed its tilt.");
            }
            // 720 units are one full turn.
            view.TurnTo(400 + 720);
            view.EndTurn();
            Require((view.CurrentPose.Position - before.Position).Length < 0.1,
                "A full turn doesn't come back to where it began.");
            view.BeginTurn(0);
            view.TurnTo(90);
            view.EndTurn();
            var turned = view.CurrentPose;
            view.TurnTo(300);
            Require(view.CurrentPose == turned, "The view kept turning after the drag.");
            // What lies in front of the middle follows the pointer to the right.
            var front = middle - new Vector3D(before.Look.X, 0, before.Look.Z) * 0.01;
            Require(MapCamera.ToScreen(turned, MapViewMode.Isometric, front, window)!.Value.X
                > MapCamera.ToScreen(before, MapViewMode.Isometric, front, window)!.Value.X,
                "The isometric view turns against the pointer.");

            // Aiming the camera during a drag ends the turn, and the next one is around that place.
            view.BeginTurn(0);
            view.TurnTo(40);
            view.LookAt(new Vector3(700, 0, -300), 500);
            var aimed = view.CurrentPose;
            view.TurnTo(300);
            Require(view.CurrentPose == aimed, "A turn undid the aim at a place.");
            view.BeginTurn(0);
            view.TurnTo(180);
            view.EndTurn();
            var place = MapCamera.ToScreen(view.CurrentPose, MapViewMode.Isometric,
                new Point3D(700, 0, -300), window)!.Value;
            Require((place - new Point(window.Width / 2, window.Height / 2)).Length < 1,
                "The view doesn't turn around the middle of what it shows.");
            view.Restore(MapViewMode.Isometric, turned);

            view.SetMode(MapViewMode.Top);
            view.BeginTurn(0);
            var top = view.CurrentPose;
            view.TurnTo(200);
            Require(view.CurrentPose == top, "The top view can be turned.");
            view.SetMode(MapViewMode.Isometric);
            Require(Near(TiltOf(view.CurrentPose), tilt, 0.01)
                && Vector3D.AngleBetween(view.CurrentPose.Look, turned.Look) < 0.01,
                "Changing the view lost the isometric view's direction or tilt.");
            view.Restore(MapViewMode.Isometric, new MapCameraPose(
                new Point3D(0, 900, 0), new Vector3D(100, -20, 0), new Vector3D(0, 1, 0), 700));
            Require(Near(TiltOf(view.CurrentPose), tilt, 0.01),
                "A saved isometric view with another tilt wasn't corrected.");
        }
        finally { view.Dispose(); }
        return Task.CompletedTask;
    }

    // Degrees below the horizon.
    private static double TiltOf(MapCameraPose pose) => Math.Atan2(-pose.Look.Y,
        Math.Sqrt(pose.Look.X * pose.Look.X + pose.Look.Z * pose.Look.Z)) * 180 / Math.PI;

    public static void RunSavedView()
    {
        var state = new MapViewState(MapViewMode.Isometric,
            new StudioCamera([1, 2, 3], [0, -1, -1], [0, 1, 0]), 750);
        var studio = new JsonObject { ["map_view"] = state.ToJson() };
        var read = MapViewState.Parse(studio);
        Require(read.Mode == MapViewMode.Isometric && read.Width == 750
            && read.Camera!.Position.SequenceEqual([1, 2, 3]), "A saved map view changed.");
        studio["map_view"]!["width"] = -1;
        Require(MapViewState.Parse(studio).Camera is null,
            "A view without a usable width kept its camera.");
        studio["map_view"]!["width"] = 750;
        studio["map_view"]!["mode"] = "sideways";
        Require(MapViewState.Parse(studio) is { Mode: MapViewMode.Top, Camera: null }
            && MapViewState.Parse(null).Camera is null
            && MapViewState.Parse(new JsonObject { ["map_view"] = 3 }).Mode == MapViewMode.Top,
            "A damaged view doesn't open as the fitted top view.");
    }

    public static void RunPicking()
    {
        var far = new MapViewItem("far", "bunker", new(0, 0, 0), 0, Colors.White, false);
        var near = new MapViewItem("near", "bunker", new(30, 0, 0), 0, Colors.White, false);
        var large = new MapViewItem("large", "factory", new(200, 0, 0), 0, Colors.White, false);
        Point? ToScreen(Vector3 place) => place.X < 0 ? null : new Point(place.X, place.Z);
        double Radius(MapViewItem item) => item == large ? 50 : 1;
        object? At(double x) =>
            MapViewport.ItemAt([far, near, large], new Point(x, 0), ToScreen, Radius);
        Require(Equals(At(5), "far") && Equals(At(26), "near") && At(60) is null,
            "The pointer picks the wrong object.");
        Require(Equals(At(155), "large"), "A large object can only be picked at its middle.");
        var hidden = far with { Position = new(-5, 0, 0) };
        Require(MapViewport.ItemAt([hidden], new Point(0, 0), ToScreen, Radius) is null,
            "An object behind the camera can be picked.");
    }

    private sealed class ReportList : IProgress<string>
    {
        public List<string> Texts { get; } = [];
        public void Report(string value) => Texts.Add(value);
    }

    public static async Task RunBridgeAsync(string root)
    {
        var folders = new MapToolFolders(
            Path.Combine(root, "game"), Path.Combine(root, "mech3ax"), Path.Combine(root, "cache"));
        var files = WritePreview(Path.Combine(folders.Cache, "c1_assets"), SlopeDocument());
        var sent = new List<List<string>>();
        JsonObject? reply = null;
        var bridge = new MapBridge("bridge.py", (arguments, _, _) =>
        {
            sent.Add([.. arguments]);
            return Task.FromResult(arguments[3] switch
            {
                "map-prepare" => new JsonObject
                {
                    ["ok"] = true,
                    ["base"] = "c1", ["caches"] = new JsonObject { ["c1_recon"] = files.ReconFolder }
                },
                "map-extract-assets" => new JsonObject
                {
                    ["ok"] = true,
                    ["base"] = "c1", ["terrain"] = files.TerrainFile,
                    ["objects"] = files.ObjectsFile, ["scenery"] = files.SceneryFile,
                    ["textures"] = files.TextureFolder,
                    ["missing_textures"] = new JsonArray("sand")
                },
                _ => (JsonObject)reply!.DeepClone()
            });
        });
        var prepared = await bridge.PreparePreviewAsync("c1", folders);
        Require(prepared.TerrainFile == files.TerrainFile
            && prepared.SceneryFile == files.SceneryFile
            && prepared.ReconFolder == files.ReconFolder
            && prepared.MissingTextures.SequenceEqual(["sand"]), "A prepared path was lost.");
        Require(sent.Count == 2 && sent.All(arguments =>
            arguments.Take(3).SequenceEqual(["-I", "-B", "bridge.py"])
            && arguments[arguments.IndexOf("--game-root") + 1] == folders.GameRoot),
            "A map command was sent without the game folder or the isolated Python flags.");

        // Files of an earlier version have no buildings, so they are read again, which takes time.
        var old = Directory.CreateDirectory(Path.Combine(folders.Cache, "c1_assets", "old"));
        var told = new ReportList();
        await bridge.PreparePreviewAsync("c1", folders, told);
        Require(told.Texts.Any(text => text.Contains("own buildings") && text.Contains("minutes")),
            "Nothing says why the map is read again.");
        File.WriteAllText(Path.Combine(old.FullName, "scenery.json"), EmptyScenery);
        told.Texts.Clear();
        await bridge.PreparePreviewAsync("c1", folders, told);
        Require(!told.Texts.Any(text => text.Contains("again")), "A ready map is called an old one.");

        reply = JsonNode.Parse("""
            {"ok": true, "pack_id": "ridge", "title": "Ridge", "version": "1.0.0", "world": "ridge",
             "missions": [{"world": "ridge", "number": 1}], "instant_action": true,
             "problems": [{"code": "bad_object", "message": "Too far", "field": "objects.placement",
                           "asset_id": "bunker_1", "skippable": true}],
             "not_in_game": [{"field": "triggers", "issue": 1020}, {"field": "x", "issue": null}]}
            """)!.AsObject();
        var check = await bridge.CheckProjectAsync(root);
        Require(check.Missions.Single() == new MapPackMission("ridge", 1) && check.HasInstantAction
            && check.Problems.Single() is { ObjectId: "bunker_1", Skippable: true }
            && check.NotInGame[0].Issue == 1020 && check.NotInGame[1].Issue is null,
            "A check reply was read wrongly.");
        Require(!sent[^1].Contains("--game-root"), "Checking a project asked for the game.");

        // A project without an ID is an answer with problems, not a broken answer.
        reply["pack_id"] = "";
        reply["missions"]![0]!["world"] = "";
        Require((await bridge.CheckProjectAsync(root)).Problems.Count == 1,
            "A project without an ID can't be checked.");
        reply["pack_id"] = "ridge";
        reply["missions"]![0]!["world"] = "ridge";

        reply["problems"]![0]!.AsObject().Remove("skippable");
        await ExpectAsync(() => bridge.CheckProjectAsync(root), "skippable");

        var output = Path.Combine(root, "output");
        Directory.CreateDirectory(output);
        var archive = Path.Combine(output, "ridge-1.0.0.mw3pack");
        File.WriteAllText(archive, "pack");
        reply["archive"] = archive;
        reply["sha256"] = new string('a', 64);
        reply["left_out"] = new JsonArray();
        var built = await bridge.BuildPackAsync(root, output, folders, skipUnsupported: true);
        Require(built.Archive == archive && sent[^1].Contains("--skip-unsupported"),
            "An export lost its archive or its choice to leave parts out.");
        await bridge.BuildPackAsync(root, output, folders, skipUnsupported: false);
        Require(!sent[^1].Contains("--skip-unsupported"), "An export left parts out unasked.");

        var outside = Path.Combine(root, "elsewhere.mw3pack");
        File.WriteAllText(outside, "pack");
        reply["archive"] = outside;
        await ExpectAsync(() => bridge.BuildPackAsync(root, output, folders, false), "outside");
    }

    private static async Task ExpectAsync(Func<Task> action, string expectedText)
    {
        try { await action(); }
        catch (Exception error) when (error is InvalidDataException or BridgeException)
        {
            Require(error.Message.Contains(expectedText, StringComparison.OrdinalIgnoreCase),
                $"Expected '{expectedText}' in: {error.Message}");
            return;
        }
        throw new InvalidOperationException($"Expected a failure that names '{expectedText}'.");
    }

    /// <summary>Loads, fails, cancels and replaces the ground, without a graphics device.</summary>
    public static async Task RunPanelAsync(string root)
    {
        var settingsFile = Path.Combine(root, "settings.json");
        var panel = new MapViewPanel(new ModStudioSettings(settingsFile));
        ViewerChecks.Resize(panel, new Size(700, 400));
        var data = MapData.Read(WritePreview(Path.Combine(root, "c1"), SlopeDocument()));
        int changes = 0;
        panel.GroundChanged += () => changes++;
        var c1 = MapBases.Find("c1")!;
        var c2 = MapBases.Find("c2")!;

        panel.LoadGround = (_, _, _) => Task.FromResult(data);
        await panel.ShowBaseAsync(c1);
        Require(panel.Data == data && panel.View.Ground is not null && changes == 2
            && panel.MessagePanel.Visibility == Visibility.Collapsed,
            "A loaded ground isn't shown, or an old message stays.");
        Require(panel.PictureSwitch is { IsEnabled: true, IsChecked: false },
            "The top view opened with the mission map over the ground.");
        panel.SetMode(MapViewMode.Free);
        Require(panel.ModeSelector.SelectedIndex == 1 && panel.PictureSwitch.IsChecked == false,
            "The 3D view opened with the mission map over the ground.");
        panel.TogglePicture();
        panel.SetMode(MapViewMode.Top);
        Require(panel.PictureSwitch.IsChecked == false,
            "Showing the mission map in 3D also showed it in the top view.");
        panel.TogglePicture();
        panel.SetMode(MapViewMode.Free);
        Require(panel.PictureSwitch.IsChecked == true, "A view forgot its mission map choice.");

        // The picture's file can be gone when another view needs it.
        File.Delete(data.Recon.ImageFile);
        panel.SetMode(MapViewMode.Top);
        Require(panel.Data == data && panel.Message.Text.Contains("picture")
            && panel.MessagePanel.Visibility == Visibility.Visible,
            "A missing picture stops the view or isn't mentioned.");
        WritePng(data.Recon.ImageFile);

        panel.LoadGround = (_, _, _) => throw new InvalidDataException("No game folder.");
        await panel.ShowBaseAsync(c2);
        Require(panel.Data is null && panel.View.Ground is null
            && panel.Message.Text.Contains("No game folder.")
            && panel.RetryButton.Visibility == Visibility.Visible
            && panel.SetMech3AxButton.Visibility == Visibility.Visible,
            "A failed load doesn't say why, or doesn't offer what helps.");

        await panel.ShowBaseAsync(MapBases.Find("t1"));
        Require(panel.Message.Text.Contains("plain grid")
            && panel.RetryButton.Visibility == Visibility.Collapsed
            && panel.SetMech3AxButton.Visibility == Visibility.Collapsed,
            "A base that can't be shown offers a button that can't help.");

        // The first load ends after the second one started, and must change nothing.
        var slow = new TaskCompletionSource<MapData>();
        panel.LoadGround = (name, _, _) => name == "c1" ? slow.Task : Task.FromResult(data);
        var first = panel.ShowBaseAsync(c1);
        Require(panel.IsLoading && panel.CancelButton.Visibility == Visibility.Visible,
            "Loading can't be cancelled.");
        await panel.ShowBaseAsync(c2);
        slow.SetResult(data with { Base = "late" });
        await first;
        Require(panel.Data!.Base == "c1" && !panel.IsLoading,
            "A late answer replaced the ground of another base.");

        panel.LoadGround = async (_, _, cancellation) =>
        {
            await Task.Delay(Timeout.Infinite, cancellation);
            return data;
        };
        var cancelled = panel.ShowBaseAsync(c1);
        panel.CancelButton.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        await cancelled;
        Require(panel.Message.Text.Contains("cancelled") && !panel.IsLoading
            && panel.RetryButton.Visibility == Visibility.Visible,
            "Cancelling doesn't end the load or can't be tried again.");

        var tools = Path.Combine(root, "mech3ax");
        Directory.CreateDirectory(tools);
        File.WriteAllText(Path.Combine(tools, "unzbd.exe"), "");
        panel.PickMech3AxFolder = () => tools;
        await panel.SetMech3AxAsync();
        Require(panel.Message.Text.Contains("rezbd.exe") && !File.Exists(settingsFile),
            "A Mech3AX folder that can't export was saved.");
        File.WriteAllText(Path.Combine(tools, "rezbd.exe"), "");
        panel.LoadGround = (_, _, _) => Task.FromResult(data);
        await panel.SetMech3AxAsync();
        Require(new ModStudioSettings(settingsFile).Mech3Ax == tools && panel.Data == data,
            "Choosing Mech3AX didn't save it and load the ground.");
        panel.View.Dispose();
    }

    public static void RunSettings(string root)
    {
        var file = Path.Combine(root, "settings.json");
        File.WriteAllText(file, """{"blender": "relative.exe", "mech3ax": "C:\\Tools", "new": 7}""");
        var mech = new ModStudioSettings(file);
        var map = new ModStudioSettings(file);
        Require(map.Mech3Ax == @"C:\Tools" && map.Blender is null && map.LoadProblem is not null,
            "One bad setting also lost the good one, or was not reported.");
        mech.Blender = @"C:\Blender\blender.exe";
        mech.Save();
        map.Mech3Ax = @"D:\Mech3AX";
        map.Save();
        var saved = new ModStudioSettings(file);
        Require(saved.Blender == @"C:\Blender\blender.exe" && saved.Mech3Ax == @"D:\Mech3AX"
            && JsonNode.Parse(File.ReadAllText(file))!["new"]!.GetValue<int>() == 7,
            "Saving one section's setting lost another's, or an unknown one.");
        Expect<ArgumentException>(() => map.Mech3Ax = "tools", "absolute");
    }
}
