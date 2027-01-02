using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using CoreCriticalModStudio.Viewer;
using HelixToolkit.Wpf.SharpDX;

/// <summary>
/// Checks the original map's parts (scenery.json): reading them, the ground their floors add,
/// and what the view, the switch and the inspector make of them. All data is synthetic; no
/// game files are read.
/// </summary>
internal static class MapOriginalPartsChecks
{
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static bool Near(double actual, double expected, double tolerance = 0.01) =>
        Math.Abs(actual - expected) <= tolerance;

    private static void ExpectDamaged(Action action, string expectedText)
    {
        try { action(); }
        catch (InvalidDataException error)
        {
            Require(error.Message.Contains(expectedText, StringComparison.OrdinalIgnoreCase),
                $"Expected '{expectedText}' in: {error.Message}");
            return;
        }
        throw new Exception($"Expected a damaged scenery file that mentions '{expectedText}'.");
    }

    // A terrain of one triangle over the half x + z <= 100 of a 100 m square, so the other half
    // is a hole that only the original map's floor covers.
    private static JsonObject HoleTerrain() => JsonNode.Parse("""
        {
          "vertices": [[0, 0, 0], [100, 0, 0], [0, 0, 100]],
          "faces": [[0, 1, 2]],
          "face_textures": [null],
          "face_uvs": [null],
          "vertex_places": [[0, 0], [100, 0], [0.0312, 100]],
          "locked_vertices": [],
          "area": {"min_x": 0, "max_x": 100, "min_z": 0, "max_z": 100}
        }
        """)!.AsObject();

    // A floor of two triangles over the hole at 10 m, and an uncertain tower roof at 20 m
    // above (30, 30).
    private const string GoodScenery = """
        {
          "vertices": [[100, 10, 0], [100, 10, 100], [50, 10, 50], [0, 10, 100],
                       [20, 20, 20], [40, 20, 20], [30, 20, 40]],
          "faces": [[0, 1, 2], [0, 2, 3], [4, 5, 6]],
          "parts": [
            {"name": "floor", "first_face": 0, "face_count": 2, "uncertain": false,
             "floor": true, "bounds": [[0, 10, 0], [100, 10, 100]]},
            {"name": "tower", "first_face": 2, "face_count": 1, "uncertain": true,
             "floor": false, "bounds": [[20, 20, 20], [40, 20, 40]]}
          ]
        }
        """;

    private static MapData ReadData(string folder, string? scenery) =>
        MapData.Read(MapViewChecks.WritePreview(folder, HoleTerrain(), scenery));

    private static MapData ReadDamaged(string folder, Action<JsonObject> damage)
    {
        var scenery = JsonNode.Parse(GoodScenery)!.AsObject();
        damage(scenery);
        return ReadData(folder, scenery.ToJsonString());
    }

    /// <summary>Reading the scenery file, and the ground and the part lookup it gives.</summary>
    public static void Run(string root)
    {
        var data = ReadData(Path.Combine(root, "good"), GoodScenery);
        var floor = data.Original.Parts[0];
        var tower = data.Original.Parts[1];
        Require(data.Original.Parts.Count == 2
            && floor is { Name: "floor", FirstTriangle: 0, TriangleCount: 2,
                IsUncertain: false, IsFloor: true }
            && floor.Least == new Vector3(0, 10, 0) && floor.Most == new Vector3(100, 10, 100)
            && tower is { Name: "tower", FirstTriangle: 2, TriangleCount: 1,
                IsUncertain: true, IsFloor: false },
            "The scenery parts were read wrongly.");
        Require(data.Original.PartOf(0) == floor && data.Original.PartOf(1) == floor
            && data.Original.PartOf(2) == tower && data.Original.PartOf(3) is null,
            "PartOf doesn't find the first and last triangle of each part.");

        // A missing file, and ranges and bounds that don't hold, are the usual damaged error.
        var missing = MapViewChecks.WritePreview(Path.Combine(root, "missing"), HoleTerrain());
        File.Delete(missing.SceneryFile);
        ExpectDamaged(() => MapData.Read(missing), "scenery.json");
        ExpectDamaged(() => ReadDamaged(Path.Combine(root, "outside"),
            scenery => scenery["parts"]![1]!["first_face"] = 9), "range");
        // The sum of these two is too large for an int and would come out negative.
        ExpectDamaged(() => ReadDamaged(Path.Combine(root, "too-many"),
            scenery => scenery["parts"]![1]!["face_count"] = int.MaxValue), "range");
        ExpectDamaged(() => ReadDamaged(Path.Combine(root, "overlap"), scenery =>
            {
                scenery["parts"]![1]!["first_face"] = 0;
                scenery["parts"]![1]!["face_count"] = 3;
            }), "range");
        ExpectDamaged(() => ReadDamaged(Path.Combine(root, "order"), scenery =>
            {
                scenery["parts"]![0]!["first_face"] = 1;
                scenery["parts"]![0]!["face_count"] = 1;
                scenery["parts"]![1]!["first_face"] = 0;
            }), "range");
        ExpectDamaged(() => ReadDamaged(Path.Combine(root, "bounds-one-corner"),
            scenery => scenery["parts"]![0]!["bounds"] =
                new JsonArray(new JsonArray(0, 10, 0))), "bounds");
        ExpectDamaged(() => ReadDamaged(Path.Combine(root, "bounds-not-six"),
            scenery => scenery["parts"]![0]!["bounds"] = new JsonArray(
                new JsonArray(0, 10, 0, 5), new JsonArray(100, 10, 100))), "bounds");

        // The floors' mesh holds only the floors, and is made once.
        var floors = data.Original.FloorMesh();
        Require(floors.Vertices.Length == 4 && floors.Triangles.Length == 6
            && floors.Vertices.All(vertex => vertex.Y == 10),
            "The floors' mesh holds more or less than the floors.");
        Require(ReferenceEquals(floors, data.Original.FloorMesh()),
            "The floors' mesh is made again each time.");

        // A floor in a hole of the terrain gives a height and a hit.
        var ground = new MapGround(data.Terrain.Mesh, data.Original.FloorMesh());
        Require(Near(ground.HeightAt(20, 20)!.Value, 0), "The terrain's own height is wrong.");
        Require(Near(ground.HeightAt(80, 80)!.Value, 10), "The floor in the hole gives no height.");
        Require(ground.FirstHit(new Vector3(80, 100, 80), new Vector3(0, -1, 0)) is { } plain
            && Near(plain.Y, 10), "FirstHit doesn't find the floor in the hole.");
        // The parts on their own give the hit's triangle number to PartOf, as the view does.
        var partsGround = new MapGround(data.Original.Mesh);
        var partHit = partsGround.FirstTriangleHit(
            new Vector3(80, 100, 80), new Vector3(0, -1, 0));
        Require(partHit is { } && Near(partHit.Value.Point.Y, 10)
            && data.Original.PartOf(partHit.Value.Triangle) == floor,
            "A look down onto the floor names no part.");

        // A floor's vertex number is no vertex of the terrain.
        bool refused = false;
        try { ground.SetHeight(ground.Vertices.Count, 50); }
        catch (ArgumentOutOfRangeException) { refused = true; }
        Require(refused, "SetHeight accepts a floor's vertex.");

        // Sculpting the terrain keeps the terrain's vertex numbers valid and doesn't move a floor.
        ground.SetHeight(0, 100);
        Require(Near(ground.HeightAt(20, 20)!.Value, 60), "SetHeight didn't change the terrain.");
        Require(Near(ground.HeightAt(80, 80)!.Value, 10), "Sculpting moved the floor.");
        var after = ground.FirstTriangleHit(new Vector3(80, 100, 80), new Vector3(0, -1, 0));
        Require(after is { } && Near(after.Value.Point.Y, 10), "Sculpting moved the floor's hit.");
    }

    /// <summary>
    /// The parts in the view: PartAbove, the pointer's part, the switch and the inspector.
    /// </summary>
    public static async Task RunViewAsync(Application application, string root)
    {
        var data = ReadData(Path.Combine(root, "view"), GoodScenery);
        var floor = data.Original.Parts[0];
        var tower = data.Original.Parts[1];

        var view = new MapViewport();
        ViewerChecks.Resize(view, new Size(800, 600));
        view.ShowMap(data);
        try
        {
            // Drawn: one model for the certain floor, lifted evenly, and one for the uncertain
            // tower, at its own height and in another colour.
            var models = view.OriginalPartModels.ToList();
            Require(models.Count == 2, "The view doesn't draw two kinds of original parts.");
            float[] HeightsOf(int model) => [.. models[model].Geometry!.Indices!
                .Select(vertex => models[model].Geometry!.Positions![vertex].Y).Distinct()];
            Require(HeightsOf(0) is [var floorHeight] && Near(floorHeight, 10.05, 0.001),
                "The floor isn't drawn just above its own height, or isn't even.");
            Require(HeightsOf(1) is [var roofHeight] && Near(roofHeight, 20, 0.001),
                "The tower isn't drawn at its own height.");
            Require(((PhongMaterial)models[0].Material!).DiffuseColor
                != ((PhongMaterial)models[1].Material!).DiffuseColor,
                "Certain and uncertain parts have the same colour.");

            // PartAbove: inside the tower, beside it, above it, and on the floor over the hole.
            Require(view.PartAbove(new Vector3(30, 0, 30)) == tower,
                "PartAbove doesn't find the part above a place inside it.");
            Require(view.PartAbove(new Vector3(10, 0, 10)) is null,
                "PartAbove finds a part beside the place.");
            Require(view.PartAbove(new Vector3(30, 30, 30)) is null,
                "PartAbove finds a part below the place.");
            Require(view.PartAbove(new Vector3(80, 0, 80)) == floor,
                "PartAbove doesn't find the floor above a place on the hole.");

            // The pointer names the part in front of the ground.
            var front = view.PointerAt(ScreenOf(view, new Vector3(30, 0, 30)));
            Require(front.Original == tower && front.Ground is { } onGround && Near(onGround.Y, 0),
                "The pointer doesn't name the part in front of the ground.");
            // Raise the terrain above the roof: the part is then behind the ground.
            view.Ground!.SetHeight(1, 100);
            var behind = view.PointerAt(ScreenOf(view, new Vector3(30, 0, 30)));
            Require(behind.Original is null
                && behind.Ground is { } raised && Near(raised.Y, 30),
                "The pointer names a part behind the ground.");
            view.Ground.SetHeight(1, 0);
            // While the switch is off, no part is named, but the ground still is found.
            view.ShowOriginalParts = false;
            var hidden = view.PointerAt(ScreenOf(view, new Vector3(30, 0, 30)));
            Require(hidden.Original is null && hidden.Ground is not null,
                "The switch off still names a part, or loses the ground.");
            view.ShowOriginalParts = true;
        }
        finally { view.Dispose(); }

        // The switch in the map view panel: on with data, hides only these parts, keeps its
        // choice over another base.
        var panel = new MapViewPanel(
            new ModStudioSettings(Path.Combine(root, "panel-settings.json")));
        ViewerChecks.Resize(panel, new Size(700, 400));
        ViewerChecks.Resize(panel.View, new Size(600, 300));
        MapPointer PointerOverTower(MapViewport shown) =>
            shown.PointerAt(ScreenOf(shown, new Vector3(30, 0, 30)));
        panel.LoadGround = (_, _, _) => Task.FromResult(data);
        await panel.ShowBaseAsync(MapBases.Find("c1")!);
        Require(panel.OriginalSwitch is { IsEnabled: true, IsChecked: true },
            "The switch for the original parts doesn't start on while there is data.");
        Require(PointerOverTower(panel.View).Original == tower,
            "The pointer doesn't name the tower while the parts are shown.");
        // The text under the view: the place, and the part with or without ground behind it.
        panel.ShowPointer(PointerOverTower(panel.View));
        Require(panel.PointerText.Text.StartsWith("X 30", StringComparison.Ordinal)
            && panel.PointerText.Text.Contains("   Part of the original map.",
                StringComparison.Ordinal),
            "The text doesn't name the place and the part: " + panel.PointerText.Text);
        panel.ShowPointer(PointerOverTower(panel.View) with { Ground = null });
        Require(panel.PointerText.Text.StartsWith("Part of the original map.",
            StringComparison.Ordinal), "A part in front of the sky has no text.");
        panel.OriginalSwitch.IsChecked = false;
        SectionChecks.Click(panel.OriginalSwitch);
        Require(panel.View.ShowOriginalParts == false, "The switch didn't hide the parts.");
        Require(panel.PointerText.Text == "", "The text still names a part that is hidden.");
        Require(PointerOverTower(panel.View).Original is null, "A hidden part is still named.");
        Require(Near(panel.View.Ground!.HeightAt(80, 80)!.Value, 10),
            "A hidden floor no longer counts as ground.");
        panel.ShowPointer(PointerOverTower(panel.View));
        var other = data with { Base = "c2" };
        panel.LoadGround = (_, _, _) => Task.FromResult(other);
        await panel.ShowBaseAsync(MapBases.Find("c2")!);
        Require(panel.Data == other
            && panel.OriginalSwitch is { IsEnabled: true, IsChecked: false },
            "Another base didn't keep the switch's choice.");
        Require(panel.PointerText.Text == "", "The text still names a place on the last base.");
        panel.OriginalSwitch.IsChecked = true;
        SectionChecks.Click(panel.OriginalSwitch);
        Require(PointerOverTower(panel.View).Original == tower,
            "The switch on didn't name the part again.");

        // The inspector's note under the position fields.
        var project = MapProject.Create(Path.Combine(root, "inspector"),
            MapProject.NewDocument("inside", "Inside", "c1"));
        var bunker = project.Add(new JsonObject
        {
            ["asset_id"] = "bunker_1", ["asset_type"] = "bunker", ["name"] = "Bunker",
            ["x"] = 30, ["y"] = 0, ["z"] = 30
        });
        var editor = new MapEditor(project);
        var inspector = new MapInspector();
        inspector.Show(editor, null, item => panel.View.PartAbove(MapViewPanel.PositionOf(item)));
        editor.Select([bunker]);
        Require(inspector.InsideNote.Visibility == Visibility.Visible
            && inspector.InsideNote.Text
                == "This object may be inside or under a part of the original map.",
            "The note doesn't appear for the uncertain part above the selected object.");
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
        {
            [bunker] = (10, 0, 10)
        });
        Require(inspector.InsideNote.Visibility == Visibility.Collapsed,
            "The note stayed after the object moved out from under the part.");
        project.History.Undo();
        Require(inspector.InsideNote.Visibility == Visibility.Visible
            && inspector.InsideNote.Text.Contains("may be inside", StringComparison.Ordinal),
            "Undo didn't bring the note back.");
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
        {
            [bunker] = (80, 0, 80)
        });
        Require(inspector.InsideNote.Visibility == Visibility.Visible
            && inspector.InsideNote.Text
                == "This object is inside or under a part of the original map.",
            "The note for a certain part is wrong.");

        // The note is right again when the ground arrives after the selection.
        var latePanel = new MapViewPanel(
            new ModStudioSettings(Path.Combine(root, "late-settings.json")));
        ViewerChecks.Resize(latePanel, new Size(700, 400));
        ViewerChecks.Resize(latePanel.View, new Size(600, 300));
        latePanel.LoadGround = (_, _, _) => Task.FromResult(data);
        var lateInspector = new MapInspector();
        lateInspector.Show(editor, null,
            item => latePanel.View.PartAbove(MapViewPanel.PositionOf(item)));
        Require(lateInspector.InsideNote.Visibility == Visibility.Collapsed,
            "The note shows before the ground arrived.");
        await latePanel.ShowBaseAsync(MapBases.Find("c1")!);
        // What the Map section does when the ground changes.
        lateInspector.RefreshGround();
        Require(lateInspector.InsideNote.Visibility == Visibility.Visible,
            "The note didn't appear when the ground arrived late.");
        latePanel.View.Dispose();
        panel.View.Dispose();
    }

    /// <summary>The Map section shows the inspector's note without being told to.</summary>
    public static async Task RunSectionAsync(Application application, string root)
    {
        var data = ReadData(Path.Combine(root, "section"), GoodScenery);
        var section = new MapSection();
        // The second base has the same ground and no buildings.
        section.MapView.LoadGround = (shownBase, _, _) => Task.FromResult(shownBase == "c1"
            ? data : data with { Base = shownBase, Original = MapOriginalParts.Empty });
        section.FindMapFolders = () => throw new InvalidDataException("No game folder.");
        var project = MapProject.Create(Path.Combine(root, "section-map"),
            MapProject.NewDocument("section", "Section", "c1"));
        var bunker = project.Add(new JsonObject
        {
            ["asset_id"] = "bunker_1", ["asset_type"] = "bunker", ["name"] = "Bunker",
            ["x"] = 30, ["y"] = 0, ["z"] = 30
        });
        bool IsNoteShown() => section.Inspector.InsideNote.Visibility == Visibility.Visible;
        await section.UseProjectAsync(project);
        try
        {
            section.Editor!.Select([bunker]);
            Require(!IsNoteShown(), "The note shows before the ground is there.");
            section.LoadBaseInView();
            Require(IsNoteShown(), "The note didn't come with the ground.");
            project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
            {
                [bunker] = (10, 0, 10)
            });
            Require(!IsNoteShown(), "The note stayed after a move out of the building.");
            project.History.Undo();
            Require(IsNoteShown(), "Undo didn't bring the note back.");
            project.SetBaseOperation("c2");
            section.LoadBaseInView();
            Require(!IsNoteShown(), "The note stayed on a base without the building.");
        }
        finally { section.Shutdown(); }
    }

    // The window point that shows a place, so the pointer can be put on it.
    private static Point ScreenOf(MapViewport view, Vector3 place) =>
        MapCamera.ToScreen(view.CurrentPose, view.Mode, new Point3D(place.X, place.Y, place.Z),
            new Size(view.ActualWidth, view.ActualHeight))!.Value;
}
