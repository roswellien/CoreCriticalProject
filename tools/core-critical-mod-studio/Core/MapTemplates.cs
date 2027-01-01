using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// One authored starting object placed relative to a base operation's centre when creating a new
/// map from a template.
/// </summary>
public sealed record MapTemplateObject(
    string AssetType,
    string Name,
    double OffsetX,
    double OffsetZ,
    double YawDegrees,
    string Faction);

/// <summary>Authored starting layout offered by the New Map dialog.</summary>
public sealed class MapTemplate
{
    public MapTemplate(
        string id,
        string title,
        string description,
        IReadOnlyList<MapTemplateObject> objects)
    {
        Id = id;
        Title = title;
        Description = description;
        Objects = objects;
        var counts = new Dictionary<string, int>(StringComparer.Ordinal);
        foreach (var item in objects)
            counts[item.AssetType] = counts.TryGetValue(item.AssetType, out var n) ? n + 1 : 1;
        CountsByType = counts;
    }

    public string Id { get; }
    public string Title { get; }
    public string Description { get; }
    public IReadOnlyList<MapTemplateObject> Objects { get; }
    public IReadOnlyDictionary<string, int> CountsByType { get; }
}

/// <summary>
/// Starting layouts for new maps and the world-space centre each base places them around.
/// </summary>
public static class MapTemplates
{
    // Only c1 has a known centre: the midpoint of the X/Z extents ([-470, -300] and
    // [-2060, -1600]) of the objects in tests/fixtures/map-pack/c1-two-map-a/project.json,
    // which keeps template objects on flat c1 terrain. A base without a known centre gets
    // null from CentreForBase, and its layouts are not offered.
    private static readonly Dictionary<string, (double X, double Z)> BaseCentres =
        new(StringComparer.Ordinal)
        {
            ["c1"] = (-385.0, -1830.0)
        };

    // No name has a compass word, because north isn't the same side on every base.
    public static readonly MapTemplate Blank = new(
        "blank",
        "Blank",
        "Empty map with no starting objects.",
        Array.Empty<MapTemplateObject>());

    public static readonly MapTemplate Outpost = new(
        "outpost",
        "Outpost",
        "A bunker, two repair stations and two SRM turrets.",
        [
            new MapTemplateObject("bunker", "Command Bunker", 0.0, 0.0, 0.0, "enemy"),
            new MapTemplateObject(
                "repair_station", "Repair Station 1", -45.0, 25.0, 90.0, "neutral"),
            new MapTemplateObject(
                "repair_station", "Repair Station 2", 45.0, 25.0, 270.0, "neutral"),
            new MapTemplateObject(
                "turret_srm", "SRM Turret 1", -35.0, -35.0, 45.0, "enemy"),
            new MapTemplateObject(
                "turret_srm", "SRM Turret 2", 35.0, -35.0, 315.0, "enemy")
        ]);

    public static readonly MapTemplate Skirmish = new(
        "skirmish",
        "Skirmish",
        "Six SRM turrets, two city buildings and a factory.",
        [
            new MapTemplateObject("factory", "Industrial Factory", 0.0, -40.0, 180.0, "enemy"),
            new MapTemplateObject("city_building", "City Block 1", -60.0, 20.0, 0.0, "neutral"),
            new MapTemplateObject("city_building", "City Block 2", 60.0, 20.0, 90.0, "neutral"),
            new MapTemplateObject(
                "turret_srm", "SRM Turret 1", -50.0, -60.0, 45.0, "enemy"),
            new MapTemplateObject(
                "turret_srm", "SRM Turret 2", 50.0, -60.0, 315.0, "enemy"),
            new MapTemplateObject(
                "turret_srm", "SRM Turret 3", -85.0, -10.0, 90.0, "enemy"),
            new MapTemplateObject(
                "turret_srm", "SRM Turret 4", 85.0, -10.0, 270.0, "enemy"),
            new MapTemplateObject(
                "turret_srm", "SRM Turret 5", -45.0, 65.0, 135.0, "enemy"),
            new MapTemplateObject(
                "turret_srm", "SRM Turret 6", 45.0, 65.0, 225.0, "enemy")
        ]);

    public static readonly IReadOnlyList<MapTemplate> All = [Blank, Outpost, Skirmish];

    /// <summary>
    /// The world-space centre a base places starting objects around, or null when the base has
    /// no known centre yet.
    /// </summary>
    public static (double X, double Z)? CentreForBase(string baseOperation)
    {
        var resolved = MapBases.ResolveAlias(baseOperation) ?? baseOperation;
        return BaseCentres.TryGetValue(resolved, out var centre) ? centre : null;
    }

    public static string? AvailabilityReason(
        MapTemplate template, string baseOperation, MapSupport support)
    {
        ArgumentNullException.ThrowIfNull(template);
        ArgumentNullException.ThrowIfNull(support);
        // An empty map needs no place for its objects, so every base can start with one.
        if (template.Objects.Count == 0) return null;
        var resolved = MapBases.ResolveAlias(baseOperation) ?? baseOperation;
        if (CentreForBase(resolved) is null)
            return $"Base '{resolved}' has no known centre yet, so its starting layouts are "
                + "not offered.";
        return support.CheckLayoutPlacement(resolved, template.CountsByType);
    }

    /// <summary>
    /// Builds a new map document with no lighting, empty objectives, empty drop_config and the
    /// template's starting objects placed at y = 0 around the base's centre.
    /// </summary>
    public static JsonObject CreateDocument(
        string id,
        string title,
        string baseOperation,
        MapTemplate template,
        MapSupport support)
    {
        ArgumentNullException.ThrowIfNull(template);
        ArgumentNullException.ThrowIfNull(support);
        var resolved = MapBases.ResolveAlias(baseOperation) ?? baseOperation;
        var baseEntry = MapBases.Find(resolved)
            ?? throw new ArgumentException(
                $"'{baseOperation}' is not a known base operation.", nameof(baseOperation));
        if (!baseEntry.Available)
            throw new InvalidOperationException(
                baseEntry.Reason ?? $"Base '{resolved}' is not available.");
        if (AvailabilityReason(template, resolved, support) is { } reason)
            throw new InvalidOperationException(reason);

        var document = MapProject.NewDocument(id, title, resolved);
        if (template.Objects.Count == 0)
            return document;

        // AvailabilityReason already refused a base without a known centre; the throw only
        // guards against that check and this lookup ever disagreeing.
        var centre = CentreForBase(resolved)
            ?? throw new InvalidOperationException(
                $"Base '{resolved}' has no known centre yet, so its starting layouts are not "
                + "offered.");
        var (centreX, centreZ) = centre;
        var assets = (JsonArray)document["assets"]!;
        var counts = new Dictionary<string, int>(StringComparer.Ordinal);
        foreach (var item in template.Objects)
        {
            int nextIndex = counts.TryGetValue(item.AssetType, out var seen) ? seen + 1 : 1;
            counts[item.AssetType] = nextIndex;
            assets.Add(new JsonObject
            {
                [MapFields.AssetId] = $"{item.AssetType}_{nextIndex}",
                [MapFields.AssetType] = item.AssetType,
                [MapFields.Name] = item.Name,
                [MapFields.X] = centreX + item.OffsetX,
                [MapFields.Y] = 0.0,
                [MapFields.Z] = centreZ + item.OffsetZ,
                [MapFields.YawDegrees] = item.YawDegrees,
                [MapFields.Faction] = item.Faction
            });
        }
        return document;
    }
}
