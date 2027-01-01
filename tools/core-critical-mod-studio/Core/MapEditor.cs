using System.Numerics;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Selecting, placing and moving the objects of a map. The list, the map view and the inspector
/// share one editor, so they always show the same selection. It knows nothing of windows.
/// </summary>
public sealed class MapEditor
{
    public const double DuplicateOffset = 10;

    // A hand is never quite still, so a click must not count as a small move.
    private const double DragStartMetres = 0.5;

    // Rounding X and Z on a steep slope can raise the ground a little above the point clicked.
    private const double RoundingHeight = 0.5;

    // Heights are rounded to 0.1 m when an object is placed and to 0.01 m after sculpting, so a
    // difference below 0.06 m is that rounding, and not a height of the object's own.
    private const double StoodOnGroundTolerance = 0.06;

    private readonly List<MapObject> selection = [];
    private Vector3? dragStart;
    private Dictionary<MapObject, (double X, double Y, double Z)>? dragged;
    private int dragNumber;

    public MapEditor(MapProject project)
    {
        Project = project ?? throw new ArgumentNullException(nameof(project));
        project.Changed += OnProjectChanged;
    }

    public MapProject Project { get; }

    /// <summary>The loaded ground, or null over the plain grid.</summary>
    public MapGround? Ground { get; private set; }

    private MapFooting? footing;

    /// <summary>Takes the loaded ground, and the shapes that say how wide each object is.</summary>
    public void SetGround(MapGround? ground, IReadOnlyDictionary<string, MapMesh>? shapes = null)
    {
        Ground = ground;
        footing = ground is null ? null : new MapFooting(ground, shapes);
    }

    /// <summary>Where the game can hold scenery, or null when that isn't known.</summary>
    public MapArea? Area { get; set; }

    public IReadOnlyList<MapObject> Selection => selection;

    /// <summary>The type the next click places, or null while selecting.</summary>
    public string? PlacingType { get; private set; }

    public bool IsDragging => dragged is not null;

    public event Action? SelectionChanged;
    public event Action? PlacingChanged;

    /// <summary>Says why something wasn't done.</summary>
    public event Action<string>? Refused;

    public void Close() => Project.Changed -= OnProjectChanged;

    public void Select(IEnumerable<MapObject> objects)
    {
        var next = objects.Distinct().ToList();
        if (next.SequenceEqual(selection)) return;
        selection.Clear();
        selection.AddRange(next);
        Project.History.BreakMerge();
        SelectionChanged?.Invoke();
    }

    public void StartPlacing(string? type)
    {
        if (PlacingType == type) return;
        PlacingType = type;
        PlacingChanged?.Invoke();
    }

    /// <summary>Ends placing, or a drag, or else clears the selection: what Esc does.</summary>
    public void Cancel()
    {
        if (PlacingType is not null) StartPlacing(null);
        else if (dragged is not null) CancelDrag();
        else Select([]);
    }

    public void PointerDown(Vector3? ground, MapObject? item, bool addToSelection)
    {
        // The button can have been let go outside the window, where nobody saw the last drag end.
        PointerUp();
        if (PlacingType is { } type)
        {
            if (ground is not { } place)
                Refused?.Invoke("Point at the ground to place an object.");
            else if (Place(type, place) is not null && !addToSelection)
                StartPlacing(null);
            return;
        }
        if (item is null)
        {
            if (!addToSelection) Select([]);
            return;
        }
        if (addToSelection)
        {
            Select(selection.Contains(item)
                ? selection.Where(chosen => chosen != item) : [.. selection, item]);
            return;
        }
        // Pressing on one of several selected objects keeps them all, so they can be dragged.
        if (!selection.Contains(item)) Select([item]);
        dragStart = ground;
    }

    public void PointerMove(Vector3? ground)
    {
        if (dragStart is not { } start || ground is not { } now) return;
        double offsetX = now.X - start.X, offsetZ = now.Z - start.Z;
        if (dragged is null)
        {
            if (Math.Abs(offsetX) < DragStartMetres && Math.Abs(offsetZ) < DragStartMetres) return;
            dragged = selection.ToDictionary(item => item, item => (item.X, item.Y, item.Z));
            dragNumber++;
        }
        var places = dragged.ToDictionary(pair => pair.Key, pair =>
            (X: Rounded(pair.Value.X + offsetX), Z: Rounded(pair.Value.Z + offsetZ)));
        // The objects stop at the edge of the map together, so they keep their arrangement.
        if (places.Values.Any(place => !IsInside(place.X, place.Z))) return;
        Project.Move(places.ToDictionary(pair => pair.Key, pair =>
            (pair.Value.X, HeightFor(pair.Key, pair.Value.X, pair.Value.Z), pair.Value.Z)),
            $"drag:{dragNumber}");
    }

    public void PointerUp()
    {
        // A pointer that only passes over the map must not end the undo step of a typed text.
        if (dragged is not null) Project.History.BreakMerge();
        dragStart = null;
        dragged = null;
    }

    public MapObject? Place(string type, Vector3 ground)
    {
        double x = Rounded(ground.X), z = Rounded(ground.Z);
        if (!IsInside(x, z))
        {
            Refused?.Invoke("That is outside the area in which the game holds objects.");
            return null;
        }
        var described = MapObjectCatalog.Find(type);
        var asset = new JsonObject
        {
            [MapFields.AssetId] = Project.NewObjectId(type),
            [MapFields.AssetType] = type,
            [MapFields.Name] = type == "nav" ? NextNavName() : described.Name,
            [MapFields.X] = x,
            [MapFields.Y] = Rounded(
                footing?.HeightFor(type, x, z, 0, ground.Y + RoundingHeight) ?? ground.Y),
            [MapFields.Z] = z,
            [MapFields.YawDegrees] = 0.0,
            [MapFields.Faction] = described.Side,
            [MapFields.Health] = 100,
            [MapFields.IsObjective] = false
        };
        if (type.StartsWith("trig_", StringComparison.Ordinal))
        {
            asset[MapFields.TriggerRadius] = 40.0;
            asset[MapFields.TriggerAction] = type switch
            {
                "trig_evac" => "evac_complete",
                "trig_sensor" => "sound_alarm",
                "trig_minefield" => "minefield_detonate",
                _ => "spawn_ambush"
            };
        }
        var placed = Project.Add(asset, label: $"Place {described.Name}");
        Select([placed]);
        return placed;
    }

    public void DeleteSelection()
    {
        if (selection.Count > 0) Project.Remove(selection.ToList());
    }

    public void DuplicateSelection()
    {
        if (selection.Count == 0) return;
        // To the other side near the edge of the map, so a copy never lands outside it.
        foreach (var offset in new[] { DuplicateOffset, -DuplicateOffset })
        {
            if (!selection.All(item => IsInside(item.X + offset, item.Z + offset))) continue;
            Select(Project.Duplicate(selection.ToList(), offset, offset));
            return;
        }
        Refused?.Invoke("There is no room for the copies inside the map.");
    }

    /// <summary>Puts the selected objects on the ground, plus their height offset.</summary>
    public void SetOnGround() => SetOnGround(selection);

    public void SetOnGround(IReadOnlyCollection<MapObject> objects)
    {
        if (Ground is null)
        {
            Refused?.Invoke("The ground isn't loaded, so its height isn't known.");
            return;
        }
        var places = new Dictionary<MapObject, (double X, double Y, double Z)>();
        foreach (var item in objects)
        {
            if (footing!.HeightFor(item.AssetType, item.X, item.Z, item.YawDegrees) is { } height)
                places[item] = (item.X, Rounded(height + item.HeightOffset), item.Z);
        }
        if (places.Count < objects.Count)
            Refused?.Invoke($"{objects.Count - places.Count} of the objects stand beside the ground.");
        if (places.Count > 0) Project.Move(places);
    }

    /// <summary>Sets one coordinate of the selected objects. Returns why it can't, or null.</summary>
    public string? SetCoordinate(string field, double value)
    {
        if (!double.IsFinite(value)) return "Enter a number.";
        double rounded = Rounded(value);
        // Only the typed coordinate counts, or an object that is outside both ways couldn't be
        // brought back.
        bool isInside = Area is not { } area || field switch
        {
            MapFields.X => rounded >= area.MinX && rounded <= area.MaxX,
            MapFields.Z => rounded >= area.MinZ && rounded <= area.MaxZ,
            _ => true
        };
        if (!isInside) return $"The game holds objects from {Describe(field)}.";
        Project.SetField(selection.ToList(), field, rounded, "Move");
        return null;
    }

    /// <summary>
    /// Turns the selected objects. One that stood on the ground still does, although its corners
    /// are now elsewhere. One that was put at another height keeps that height.
    /// </summary>
    public void SetYaw(double degrees)
    {
        var edits = new List<(JsonObject, string, JsonNode?)>();
        foreach (var item in selection)
        {
            bool stoodOnGround =
                Math.Abs(HeightFor(item, item.X, item.Z) - item.Y) < StoodOnGroundTolerance;
            edits.Add((item.Node, MapFields.YawDegrees, degrees));
            if (stoodOnGround && footing?.HeightFor(
                item.AssetType, item.X, item.Z, degrees) is { } height)
                edits.Add((item.Node, MapFields.Y, Rounded(height + item.HeightOffset)));
        }
        Project.EditFields("Turn", mergeKey: null, edits);
    }

    /// <summary>Changes how high the selected objects stand above the ground.</summary>
    public void SetHeightOffset(double offset)
    {
        var edits = new List<(JsonObject, string, JsonNode?)>();
        foreach (var item in selection)
        {
            edits.Add((item.Node, MapFields.Y, Rounded(item.Y + offset - item.HeightOffset)));
            edits.Add((item.Node, MapFields.HeightOffset, offset));
        }
        Project.EditFields("Change height", mergeKey: null, edits);
    }

    /// <summary>Objects outside the area in which the game can hold them.</summary>
    public IEnumerable<MapObject> OutsideArea() =>
        Project.Objects.Where(item => !IsInside(item.X, item.Z));

    private string Describe(string field)
    {
        var area = Area!;
        return field == MapFields.X
            ? $"X {area.MinX:F0} to {area.MaxX:F0}" : $"Z {area.MinZ:F0} to {area.MaxZ:F0}";
    }

    private bool IsInside(double x, double z) => Area?.Contains(x, z) ?? true;

    private double HeightFor(MapObject item, double x, double z) =>
        footing?.HeightFor(item.AssetType, x, z, item.YawDegrees) is { } height
            ? Rounded(height + item.HeightOffset) : item.Y;

    private void CancelDrag()
    {
        // A drag back to the same place can still have put the object on the ground.
        bool moved = dragged!.Any(
            pair => (pair.Key.X, pair.Key.Y, pair.Key.Z) != pair.Value);
        PointerUp();
        if (moved) Project.History.Undo();
    }

    // The game has spoken names for the first five.
    private string NextNavName()
    {
        string[] spoken = ["Able", "Baker", "Charlie", "Dog", "Echo"];
        var used = Project.Objects.Where(item => item.IsNav)
            .Select(item => item.Name).ToHashSet(StringComparer.OrdinalIgnoreCase);
        for (int number = 1; ; number++)
        {
            var name = number <= spoken.Length ? spoken[number - 1] : $"Nav {number}";
            if (used.Add(name)) return name;
        }
    }

    private void OnProjectChanged()
    {
        // Undo and delete can take a selected object away.
        var present = Project.Objects.ToHashSet();
        if (dragged?.Keys.All(present.Contains) == false) PointerUp();
        if (selection.All(present.Contains)) return;
        Select(selection.Where(present.Contains).ToList());
    }

    // To 0.1 m, as the browser Studio stores positions.
    private static double Rounded(double value) => Math.Round(value, 1);
}
