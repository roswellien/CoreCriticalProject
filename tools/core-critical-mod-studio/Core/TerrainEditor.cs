using System.Numerics;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Sculpts the ground of one map project. A whole stroke is one undo step, which also moves the
/// objects that stand on ground that moved, so that they keep their height above it.
/// </summary>
public sealed class TerrainEditor
{
    private const string TerrainField = "terrain";
    // A smaller change of the ground under an object is rounding, and not worth a step.
    private const double SmallestObjectMove = 0.01;
    private const double SmallestBridgeGap = 1;

    private readonly MapGround surface;
    private readonly MapFooting footing;
    private BrushStroke? stroke;
    private IReadOnlyList<(MapObject Item, double Ground)> standing = [];
    private JsonNode? shown;

    /// <param name="shapes">Says how wide each object is, so its whole base follows.</param>
    public TerrainEditor(MapProject project, MapTerrain terrain,
        IReadOnlyDictionary<string, MapMesh>? shapes = null)
    {
        Project = project;
        Terrain = terrain;
        Ground = new SculptGround(terrain);
        surface = new MapGround(terrain.Mesh);
        footing = new MapFooting(surface, shapes);
        Reload();
    }

    public MapProject Project { get; }

    /// <summary>The original ground of the base.</summary>
    public MapTerrain Terrain { get; }
    public SculptGround Ground { get; }
    public BrushSettings Settings { get; set; } = new(BrushMode.Raise, 60, 15);
    public bool IsPainting => stroke is not null;

    /// <summary>The ground as it is now, with the original's triangles and textures.</summary>
    public MapTerrain CurrentTerrain => Terrain with { Mesh = Ground.CurrentMesh() };

    /// <summary>Reads the project's heights again. Returns false when they haven't changed.</summary>
    public bool Reload()
    {
        var saved = SavedHeights;
        if (shown is not null && JsonNode.DeepEquals(shown, saved ?? [])) return false;
        shown = saved?.DeepClone() ?? new JsonObject();
        stroke = null;
        Ground.Load(saved);
        ShowOnSurface(Enumerable.Range(0, Ground.Count));
        return true;
    }

    public void Begin(Vector3 place)
    {
        if (IsPainting) return;
        standing = GroundUnderObjects();
        stroke = new BrushStroke(Ground, Settings, place);
    }

    /// <summary>Paints for the time that has passed. Gives the points that moved.</summary>
    public IReadOnlyCollection<int> MoveTo(Vector2 place, double seconds)
    {
        if (stroke is null) return [];
        var moved = stroke.MoveTo(place, seconds);
        ShowOnSurface(moved);
        return moved;
    }

    /// <summary>Ends the stroke as one undo step. Returns false when nothing moved.</summary>
    public bool End()
    {
        if (stroke is null) return false;
        var touched = stroke.Finish();
        stroke = null;
        if (touched.Count == 0) return false;
        ShowOnSurface(touched);
        return Store("Sculpt the ground", standing);
    }

    /// <summary>Takes the unfinished stroke back.</summary>
    public void CancelStroke()
    {
        if (stroke is null) return;
        stroke = null;
        Ground.Load(SavedHeights);
        ShowOnSurface(Enumerable.Range(0, Ground.Count));
    }

    /// <summary>Gives the whole ground its original heights, and drops keys that match nothing.</summary>
    public bool Reset() => Restore("Reset the ground", SavedHeights?.Select(pair => pair.Key).ToList()
        ?? []);

    /// <summary>Takes out some saved heights, such as the ones the builder refused.</summary>
    public bool Remove(IReadOnlyCollection<string> keys) => Restore("Remove ground heights", keys);

    private bool Restore(string label, IReadOnlyCollection<string> keys)
    {
        if (IsPainting || SavedHeights is not { } saved || keys.Count == 0) return false;
        var before = GroundUnderObjects();
        var left = (JsonObject)saved.DeepClone();
        // A point can be saved under another spelling of its key than the one that was refused.
        var points = keys.SelectMany(Ground.PointsOf).ToHashSet();
        foreach (var key in saved.Select(pair => pair.Key))
        {
            if (keys.Contains(key) || Ground.PointsOf(key).Any(points.Contains)) left.Remove(key);
        }
        Ground.Load(left);
        ShowOnSurface(Enumerable.Range(0, Ground.Count));
        return Store(label, before);
    }

    private JsonObject? SavedHeights =>
        (Project.Document[TerrainField] as JsonObject)?[SculptGround.HeightsField] as JsonObject;

    private bool Store(string label, IReadOnlyList<(MapObject Item, double Ground)> before)
    {
        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>();
        var document = Project.Document;
        var terrain = document[TerrainField] as JsonObject;
        if (terrain is null) edits.Add((document, TerrainField, terrain = []));
        var saved = terrain[SculptGround.HeightsField] as JsonObject;
        var next = Ground.ToJson(saved);
        // Only the keys that changed go into the step, because a large map has thousands.
        if (saved is null) edits.Add((terrain, SculptGround.HeightsField, saved = []));
        foreach (var key in saved.Select(pair => pair.Key).Where(key => !next.ContainsKey(key)))
            edits.Add((saved, key, null));
        foreach (var (key, value) in next)
        {
            if (!JsonNode.DeepEquals(saved[key], value)) edits.Add((saved, key, value!.DeepClone()));
        }
        if (edits.Count == 0) return false;
        foreach (var (item, height) in before)
        {
            double change = (GroundUnder(item, height) ?? height) - height;
            if (Math.Abs(change) >= SmallestObjectMove)
                edits.Add((item.Node, MapFields.Y, JsonValue.Create(
                    Math.Round(item.Y + change, 2))));
        }
        // Set first, so the project's own notice of this step doesn't read it all back.
        shown = next;
        Project.EditFields(label, null, edits);
        return true;
    }

    // Objects beside the ground are left out, because nothing under them can move.
    private List<(MapObject Item, double Ground)> GroundUnderObjects()
    {
        var found = new List<(MapObject, double)>();
        foreach (var item in Project.Objects)
        {
            if (GroundUnder(item, item.Y) is { } height) found.Add((item, height));
        }
        return found;
    }

    // An object under a bridge belongs to the ground below it, also after that ground rose. The
    // middle between the two tells them apart. Elsewhere there is only one ground.
    private double? GroundUnder(MapObject item, double near)
    {
        if (surface.HeightAt(item.X, item.Z) is not { } top) return null;
        double belowBridge = top - SmallestBridgeGap;
        bool isBelow = surface.HeightAt(item.X, item.Z, belowBridge) is { } lower
            && near < (top + lower) / 2;
        return footing.HeightFor(item.AssetType, item.X, item.Z, item.YawDegrees,
            isBelow ? belowBridge : null);
    }

    private void ShowOnSurface(IEnumerable<int> points)
    {
        foreach (int point in points) surface.SetHeight(point, (float)Ground.Height(point));
    }
}
