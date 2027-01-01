using System.IO;
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using CoreCriticalModStudio.Core;

internal static class MapEditorChecks
{
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    /// <summary>The palette holds the browser's types and every type the builder names.</summary>
    public static void RunCatalog([CallerFilePath] string thisFile = "")
    {
        var modTools = Path.GetFullPath(Path.Combine(
            Path.GetDirectoryName(thisFile)!, "..", "..", "games", "mw3", "mod-tools"));
        var known = MapObjectCatalog.All.Select(type => type.Id).ToHashSet();
        Require(known.Count == MapObjectCatalog.All.Count, "The palette lists a type twice.");
        Require(MapObjectCatalog.All.All(type => MapObjectCatalog.Categories.Contains(type.Category)),
            "A palette type has a category the palette doesn't show.");

        var page = File.ReadAllText(Path.Combine(modTools, "editor", "web", "index.html"));
        var browser = Regex.Matches(page, "class=\"asset-card\" data-type=\"(\\w+)\"")
            .Select(match => match.Groups[1].Value).ToHashSet();
        var support = MapSupport.LoadFile(
            Path.Combine(modTools, "editor", "core", "map_support.json"));
        var builder = support.ObjectsByBase.Values.SelectMany(counts => counts.Keys);
        var loadout = File.ReadAllText(Path.Combine(modTools, "editor", "core", "map_loadout.py"));
        int rosterStart = loadout.IndexOf("MECH_ROSTER = ", StringComparison.Ordinal);
        int rosterEnd = loadout.IndexOf(".split()", rosterStart, StringComparison.Ordinal);
        var mechs = Regex.Matches(loadout[rosterStart..rosterEnd], "(\\w+):[12]")
            .Select(match => "mech_" + match.Groups[1].Value)
            .Where(type => type != "mech_elemental").ToList();
        Require(mechs.Count == 18, "The game's mechs were not read.");
        // The mechs the game has are exactly the roster's, and every other mech_* says so.
        Require(mechs.ToHashSet().SetEquals(MapObjectCatalog.GameMechs),
            "The game's mechs differ from the roster's: " + string.Join(", ",
                mechs.ToHashSet().Except(MapObjectCatalog.GameMechs)
                    .Concat(MapObjectCatalog.GameMechs.Except(mechs))));
        foreach (var notInGame in new[] { "mech_dragonfly", "mech_marauder", "mech_ghost" })
            Require(MapObjectCatalog.WhyNotInGame(notInGame, "c1", support, 0)
                == "The game has no such mech.",
                $"{notInGame} isn't labelled as a mech the game doesn't have.");
        // The builder can also place tripod turrets, which the browser never offered.
        var expected = browser.Concat(builder).Concat(mechs).Append("turret_tripod").ToHashSet();
        Require(browser.Count > 30 && known.SetEquals(expected),
            "The palette differs from the browser's and the builder's types: "
            + string.Join(", ", known.Except(expected).Concat(expected.Except(known))));

        // The real table has no limits for single types now, so this copy gets one.
        var table = JsonNode.Parse(File.ReadAllText(
            Path.Combine(modTools, "editor", "core", "map_support.json")))!;
        table["objects"]!["c1"]!["bunker"] = 3;
        support = MapSupport.Parse(table.ToJsonString());
        Require(MapObjectCatalog.WhyNotInGame("bunker", "c1", support, 0) is null
            && MapObjectCatalog.WhyNotInGame("bunker", "c1", support, 3) is not null
            && MapObjectCatalog.WhyNotInGame("bunker", "c1", support, 0, 200) is not null
            && MapObjectCatalog.WhyNotInGame("bunker", "c2", support, 0) is not null
            && mechs.All(type => MapObjectCatalog.WhyNotInGame(type, "c2", support, 0) is null)
            && MapObjectCatalog.WhyNotInGame("mech_marauder", "c1", support, 0) is not null,
            "The palette is wrong about what the game can place.");

        int most = MapObjectCatalog.MostEnemies;
        Require(File.ReadAllText(Path.Combine(modTools, "editor", "core", "map_enemies.py"))
                .Contains($"MAX_ENEMIES = {most}\n"),
            "The most enemies of a map changed in the map tools.");
        string? Another(int enemiesPlaced) => MapObjectCatalog.WhyNotInGame(
            "mech_thor", "c1", support, 0, allPlaced: 200, enemiesPlaced: enemiesPlaced);
        Require(Another(most - 1) is null && Another(most) is not null,
            "The limits of enemies and of other objects are mixed up.");
    }

    /// <summary>No corner of a base may hang in the air, however the object is turned.</summary>
    public static void RunFooting(string root)
    {
        var project = MapProject.Create(
            Path.Combine(root, "footing"), MapProject.NewDocument("footing_map", "Footing", "c1"));
        // A slope of 1 in 10: the height is a tenth of X.
        var slope = new MapGround(new MapMesh(
            [new(0, 0, 0), new(100, 10, 0), new(0, 0, 100), new(100, 10, 100)],
            [0, 1, 2, 1, 3, 2]));
        // 20 metres square with its origin at one edge, like the game's factory, and with a part
        // below the base that must not count.
        MapMesh Building(float height) => new(
            [new(-10, 0, 0), new(10, 0, 0), new(-10, 0, -20), new(10, 0, -20),
                new(0, height, -10), new(0, -3, -10)],
            [0, 1, 2, 1, 3, 2]);
        var shapes = new Dictionary<string, MapMesh>
        {
            ["factory"] = Building(40), ["crate"] = Building(1)
        };
        var editor = new MapEditor(project);
        editor.SetGround(slope, shapes);
        var factory = editor.Place("factory", new Vector3(50, 5, 50))!;
        Require(factory.Y == 4, $"The lower corners hang in the air at {factory.Y}.");
        editor.SetYaw(90);
        Require(factory is { Y: 3, YawDegrees: 90 }, $"Turned, it stands at {factory.Y}.");
        project.History.Undo();
        Require(factory is { Y: 4, YawDegrees: 0 }, "A turn isn't one undo step.");
        editor.SetCoordinate(MapFields.Y, 30);
        editor.SetYaw(90);
        Require(factory.Y == 30, "A turn moved an object that was put at its own height.");
        var crate = editor.Place("crate", new Vector3(50, 5, 50))!;
        Require(crate.Y == 4.5, "A low object was sunk by more than half.");
        var bunker = editor.Place("bunker", new Vector3(50, 5, 50))!;
        Require(bunker.Y == 5, "An object without a known shape isn't on the ground.");
        editor.Close();
    }

    /// <summary>The demo map starts with its outpost in view.</summary>
    public static void RunDemoMap([CallerFilePath] string thisFile = "")
    {
        var file = Path.GetFullPath(Path.Combine(Path.GetDirectoryName(thisFile)!, "..", "..",
            "games", "mw3", "mod-tools", "templates", "map-demo", "project.json"));
        var demo = JsonNode.Parse(File.ReadAllText(file))!["assets"]!.AsArray();
        Vector2 PlaceOf(JsonNode item) => new((float)item["x"]!, (float)item["z"]!);
        var start = demo.Single(item => (string)item!["asset_type"]! == "spawn")!;
        var enemies = demo.Where(item => (string?)item!["faction"] == "enemy").ToList();
        var middle = enemies.Aggregate(Vector2.Zero, (sum, item) => sum + PlaceOf(item!))
            / enemies.Count;
        double turn = (double)start["yaw_deg"]! * Math.PI / 180;
        // Without a turn a mech faces -Z.
        var forward = new Vector2((float)-Math.Sin(turn), (float)-Math.Cos(turn));
        var towards = Vector2.Normalize(middle - PlaceOf(start));
        Require(Vector2.Dot(forward, towards) > 0.9, "The demo map starts facing away.");
    }

    public static void RunEditing(string root)
    {
        var project = MapProject.Create(
            Path.Combine(root, "map"), MapProject.NewDocument("edit_map", "Edit", "c1"));
        // A slope of 1 in 10 towards the east: the height is a tenth of X.
        var ground = new MapGround(new MapMesh(
            [new(0, 0, 0), new(100, 10, 0), new(0, 0, 100), new(100, 10, 100)],
            [0, 1, 2, 1, 3, 2]));
        var editor = new MapEditor(project)
        {
            Area = new MapArea(0, 100, 0, 100)
        };
        editor.SetGround(ground);
        string? refusal = null;
        editor.Refused += message => refusal = message;
        Vector3 At(float x, float z) => new(x, x / 10, z);

        editor.StartPlacing("bunker");
        editor.PointerDown(At(20, 20), null, addToSelection: false);
        var bunker = editor.Selection.Single();
        Require(bunker is { X: 20, Z: 20, Y: 2, Faction: "enemy", IsObjective: false }
            && editor.PlacingType is null, "A click didn't place one object on the ground.");
        editor.StartPlacing("nav");
        editor.PointerDown(At(30, 30), null, addToSelection: true);
        editor.PointerDown(At(40, 40), null, addToSelection: true);
        Require(editor.PlacingType == "nav"
            && project.Objects.Where(item => item.IsNav).Select(item => item.Name)
                .SequenceEqual(["Able", "Baker"]),
            "Shift didn't keep placing, or the nav points have the wrong names.");
        editor.PointerDown(new Vector3(150, 0, 20), null, addToSelection: false);
        Require(refusal is not null && project.Objects.Count == 3,
            "An object was placed outside the map.");
        editor.Cancel();
        Require(editor.PlacingType is null, "Esc didn't end placing.");

        // A drag is one undo step, follows the ground and stops at the edge.
        var nav = project.Objects.First(item => item.IsNav);
        editor.Select([bunker, nav]);
        editor.PointerDown(At(20, 20), bunker, addToSelection: false);
        Require(editor.Selection.Count == 2, "Pressing on a selected object dropped the others.");
        editor.PointerMove(At(20.2f, 20));
        Require(!editor.IsDragging, "A still hand started a drag.");
        editor.PointerMove(At(35, 20));
        editor.PointerMove(At(50, 25));
        editor.PointerMove(At(95, 25));
        editor.PointerUp();
        Require(bunker is { X: 50, Z: 25, Y: 5 } && nav is { X: 60, Z: 35, Y: 6 },
            "A drag went past the edge, left the ground or broke the arrangement.");
        project.History.Undo();
        Require(bunker is { X: 20, Z: 20, Y: 2 } && nav.X == 30, "A drag isn't one undo step.");
        editor.PointerDown(At(20, 20), bunker, addToSelection: false);
        editor.PointerMove(At(40, 20));
        editor.Cancel();
        Require(bunker.X == 20 && !editor.IsDragging, "Esc didn't put the dragged object back.");

        // Also an object that stood above the ground, when the pointer is back where it began.
        editor.SetCoordinate(MapFields.Y, 30);
        editor.PointerDown(At(20, 20), bunker, addToSelection: false);
        editor.PointerMove(At(40, 20));
        editor.PointerMove(At(20, 20));
        editor.Cancel();
        Require(bunker is { X: 20, Y: 30 }, "Esc left a dragged object on the ground.");
        project.History.Undo();

        // Delete works while the mouse button is still down.
        editor.PointerDown(At(20, 20), bunker, addToSelection: false);
        editor.PointerMove(At(40, 20));
        editor.DeleteSelection();
        editor.PointerMove(At(45, 20));
        editor.PointerUp();
        Require(!editor.IsDragging && !project.Objects.Contains(bunker),
            "A drag went on with a deleted object.");
        project.History.Undo();
        project.History.Undo();
        bunker = project.Objects.Single(item => item.AssetId == bunker.AssetId);
        nav = project.Objects.First(item => item.IsNav);

        // A pointer that passes over the map doesn't split what is being typed elsewhere.
        project.SetField([bunker], MapFields.Name, "A", "Rename", "typing");
        editor.PointerUp();
        project.SetField([bunker], MapFields.Name, "AB", "Rename", "typing");
        project.History.Undo();
        Require(bunker.Name != "A", "A passing pointer split an undo step.");

        // An object that is outside both ways comes back one number at a time.
        project.Move(new Dictionary<MapObject, (double, double, double)>
            { [bunker] = (500, 2, 500) });
        editor.Select([bunker]);
        Require(editor.SetCoordinate(MapFields.X, 20) is null
            && editor.SetCoordinate(MapFields.Z, 20) is null && bunker is { X: 20, Z: 20 },
            "An object outside the map can't be brought back by typing.");
        project.History.Undo();
        project.History.Undo();
        project.History.Undo();

        editor.Select([bunker]);
        editor.SetHeightOffset(3);
        Require(bunker is { Y: 5, HeightOffset: 3 }, "A height offset didn't raise the object.");
        Require(editor.SetCoordinate(MapFields.X, 500) is not null && bunker.X == 20,
            "A typed position outside the map was taken.");
        Require(editor.SetCoordinate(MapFields.X, double.NaN) is not null,
            "A position that isn't a number was taken.");
        Require(editor.SetCoordinate(MapFields.X, 60) is null && bunker is { X: 60, Y: 5 },
            "A typed position wasn't taken, or changed the height too.");
        editor.SetOnGround();
        Require(bunker.Y == 9, "Set on ground ignored the ground or the height offset.");

        editor.SetCoordinate(MapFields.X, 95);
        editor.DuplicateSelection();
        var copy = editor.Selection.Single();
        Require(copy != bunker && copy.AssetId != bunker.AssetId && copy is { X: 85, Z: 10 },
            "A copy near the edge landed outside, kept the ID or isn't selected.");
        project.History.Undo();
        Require(editor.Selection.Count == 0, "An object that is gone stays selected.");

        editor.Select([bunker, nav]);
        editor.DeleteSelection();
        Require(project.Objects.Count == 1 && editor.Selection.Count == 0, "Delete failed.");
        project.History.Undo();
        Require(project.Objects.Count == 3 && project.Objects[0] == bunker,
            "Undo didn't put deleted objects back in place.");

        editor.SetGround(null);
        editor.Area = null;
        editor.Select([bunker]);
        refusal = null;
        editor.SetOnGround();
        Require(refusal is not null, "Set on ground worked without any ground.");
        editor.Close();
    }
}
