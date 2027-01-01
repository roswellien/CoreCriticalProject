using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;

internal static class SculptChecks
{
    private const int Side = 21;
    private const float Spacing = 10;

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    /// <summary>A flat 200 m square at a height of 10 m, with a point every 10 m.</summary>
    private static MapTerrain Flat(params int[] locked)
    {
        var vertices = new List<Vector3>();
        var triangles = new List<int>();
        for (int row = 0; row < Side; row++)
        {
            for (int column = 0; column < Side; column++)
            {
                vertices.Add(new Vector3(column * Spacing, 10, row * Spacing));
                if (row == Side - 1 || column == Side - 1) continue;
                int corner = row * Side + column;
                triangles.AddRange([corner, corner + 1, corner + Side]);
                triangles.AddRange([corner + 1, corner + Side + 1, corner + Side]);
            }
        }
        int count = triangles.Count / 3;
        return new MapTerrain(new MapMesh([.. vertices], [.. triangles]), new string?[count],
            new Vector2[]?[count], locked.ToHashSet(), new MapArea(0, 200, 0, 200),
            vertices.Select(vertex => (vertex.X + 0.0312, (double)vertex.Z)).ToArray());
    }

    // The same ground with a bridge 30 m above its middle.
    private static MapTerrain Bridged()
    {
        var flat = Flat();
        int first = flat.Mesh.Vertices.Length;
        Vector3[] bridge = [new(80, 40, 80), new(120, 40, 80), new(120, 40, 120), new(80, 40, 120)];
        return flat with
        {
            Mesh = new MapMesh([.. flat.Mesh.Vertices, .. bridge],
                [.. flat.Mesh.Triangles, first, first + 1, first + 2, first, first + 2, first + 3]),
            TriangleTextures = [.. flat.TriangleTextures, null, null],
            TriangleTextureCoordinates = [.. flat.TriangleTextureCoordinates, null, null],
            Places = [.. flat.Places,
                .. bridge.Select(corner => ((double)corner.X, (double)corner.Z))]
        };
    }

    private static int At(int column, int row) => row * Side + column;

    private static readonly int Middle = At(10, 10);
    private static readonly Vector3 Start = new(100, 10, 100);

    private static SculptGround Paint(BrushSettings settings, double seconds = 1, int events = 60,
        SculptGround? ground = null, Vector3? start = null)
    {
        ground ??= new SculptGround(Flat());
        var stroke = new BrushStroke(ground, settings, start ?? Start);
        for (int move = 0; move < events; move++)
            stroke.MoveTo(new Vector2(100, 100), seconds / events);
        stroke.Finish();
        return ground;
    }

    public static void RunBrushes()
    {
        var raised = Paint(new BrushSettings(BrushMode.Raise, 30, 20));
        Require(Math.Abs(raised.Height(Middle) - 30) < 0.5, "Raise doesn't move by its strength.");
        Require(raised.Height(At(13, 10)) == 10 && raised.Height(At(0, 0)) == 10,
            "A point at or outside the radius moved.");
        Require(raised.Height(At(11, 10)) is > 10 and < 30, "A brush has no falloff.");
        var lowered = Paint(new BrushSettings(BrushMode.Lower, 30, 20));
        Require(Math.Abs(lowered.Height(Middle) + 10) < 0.5, "Lower doesn't mirror Raise.");

        // Other speeds of events give the same hill.
        foreach (int events in new[] { 30, 120, 250 })
        {
            var other = Paint(new BrushSettings(BrushMode.Raise, 30, 20), events: events);
            for (int point = 0; point < other.Count; point++)
                Require(Math.Abs(other.Height(point) - raised.Height(point)) <= 0.35,
                    $"{events} mouse events in a second give another hill.");
        }

        var levelled = Paint(new BrushSettings(BrushMode.Flatten, 30, 50), 3, ground: raised,
            start: new Vector3(100, 15, 100));
        Require(Math.Abs(levelled.Height(Middle) - 15) < 0.2, "Flatten missed its start height.");

        var spike = new SculptGround(Flat());
        spike.SetHeight(Middle, 50);
        Paint(new BrushSettings(BrushMode.Smooth, 30, 20), ground: spike);
        Require(spike.Height(Middle) is < 45 and > 10 && spike.Height(At(11, 10)) > 10,
            "Smooth didn't spread a spike over its neighbours.");

        Paint(new BrushSettings(BrushMode.Restore, 300, 50), 5, 300, spike);
        Require(Math.Abs(spike.Height(Middle) - 10) < 0.01 && !spike.IsChanged(Middle),
            "Restore didn't bring the original height back.");

        var noise = new BrushSettings(BrushMode.Noise, 60, 20, NoiseSize: 25, Seed: 7);
        var first = Paint(noise).ToJson(null).ToJsonString();
        Require(first == Paint(noise).ToJson(null).ToJsonString()
            && first != Paint(noise with { Seed = 8 }).ToJson(null).ToJsonString(),
            "Noise isn't the same for the same seed.");
        var bumps = Paint(noise);
        Require(Enumerable.Range(0, bumps.Count).Any(point => bumps.Height(point) > 11)
            && Enumerable.Range(0, bumps.Count).Any(point => bumps.Height(point) < 9),
            "Noise only goes one way.");

        var limited = new SculptGround(Flat());
        limited.SetHeight(Middle, 1999);
        Paint(new BrushSettings(BrushMode.Raise, 30, 50), 2, ground: limited);
        Require(limited.Height(Middle) == BrushStroke.MostHeight, "Raise went past the limit.");

        var locked = Paint(new BrushSettings(BrushMode.Raise, 30, 20),
            ground: new SculptGround(Flat(Middle)));
        Require(locked.Height(Middle) == 10 && locked.Height(At(11, 10)) > 10,
            "A locked point moved, or stopped its neighbours.");

        // One late event after a pause counts as a tenth of a second, not as the whole pause.
        var paused = Paint(new BrushSettings(BrushMode.Raise, 30, 20), seconds: 60, events: 1);
        Require(paused.Height(Middle) < 12.5, "A pause made one huge dent.");

        foreach (var falloff in Enum.GetValues<BrushFalloff>())
            Require(BrushStroke.Weight(falloff, 0) == 1 && BrushStroke.Weight(falloff, 1) == 0
                && BrushStroke.Weight(falloff, 0.3) > BrushStroke.Weight(falloff, 0.6),
                $"The {falloff} falloff doesn't fall from 1 to 0.");
    }

    public static void RunSaving()
    {
        var ground = Paint(new BrushSettings(BrushMode.Raise, 15, 20));
        var saved = ground.ToJson(null);
        Require(saved.Count == ground.ChangedCount && saved.ContainsKey("100.0312,100"),
            "A height isn't saved under the exact place of its point.");

        // Another tool's keys: near enough, unknown places and a broken one.
        saved["500,500"] = 20;
        saved["here"] = 3;
        saved["0.1,0.0"] = 12.3;
        var reopened = new SculptGround(Flat());
        reopened.Load(saved);
        Require(reopened.Height(Middle) == ground.Height(Middle)
            && Math.Abs(reopened.Height(0) - 12.3) < 0.001
            && reopened.UnknownKeys.SequenceEqual(["500,500", "here"]),
            "Saved heights weren't read, or an unknown one wasn't named.");
        var again = reopened.ToJson(saved);
        Require(again["500,500"]!.GetValue<int>() == 20 && again.ContainsKey("here")
            && again.ContainsKey("0.0312,0") && !again.ContainsKey("0.1,0.0"),
            "Saving lost a key that this ground doesn't know, or kept two for one point.");

        reopened.Load(null);
        Require(reopened.ChangedCount == 0 && reopened.ToJson(null).Count == 0
            && reopened.UnknownKeys.Count == 0, "Loading nothing didn't restore the ground.");
        Require(reopened.PointsOf("100.0312,100").SequenceEqual([Middle])
            && reopened.PointsOf("x").Count == 0, "A refused key can't be found on the map.");

        // A number made in code, such as an integer, is read like one from a file.
        var wholeSaved = new JsonObject { ["100.0312,100"] = 20 };
        var wholeGround = new SculptGround(Flat());
        wholeGround.Load(wholeSaved);
        Require(wholeGround.Height(Middle) == 20 && wholeGround.UnknownKeys.Count == 0,
            "An integer height wasn't read.");

        // A corner whose saved place is rounded away from its vertex on both axes is still
        // found: the key sits about 0.21 m from the vertex diagonally, past the old 0.2 m.
        var offset = Flat();
        var places = offset.Places.ToArray();
        places[Middle] = (100.15, 100.15);
        var offsetGround = new SculptGround(offset with { Places = places });
        offsetGround.Load(new JsonObject { ["100.2,100.2"] = 42.0 });
        Require(offsetGround.Height(Middle) == 42 && offsetGround.UnknownKeys.Count == 0
            && offsetGround.PointsOf("100.2,100.2").SequenceEqual([Middle]),
            "A corner whose place is rounded on both axes wasn't found.");
    }

    private static MapProject ProjectOnGround(string folder)
    {
        var project = MapProject.Create(folder, MapProject.NewDocument("hill", "Hill", "c1"));
        foreach (var (id, x) in new[] { ("near", 100.0), ("far", 15.0) })
            project.Add(new JsonObject
            {
                ["asset_id"] = id, ["asset_type"] = "bunker", ["name"] = id,
                ["x"] = x, ["y"] = 10.5, ["z"] = 100
            });
        project.Save();
        return project;
    }

    private static void PaintMiddle(TerrainEditor editor)
    {
        editor.Begin(Start);
        for (int move = 0; move < 60; move++) editor.MoveTo(new Vector2(100, 100), 1.0 / 60);
        editor.End();
    }

    public static void RunEditing(string root)
    {
        var project = ProjectOnGround(Path.Combine(root, "hill"));
        var editor = new TerrainEditor(project, Flat());
        var near = project.Objects[0];
        var far = project.Objects[1];
        editor.Settings = new BrushSettings(BrushMode.Raise, 30, 20);

        PaintMiddle(editor);
        double top = editor.Ground.Height(Middle);
        Require(top > 25 && Math.Abs(near.Y - (top + 0.5)) < 0.02 && far.Y == 10.5,
            "An object didn't keep its height above the ground, or one beside the hill moved.");
        project.History.Undo();
        Require(near.Y == 10.5 && editor.Reload() && editor.Ground.ChangedCount == 0,
            "A stroke isn't one undo step together with its objects.");
        project.History.Redo();
        Require(editor.Reload() && editor.Ground.Height(Middle) == top && !editor.Reload(),
            "Redo didn't bring the hill back, or an unchanged ground was read again.");
        project.Save();
        var reopened = new TerrainEditor(MapProject.Open(project.Folder), Flat());
        Require(reopened.Ground.Height(Middle) == top, "The hill wasn't saved.");

        var crossing = new TerrainEditor(
            ProjectOnGround(Path.Combine(root, "bridge")), Bridged()) { Settings = editor.Settings };
        PaintMiddle(crossing);
        Require(Math.Abs(crossing.Project.Objects[0].Y - (crossing.Ground.Height(Middle) + 0.5)) < 0.02,
            "An object under a bridge followed the bridge instead of the ground.");

        // A wide building has corners beside the hill, and these must stay on the ground.
        var wide = new MapMesh([new(-60, 0, 0), new(60, 0, 0), new(0, 200, 0)], [0, 1, 2]);
        var beside = ProjectOnGround(Path.Combine(root, "wide"));
        PaintMiddle(new TerrainEditor(beside, Flat(),
            new Dictionary<string, MapMesh> { [beside.Objects[0].AssetType] = wide })
        {
            Settings = editor.Settings
        });
        Require(beside.Objects[0].Y == 10.5, "A hill lifted the corners of a building off the ground.");

        // An unfinished stroke leaves nothing behind.
        editor.Begin(Start);
        editor.MoveTo(new Vector2(100, 100), 0.1);
        editor.CancelStroke();
        Require(editor.Ground.Height(Middle) == top && !project.IsDirty,
            "A cancelled stroke changed the map.");

        int changed = editor.Ground.ChangedCount;
        Require(editor.Remove([editor.Ground.KeyOf(Middle)])
            && editor.Ground.Height(Middle) == 10 && editor.Ground.ChangedCount == changed - 1
            && near.Y == 10.5, "A refused point didn't go back alone.");
        Require(editor.Reset() && editor.Ground.ChangedCount == 0 && !editor.Reset(),
            "Reset left sculpted ground.");
        project.History.Undo();
        Require(editor.Reload() && editor.Ground.ChangedCount == changed - 1,
            "Reset can't be undone.");

        // A stroke that changes no height adds no step, and no empty terrain objects.
        var bareDocument = MapProject.NewDocument("bare", "Bare", "c1");
        bareDocument.Remove("terrain");
        var bare = MapProject.Create(Path.Combine(root, "bare"), bareDocument);
        var tiny = new TerrainEditor(bare, Flat())
        {
            Settings = new BrushSettings(BrushMode.Raise, 30, 1)
        };
        tiny.Begin(Start);
        tiny.MoveTo(new Vector2(100, 100), 0.01);
        Require(!tiny.End() && !bare.History.CanUndo && !bare.Document.ContainsKey("terrain"),
            "A stroke that changed no height added an empty terrain object as a step.");

        // The objects follow the checked ground, in the stroke's own undo step.
        var checkedProject = ProjectOnGround(Path.Combine(root, "checked"));
        var checkedEditor = new TerrainEditor(checkedProject, Flat())
        {
            Settings = new BrushSettings(BrushMode.Raise, 30, 20)
        };
        var follower = checkedProject.Objects[0];
        PaintMiddle(checkedEditor);
        // The builder's checked ground has another height over the same place.
        var flat = Flat();
        var vertices = flat.Mesh.Vertices.ToArray();
        vertices[Middle] = vertices[Middle] with { Y = 15 };
        var checkedTerrain = flat with { Mesh = new MapMesh(vertices, flat.Mesh.Triangles) };
        // An export reads the saved project, so the objects wait until it's done.
        double beforeCheck = follower.Y;
        checkedEditor.UseChecked(checkedTerrain, mayMoveObjects: false);
        Require(follower.Y == beforeCheck, "An object moved while the project couldn't change.");
        checkedEditor.FollowChecked();
        Require(Math.Abs(follower.Y - 15.5) < 0.02, "An object didn't follow the checked ground.");
        checkedProject.History.Undo();
        Require(follower.Y == 10.5 && checkedEditor.Reload()
            && checkedEditor.Ground.ChangedCount == 0,
            "One undo didn't take the stroke and the follow of the objects back.");
        checkedProject.History.Redo();
        Require(Math.Abs(follower.Y - 15.5) < 0.02, "Redo didn't bring the checked ground back.");

        // A refused point with an object on it, followed by Remove, leaves the object on the
        // ground that is shown.
        var refusedProject = ProjectOnGround(Path.Combine(root, "refused"));
        var refusedEditor = new TerrainEditor(refusedProject, Flat())
        {
            Settings = new BrushSettings(BrushMode.Raise, 30, 20)
        };
        var onRefused = refusedProject.Objects[0];
        PaintMiddle(refusedEditor);
        refusedEditor.UseChecked(checkedTerrain);
        Require(refusedEditor.Remove([refusedEditor.Ground.KeyOf(Middle)]),
            "Removing the refused point failed.");
        Require(Math.Abs(onRefused.Y - 10.5) < 0.02,
            "Remove didn't leave the object on the shown ground.");
    }

    public static async Task RunPanelAsync(Application application, string root)
    {
        var project = ProjectOnGround(Path.Combine(root, "panel"));
        var editor = new TerrainEditor(project, Flat());
        var panel = new MapTerrainPanel();
        var answers = new List<TaskCompletionSource<(MapTerrainCheck, MapTerrain)>>();
        panel.CheckGround = (_, _) =>
        {
            answers.Add(new());
            return answers[^1].Task;
        };
        int checkedGrounds = 0;
        panel.TerrainChecked += _ => checkedGrounds++;
        panel.Show(editor);
        Require(answers.Count == 0, "The original ground was checked.");
        Require(panel.CheckText.Text == "This is the original ground.",
            "An unchanged ground doesn't say it is the original one.");

        void Stroke()
        {
            panel.Press(Start);
            panel.Paint(0.1);
            panel.Release();
        }
        Stroke();
        var first = panel.LastCheck;
        Stroke();
        Require(answers.Count == 2, "A stroke wasn't checked.");
        var key = editor.Ground.KeyOf(Middle);
        answers[0].SetResult((new MapTerrainCheck("", 1, [], []), Flat()));
        await first;
        Require(checkedGrounds == 0, "The answer for an older stroke was shown.");
        answers[1].SetResult((new MapTerrainCheck("", 1,
            [new MapTerrainRefusal("This ground is too narrow.", [key])], []), Flat()));
        await panel.LastCheck;
        Require(checkedGrounds == 1 && panel.RefusalList.Items.Count == 1
            && panel.RefusedPlaces.Count == 1 && panel.RemoveButton.Visibility == Visibility.Visible
            && panel.CheckText.Text.Contains("An export stops"),
            "A refused stroke isn't named, or isn't marked on the map.");

        // A stroke that changes nothing still ends with a check, so the panel doesn't hang on
        // "Checking…".
        int answersBefore = answers.Count;
        panel.Press(Start);
        panel.Paint(0);
        panel.Release();
        Require(answers.Count == answersBefore + 1,
            "A stroke that changed nothing didn't start a check again.");
        answers[^1].SetResult((new MapTerrainCheck("", 1, [], []), Flat()));
        await panel.LastCheck;

        // Undo takes an unfinished stroke back first, and says so.
        var section = new MapSection();
        var data = MapViewChecks.SlopeData(Path.Combine(root, "stroke-data"));
        section.MapView.LoadGround = (_, _, _) => Task.FromResult(data);
        section.TerrainPanel.CheckGround = (_, _) =>
            Task.FromResult((new MapTerrainCheck("", 1, [], []), data.Terrain));
        await section.UseProjectAsync(MapProject.Create(Path.Combine(root, "stroke-map"),
            MapProject.NewDocument("stroke", "Stroke", "c1")));
        section.LoadBaseInView();
        section.TerrainPanel.Press(new Vector3(90, 45, 10));
        section.TerrainPanel.Paint(0.1);
        Require(section.TerrainPanel.IsPainting, "The stroke didn't start.");
        section.UndoStep();
        Require(!section.TerrainPanel.IsPainting
            && section.Status.Text == "The brush stroke was taken back.",
            "Undo didn't take the unfinished stroke back.");
        section.Shutdown();

        double radius = panel.Settings.Radius;
        panel.ChangeRadius(larger: true);
        Require(panel.Settings.Radius > radius && editor.Settings == panel.Settings,
            "The brush keys don't change the brush.");
        Require(!panel.CancelStroke(), "Esc took back a stroke that had ended.");

        // The button was let go where no event tells of it, so the stroke ends by itself.
        panel.IsButtonHeld = () => false;
        panel.Press(Start);
        panel.Paint(0.1);
        await MapLoadoutChecks.WaitAsync(() => !panel.IsPainting);
        Require(!panel.IsPainting && answers.Count == 3, "A stroke goes on after the button is up.");
        panel.Stop();
    }
}
