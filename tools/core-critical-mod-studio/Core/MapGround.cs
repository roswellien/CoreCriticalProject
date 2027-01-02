using System.Numerics;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Answers where the ground is: under a point, and along the line of sight of the pointer.
/// Heights can change while a map is open. Positions on the map can't, so the search grid is
/// built once.
/// </summary>
public sealed class MapGround
{
    private const int MaxCellsPerSide = 256;
    private const double MinCellSize = 8;

    // Lets a point on the shared edge of two triangles count as inside, despite rounding.
    private const double EdgeTolerance = 1e-6;

    private readonly Vector3[] vertices;
    private readonly int[] triangles;
    private readonly List<int>[] cells;
    private readonly double minX;
    private readonly double minZ;
    private readonly double cellSize;
    private readonly int columns;
    private readonly int rows;

    /// <param name="floors">
    /// Extra triangles that count as ground too, such as the original map's floors. Their
    /// vertices and triangles go after the terrain's in the same arrays, so a vertex number of
    /// the terrain still names the same point, and <see cref="SetHeight"/> never moves a floor.
    /// </param>
    public MapGround(MapMesh mesh, MapMesh? floors = null)
    {
        ArgumentNullException.ThrowIfNull(mesh);
        int terrainVertices = mesh.Vertices.Length;
        if (floors is null)
        {
            vertices = (Vector3[])mesh.Vertices.Clone();
            triangles = mesh.Triangles;
        }
        else
        {
            vertices = new Vector3[terrainVertices + floors.Vertices.Length];
            Array.Copy(mesh.Vertices, vertices, terrainVertices);
            Array.Copy(floors.Vertices, 0, vertices, terrainVertices, floors.Vertices.Length);
            triangles = new int[mesh.Triangles.Length + floors.Triangles.Length];
            Array.Copy(mesh.Triangles, triangles, mesh.Triangles.Length);
            // The floors' triangles name their own vertices, so they move after the terrain's.
            int firstFloor = mesh.Triangles.Length;
            for (int index = 0; index < floors.Triangles.Length; index++)
                triangles[firstFloor + index] = floors.Triangles[index] + terrainVertices;
        }
        Vertices = new ArraySegment<Vector3>(vertices, 0, terrainVertices);
        double maxX = 0, maxZ = 0;
        if (vertices.Length > 0)
        {
            minX = vertices.Min(vertex => vertex.X);
            maxX = vertices.Max(vertex => vertex.X);
            minZ = vertices.Min(vertex => vertex.Z);
            maxZ = vertices.Max(vertex => vertex.Z);
        }
        double largestSide = Math.Max(maxX - minX, maxZ - minZ);
        cellSize = Math.Max(MinCellSize, largestSide / MaxCellsPerSide);
        columns = CellCount(maxX - minX);
        rows = CellCount(maxZ - minZ);
        cells = new List<int>[columns * rows];
        for (int first = 0; first < triangles.Length; first += 3) AddToCells(first);
    }

    /// <summary>
    /// The terrain's vertices. The floors' follow them in the same array, so this is the part
    /// that means "the terrain" for heights and for sculpting.
    /// </summary>
    public IReadOnlyList<Vector3> Vertices { get; }

    public void SetHeight(int vertex, float height)
    {
        // The floors' vertices follow in the same array, and they never move.
        ArgumentOutOfRangeException.ThrowIfNegative(vertex);
        ArgumentOutOfRangeException.ThrowIfGreaterThanOrEqual(vertex, Vertices.Count);
        vertices[vertex].Y = height;
    }

    /// <summary>
    /// The height of the highest ground at a point, or null beside the ground. With
    /// <paramref name="below"/>, the highest ground at or under that height, for a point beneath
    /// a bridge or an overhang.
    /// </summary>
    public double? HeightAt(double x, double z, double? below = null)
    {
        var cell = CellAt(x, z);
        if (cell is null) return null;
        double? highest = null;
        foreach (int first in cell)
        {
            if (HeightInTriangle(first, x, z) is not { } height) continue;
            if (below is { } limit && height > limit + 0.01) continue;
            if (highest is null || height > highest) highest = height;
        }
        return highest;
    }

    /// <summary>The first ground a line of sight meets, or null when it meets none.</summary>
    public Vector3? FirstHit(Vector3 origin, Vector3 direction) =>
        FirstTriangleHit(origin, direction)?.Point;

    /// <summary>
    /// The first triangle a line of sight meets, as its point and its number (not its first
    /// corner), or null when it meets none.
    /// </summary>
    public (Vector3 Point, int Triangle)? FirstTriangleHit(Vector3 origin, Vector3 direction)
    {
        if (direction.LengthSquared() == 0) return null;
        double nearest = double.PositiveInfinity;
        int nearestTriangle = -1;
        foreach (int index in CellsAlong(origin, direction))
        {
            if (cells[index] is not { } cell) continue;
            foreach (int first in cell)
            {
                if (DistanceToTriangle(first, origin, direction) is { } distance
                    && distance < nearest)
                {
                    nearest = distance;
                    nearestTriangle = first / 3;
                }
            }
        }
        if (double.IsInfinity(nearest)) return null;
        return (new Vector3((float)(origin.X + direction.X * nearest),
            (float)(origin.Y + direction.Y * nearest), (float)(origin.Z + direction.Z * nearest)),
            nearestTriangle);
    }

    private int CellCount(double length) =>
        Math.Clamp((int)Math.Ceiling(length / cellSize), 1, MaxCellsPerSide + 1);

    private int Column(double x) => Math.Clamp((int)((x - minX) / cellSize), 0, columns - 1);
    private int Row(double z) => Math.Clamp((int)((z - minZ) / cellSize), 0, rows - 1);

    private void AddToCells(int first)
    {
        var (a, b, c) = Corners(first);
        int lastColumn = Column(Math.Max(a.X, Math.Max(b.X, c.X)));
        int lastRow = Row(Math.Max(a.Z, Math.Max(b.Z, c.Z)));
        for (int row = Row(Math.Min(a.Z, Math.Min(b.Z, c.Z))); row <= lastRow; row++)
            for (int column = Column(Math.Min(a.X, Math.Min(b.X, c.X))); column <= lastColumn;
                column++)
                (cells[row * columns + column] ??= []).Add(first);
    }

    private (Vector3 A, Vector3 B, Vector3 C) Corners(int first) =>
        (vertices[triangles[first]], vertices[triangles[first + 1]], vertices[triangles[first + 2]]);

    private List<int>? CellAt(double x, double z)
    {
        bool outside = !(x >= minX && x <= minX + columns * cellSize
            && z >= minZ && z <= minZ + rows * cellSize);
        return outside ? null : cells[Row(z) * columns + Column(x)];
    }

    private double? HeightInTriangle(int first, double x, double z)
    {
        var (a, b, c) = Corners(first);
        // Doubles, because coordinates of several thousand metres leave a float too few digits.
        double abX = (double)b.X - a.X, abZ = (double)b.Z - a.Z;
        double acX = (double)c.X - a.X, acZ = (double)c.Z - a.Z;
        double area = abX * acZ - acX * abZ;
        if (Math.Abs(area) < 1e-9) return null; // A vertical wall covers no ground.
        double apX = x - a.X, apZ = z - a.Z;
        double towardB = (apX * acZ - acX * apZ) / area;
        double towardC = (abX * apZ - apX * abZ) / area;
        if (towardB < -EdgeTolerance || towardC < -EdgeTolerance
            || towardB + towardC > 1 + EdgeTolerance)
            return null;
        return a.Y + towardB * ((double)b.Y - a.Y) + towardC * ((double)c.Y - a.Y);
    }

    // The standard ray and triangle test. It counts both sides of a triangle, because the pointer
    // can also meet the ground from below at the edge of a map.
    private double? DistanceToTriangle(int first, Vector3 origin, Vector3 direction)
    {
        var (a, b, c) = Corners(first);
        var toB = b - a;
        var toC = c - a;
        var cross = Vector3.Cross(direction, toC);
        double facing = Vector3.Dot(toB, cross);
        if (Math.Abs(facing) < 1e-9) return null;
        var fromA = origin - a;
        double towardB = Vector3.Dot(fromA, cross) / facing;
        if (towardB < -EdgeTolerance || towardB > 1 + EdgeTolerance) return null;
        var side = Vector3.Cross(fromA, toB);
        double towardC = Vector3.Dot(direction, side) / facing;
        if (towardC < -EdgeTolerance || towardB + towardC > 1 + EdgeTolerance) return null;
        double distance = Vector3.Dot(toC, side) / facing;
        return distance >= 0 ? distance : null;
    }

    // Walks the grid cell by cell under the line of sight. Every cell it crosses is checked,
    // so the nearest hit is found without testing the whole map.
    private IEnumerable<int> CellsAlong(Vector3 origin, Vector3 direction)
    {
        double enter = 0, leave = double.PositiveInfinity;
        if (!Clip(origin.X, direction.X, minX, minX + columns * cellSize, ref enter, ref leave)
            || !Clip(origin.Z, direction.Z, minZ, minZ + rows * cellSize, ref enter, ref leave))
            yield break;
        int column = Column(origin.X + direction.X * enter);
        int row = Row(origin.Z + direction.Z * enter);
        int columnStep = Math.Sign(direction.X), rowStep = Math.Sign(direction.Z);
        while (column >= 0 && column < columns && row >= 0 && row < rows)
        {
            yield return row * columns + column;
            double nextColumn = CrossingAt(origin.X, direction.X, minX, column, columnStep);
            double nextRow = CrossingAt(origin.Z, direction.Z, minZ, row, rowStep);
            double next = Math.Min(nextColumn, nextRow);
            if (double.IsInfinity(next) || next > leave) yield break;
            // At a corner both change, and the two cells beside it only touch the line.
            if (nextColumn <= next) column += columnStep;
            if (nextRow <= next) row += rowStep;
        }
    }

    private double CrossingAt(double origin, double direction, double start, int cell, int step)
    {
        if (step == 0) return double.PositiveInfinity;
        double edge = start + (step > 0 ? cell + 1 : cell) * cellSize;
        return (edge - origin) / direction;
    }

    private static bool Clip(double origin, double direction, double from, double to,
        ref double enter, ref double leave)
    {
        if (direction == 0) return origin >= from && origin <= to;
        double first = (from - origin) / direction, second = (to - origin) / direction;
        enter = Math.Max(enter, Math.Min(first, second));
        leave = Math.Min(leave, Math.Max(first, second));
        return enter <= leave;
    }
}
