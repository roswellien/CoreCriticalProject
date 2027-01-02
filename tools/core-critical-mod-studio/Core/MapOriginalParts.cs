using System.Numerics;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// One part of the original map that the game shows when a mission starts: a building, or the
/// floor under one. Its triangle numbers name triangles of the scenery mesh. A part whose
/// state the mission start doesn't settle is uncertain, and may be missing then.
/// </summary>
public sealed record MapOriginalPart(
    string Name, int FirstTriangle, int TriangleCount, bool IsUncertain, bool IsFloor,
    Vector3 Least, Vector3 Most);

/// <summary>
/// The parts of a base world that aren't terrain, read from the prepared scenery.json: the
/// game's own buildings and the floors under them. Their triangles can go after the terrain's
/// in one ground, so objects can stand on the floors.
/// </summary>
public sealed record MapOriginalParts(MapMesh Mesh, IReadOnlyList<MapOriginalPart> Parts)
{
    /// <summary>No parts: a base whose original map has none, or wasn't prepared.</summary>
    public static readonly MapOriginalParts Empty = new(new MapMesh([], []), []);

    // Made once, because every sculpt stroke asks for it again.
    private MapMesh? floorMesh;

    /// <summary>A mesh of the triangles of all floor parts, for the ground under objects.</summary>
    public MapMesh FloorMesh() => floorMesh ??= MakeFloorMesh();

    private MapMesh MakeFloorMesh()
    {
        var vertices = new List<Vector3>();
        var triangles = new List<int>();
        // Only the floors' own vertices, so that the buildings don't add to the ground's size.
        var floorVertices = new Dictionary<int, int>();
        foreach (var part in Parts)
        {
            if (!part.IsFloor) continue;
            int first = part.FirstTriangle * 3;
            int last = (part.FirstTriangle + part.TriangleCount) * 3;
            for (int corner = first; corner < last; corner++)
            {
                int vertex = Mesh.Triangles[corner];
                if (!floorVertices.TryGetValue(vertex, out int floorVertex))
                {
                    floorVertex = vertices.Count;
                    floorVertices.Add(vertex, floorVertex);
                    vertices.Add(Mesh.Vertices[vertex]);
                }
                triangles.Add(floorVertex);
            }
        }
        return new MapMesh([.. vertices], [.. triangles]);
    }

    /// <summary>The part that owns a triangle of the mesh, or null when no part has it.</summary>
    public MapOriginalPart? PartOf(int triangle)
    {
        // The parts are in order and don't overlap, so a binary search finds the owner.
        int low = 0, high = Parts.Count - 1;
        while (low <= high)
        {
            int middle = low + (high - low) / 2;
            var part = Parts[middle];
            if (triangle < part.FirstTriangle) high = middle - 1;
            else if (triangle >= part.FirstTriangle + part.TriangleCount) low = middle + 1;
            else return part;
        }
        return null;
    }
}
