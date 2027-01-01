using System.Numerics;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Says how high an object must stand so that no corner of its base hangs in the air. The game's
/// own models have their base at height 0, and on a slope its worlds sink them into the ground
/// in the same way.
/// </summary>
public sealed class MapFooting(MapGround ground, IReadOnlyDictionary<string, MapMesh>? shapes)
{
    // Corners this far from height 0 still belong to the base. Steps and doors start higher.
    private const float BaseTolerance = 0.2f;

    // Beside a cliff one corner could pull a building far down. At most half of it is sunk.
    private const double MostSunk = 0.5;

    private readonly Dictionary<string, Footprint?> footprints = new(StringComparer.Ordinal);

    private sealed record Footprint(Vector2[] Corners, double Height);

    /// <summary>The height for an object at a place, or null beside the ground.</summary>
    /// <param name="below">Takes the ground at or under this height, as under a bridge.</param>
    public double? HeightFor(
        string type, double x, double z, double yawDegrees, double? below = null)
    {
        if (ground.HeightAt(x, z, below) is not { } middle) return null;
        if (FootprintOf(type) is not { } footprint) return middle;
        double turn = yawDegrees * Math.PI / 180;
        double cosine = Math.Cos(turn), sine = Math.Sin(turn);
        double lowest = middle;
        foreach (var corner in footprint.Corners)
        {
            // The same turn as the view and the game give the model.
            double cornerX = x + cosine * corner.X + sine * corner.Y;
            double cornerZ = z - sine * corner.X + cosine * corner.Y;
            if (ground.HeightAt(cornerX, cornerZ, below) is { } height)
                lowest = Math.Min(lowest, height);
        }
        return Math.Max(lowest, middle - footprint.Height * MostSunk);
    }

    private Footprint? FootprintOf(string type)
    {
        if (footprints.TryGetValue(type, out var known)) return known;
        return footprints[type] = shapes?.GetValueOrDefault(type) is { } shape
            ? CreateFootprint(shape) : null;
    }

    private static Footprint? CreateFootprint(MapMesh shape)
    {
        var corners = shape.Vertices.Where(vertex => Math.Abs(vertex.Y) <= BaseTolerance)
            .Select(vertex => new Vector2(vertex.X, vertex.Z)).Distinct().ToArray();
        return corners.Length == 0 ? null
            : new Footprint(corners, shape.Vertices.Max(vertex => vertex.Y));
    }
}
