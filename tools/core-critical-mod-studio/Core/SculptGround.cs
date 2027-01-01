using System.Globalization;
using System.Numerics;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// The heights of a map's ground while it is edited. A project stores only the points whose height
/// differs from the original game, each under its place as "x,z". Whether the game can have a height
/// is for the map builder to say, so nothing here copies its rules.
/// </summary>
public sealed class SculptGround
{
    public const string HeightsField = "height_modifications";

    // A project stores heights to 0.1 m, so a smaller difference is no change.
    private const double SmallestChange = 0.05;

    // The builder matches a key to points this close to it.
    private const double PlaceTolerance = 0.1;

    private const double CellSize = 50;

    private readonly MapTerrain terrain;
    private readonly Vector2[] places;
    private readonly float[] heights;
    private readonly int[][] neighbours;
    private readonly Dictionary<(int, int), List<int>> cells = [];

    public SculptGround(MapTerrain terrain)
    {
        this.terrain = terrain;
        var vertices = terrain.Mesh.Vertices;
        places = vertices.Select(vertex => new Vector2(vertex.X, vertex.Z)).ToArray();
        heights = vertices.Select(vertex => vertex.Y).ToArray();
        neighbours = FindNeighbours(vertices.Length, terrain.Mesh.Triangles);
        for (int point = 0; point < places.Length; point++)
        {
            var cell = CellOf(places[point].X, places[point].Y);
            if (!cells.TryGetValue(cell, out var points)) cells[cell] = points = [];
            points.Add(point);
        }
    }

    /// <summary>Saved heights that belong to no point of this ground. They stay in the project.</summary>
    public IReadOnlyList<string> UnknownKeys { get; private set; } = [];

    public int ChangedCount => Enumerable.Range(0, heights.Length).Count(IsChanged);

    public int Count => heights.Length;
    public Vector2 Place(int point) => places[point];
    public double Height(int point) => heights[point];
    public double StockHeight(int point) => terrain.Mesh.Vertices[point].Y;
    public bool IsLocked(int point) => terrain.LockedVertices.Contains(point);
    public void SetHeight(int point, double height) => heights[point] = (float)height;

    public bool IsChanged(int point) =>
        Math.Abs(heights[point] - StockHeight(point)) >= SmallestChange;

    public double NeighbourAverage(int point)
    {
        var around = neighbours[point];
        return around.Length == 0 ? heights[point] : around.Average(other => (double)heights[other]);
    }

    public IEnumerable<int> PointsWithin(Vector2 middle, double radius)
    {
        var (firstColumn, firstRow) = CellOf(middle.X - radius, middle.Y - radius);
        var (lastColumn, lastRow) = CellOf(middle.X + radius, middle.Y + radius);
        for (int column = firstColumn; column <= lastColumn; column++)
        {
            for (int row = firstRow; row <= lastRow; row++)
            {
                if (!cells.TryGetValue((column, row), out var points)) continue;
                foreach (int point in points)
                {
                    if (Vector2.Distance(places[point], middle) <= radius) yield return point;
                }
            }
        }
    }

    /// <summary>The ground as it is now, with the original triangles.</summary>
    public MapMesh CurrentMesh() => new(
        places.Select((place, point) => new Vector3(place.X, heights[point], place.Y)).ToArray(),
        terrain.Mesh.Triangles);

    /// <summary>Takes over the saved heights. Every other point goes back to the original.</summary>
    public void Load(JsonObject? saved)
    {
        for (int point = 0; point < heights.Length; point++)
            heights[point] = terrain.Mesh.Vertices[point].Y;
        var unknown = new List<string>();
        foreach (var (key, value) in saved ?? [])
        {
            // A number read from a file converts to any type; one made in code only to its own,
            // so it is read through its text too.
            if (!TryReadKey(key, out double x, out double z)
                || !JsonNumber.TryRead(value, out var number))
            {
                unknown.Add(key);
                continue;
            }
            var matches = PointsNear(x, z);
            if (matches.Count == 0) unknown.Add(key);
            foreach (int point in matches) SetHeight(point, number);
        }
        UnknownKeys = unknown;
    }

    /// <summary>
    /// The heights to save: every changed point, and the saved keys this ground doesn't know, so
    /// that an edit never throws away something it can't show.
    /// </summary>
    public JsonObject ToJson(JsonObject? saved)
    {
        var result = new JsonObject();
        foreach (var key in UnknownKeys)
        {
            if (saved?[key] is { } value) result[key] = value.DeepClone();
        }
        for (int point = 0; point < heights.Length; point++)
        {
            if (IsChanged(point)) result[KeyOf(point)] = Rounded(heights[point]);
        }
        return result;
    }

    public string KeyOf(int point)
    {
        var (x, z) = terrain.Places[point];
        return string.Create(CultureInfo.InvariantCulture, $"{x:0.####},{z:0.####}");
    }

    /// <summary>The point with a key, for showing what the builder refused.</summary>
    public IReadOnlyList<int> PointsOf(string key) =>
        TryReadKey(key, out double x, out double z) ? PointsNear(x, z) : [];

    /// <summary>
    /// Whether a saved key names a place as "x,z", the only kind the builder reads.
    /// </summary>
    public static bool IsPlaceKey(string key) => TryReadKey(key, out _, out _);

    public static double Rounded(double height) => Math.Round(height, 1);

    private List<int> PointsNear(double x, double z) =>
        // The search runs on the mesh's float vertices, while a corner's saved place can be
        // rounded away from its vertex on both axes, up to 0.15 m each. Such a key sits about
        // 0.21 m from the vertex diagonally, outside the old 0.2 m radius, so search 0.3 m; the
        // per-axis test below on the exact places still decides the match.
        PointsWithin(new Vector2((float)x, (float)z), PlaceTolerance * 3)
            .Where(point => Math.Abs(terrain.Places[point].X - x) <= PlaceTolerance
                && Math.Abs(terrain.Places[point].Z - z) <= PlaceTolerance)
            .ToList();

    private static bool TryReadKey(string key, out double x, out double z)
    {
        x = z = 0;
        var parts = key.Split(',');
        return parts.Length == 2 && MapObjectFields.TryReadNumber(parts[0], out x)
            && MapObjectFields.TryReadNumber(parts[1], out z);
    }

    private static (int, int) CellOf(double x, double z) =>
        ((int)Math.Floor(x / CellSize), (int)Math.Floor(z / CellSize));

    private static int[][] FindNeighbours(int count, int[] triangles)
    {
        var found = new HashSet<int>[count];
        for (int point = 0; point < count; point++) found[point] = [];
        for (int first = 0; first < triangles.Length; first += 3)
        {
            for (int corner = 0; corner < 3; corner++)
            {
                int from = triangles[first + corner], to = triangles[first + (corner + 1) % 3];
                if (from == to) continue;
                found[from].Add(to);
                found[to].Add(from);
            }
        }
        return found.Select(around => around.ToArray()).ToArray();
    }
}
