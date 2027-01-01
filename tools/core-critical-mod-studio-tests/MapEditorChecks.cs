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
        // The builder can also place tripod turrets, which the browser never offered.
        var expected = browser.Concat(builder).Append("turret_tripod").ToHashSet();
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
            && MapObjectCatalog.WhyNotInGame("mech_thor", "c1", support, 0) is not null,
            "The palette is wrong about what the game can place.");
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
            Ground = ground,
            Area = new MapArea(0, 100, 0, 100)
        };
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

        editor.Ground = null;
        editor.Area = null;
        editor.Select([bunker]);
        refusal = null;
        editor.SetOnGround();
        Require(refusal is not null, "Set on ground worked without any ground.");
        editor.Close();
    }
}
