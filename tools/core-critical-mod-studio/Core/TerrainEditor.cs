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
    private readonly IReadOnlyDictionary<string, MapMesh>? shapes;
    // The ground the builder checked, with the same shapes. Null when no check ran since the
    // heights last changed.
    private MapGround? checkedSurface;
    private MapFooting? checkedFooting;
    private BrushStroke? stroke;
    private IReadOnlyList<(MapObject Item, double Ground)> standing = [];
    // The objects the last stored step measured, which follow the checked ground.
    private List<MapObject> followers = [];
    private string? strokeLabel;
    private string? strokeMergeKey;
    private int strokeNumber;
    private JsonNode? shown;

    /// <param name="shapes">Says how wide each object is, so its whole base follows.</param>
    public TerrainEditor(MapProject project, MapTerrain terrain,
        IReadOnlyDictionary<string, MapMesh>? shapes = null)
    {
        Project = project;
        Terrain = terrain;
        this.shapes = shapes;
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
        // Another set of heights means the last check is no longer about them.
        followers = [];
        checkedSurface = null;
        checkedFooting = null;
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
        var document = Project.Document;
        var terrain = document[TerrainField] as JsonObject;
        var saved = terrain?[SculptGround.HeightsField] as JsonObject;
        var next = Ground.ToJson(saved);
        // Compare first, then build the edits: a stroke that changes no height must not add an
        // empty "terrain" or "height_modifications" object as an undo step.
        var changedKeys = new List<(string Key, JsonNode? Value)>();
        foreach (var key in saved?.Select(pair => pair.Key)
            .Where(key => !next.ContainsKey(key)) ?? [])
            changedKeys.Add((key, null));
        foreach (var (key, value) in next)
        {
            if (saved is null || !JsonNode.DeepEquals(saved[key], value))
                changedKeys.Add((key, value!.DeepClone()));
        }
        if (changedKeys.Count == 0) return false;
        // An object that is gone since it was measured is left out.
        var present = Project.Objects.ToHashSet();
        var objectEdits = new List<(JsonObject Owner, string Key, JsonNode? Value)>();
        foreach (var (item, height) in before)
        {
            if (!present.Contains(item)) continue;
            double change = (GroundUnder(item, height, surface, footing) ?? height) - height;
            if (Math.Abs(change) >= SmallestObjectMove)
                objectEdits.Add((item.Node, MapFields.Y, JsonValue.Create(
                    Math.Round(item.Y + change, 2))));
        }
        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>();
        if (terrain is null) edits.Add((document, TerrainField, terrain = []));
        if (saved is null) edits.Add((terrain!, SculptGround.HeightsField, saved = []));
        foreach (var (key, value) in changedKeys) edits.Add((saved!, key, value));
        edits.AddRange(objectEdits);
        // Set first, so the project's own notice of this step doesn't read it all back.
        shown = next;
        // A new merge key per stroke, so the check's move of the objects joins this step.
        strokeLabel = label;
        strokeMergeKey = $"sculpt:{++strokeNumber}";
        followers = [.. before.Where(pair => present.Contains(pair.Item))
            .Select(pair => pair.Item)];
        // The heights changed, so the last check is no longer about them.
        checkedSurface = null;
        checkedFooting = null;
        Project.EditFields(label, strokeMergeKey, edits);
        return true;
    }

    /// <summary>
    /// Takes over the ground the builder checked: it is the one the game would have, so the
    /// objects the last step moved follow it.
    /// </summary>
    /// <param name="mayMoveObjects">
    /// False while the project can't change. <see cref="FollowChecked"/> moves them later.
    /// </param>
    public void UseChecked(MapTerrain terrain, bool mayMoveObjects = true)
    {
        ArgumentNullException.ThrowIfNull(terrain);
        checkedSurface = new MapGround(terrain.Mesh);
        checkedFooting = new MapFooting(checkedSurface, shapes);
        if (mayMoveObjects) FollowChecked();
    }

    /// <summary>
    /// Moves the objects of the last step onto the checked ground, in that step's undo when it can.
    /// </summary>
    public void FollowChecked()
    {
        if (checkedSurface is null) return;
        var moved = followers;
        followers = [];
        if (moved.Count == 0 || strokeMergeKey is null) return;
        // An edit now would delete what can be redone, so the objects stay where the step put them.
        if (Project.History.CanRedo) return;
        var present = Project.Objects.ToHashSet();
        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>();
        foreach (var item in moved)
        {
            if (!present.Contains(item)) continue;
            double onChecked = GroundUnder(item, item.Y, checkedSurface, checkedFooting!) ?? item.Y;
            double onSurface = GroundUnder(item, item.Y, surface, footing) ?? item.Y;
            double change = onChecked - onSurface;
            if (Math.Abs(change) >= SmallestObjectMove)
                edits.Add((item.Node, MapFields.Y, JsonValue.Create(
                    Math.Round(item.Y + change, 2))));
        }
        if (edits.Count == 0) return;
        // The same label and merge key as the step, so this is still one undo step.
        Project.EditFields(strokeLabel!, strokeMergeKey, edits);
    }

    /// <summary>The checked ground's height at a place, when one was checked, else null.</summary>
    public double? CheckedHeightAt(double x, double z) => checkedSurface?.HeightAt(x, z);

    // Objects beside the ground are left out, because nothing under them can move. Before a
    // stroke, Reset and Remove they are measured on the checked ground when there is one.
    private List<(MapObject Item, double Ground)> GroundUnderObjects()
    {
        var (ground, onFooting) = checkedSurface is { } checkedGround
            ? (checkedGround, checkedFooting!)
            : (surface, footing);
        var found = new List<(MapObject, double)>();
        foreach (var item in Project.Objects)
        {
            if (GroundUnder(item, item.Y, ground, onFooting) is { } height) found.Add((item, height));
        }
        return found;
    }

    // An object under a bridge belongs to the ground below it, also after that ground rose. The
    // middle between the two tells them apart. Elsewhere there is only one ground.
    private static double? GroundUnder(
        MapObject item, double near, MapGround ground, MapFooting onFooting)
    {
        if (ground.HeightAt(item.X, item.Z) is not { } top) return null;
        double belowBridge = top - SmallestBridgeGap;
        bool isBelow = ground.HeightAt(item.X, item.Z, belowBridge) is { } lower
            && near < (top + lower) / 2;
        return onFooting.HeightFor(item.AssetType, item.X, item.Z, item.YawDegrees,
            isBelow ? belowBridge : null);
    }

    private void ShowOnSurface(IEnumerable<int> points)
    {
        foreach (int point in points) surface.SetHeight(point, (float)Ground.Height(point));
    }
}
