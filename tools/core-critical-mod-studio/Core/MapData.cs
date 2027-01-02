using System.IO;
using System.Numerics;
using System.Text.Json;

namespace CoreCriticalModStudio.Core;

/// <summary>The ground rectangle in which the game can hold scenery, in world metres.</summary>
public sealed record MapArea(double MinX, double MaxX, double MinZ, double MaxZ)
{
    public bool Contains(double x, double z) =>
        x >= MinX && x <= MaxX && z >= MinZ && z <= MaxZ;
}

/// <summary>Triangles, three vertex numbers each. Y is up, as in the game.</summary>
public sealed record MapMesh(Vector3[] Vertices, int[] Triangles);

/// <summary>
/// The stock ground of one base operation. Textures and texture coordinates belong to triangles,
/// because neighbouring triangles that share a vertex can use different ones. A height change names
/// a point by its place, which is more exact than the vertex.
/// </summary>
public sealed record MapTerrain(
    MapMesh Mesh, string?[] TriangleTextures, Vector2[]?[] TriangleTextureCoordinates,
    IReadOnlySet<int> LockedVertices, MapArea Area, (double X, double Z)[] Places);

/// <summary>
/// The mission map picture. Its top left corner lies on the offset, and X and Z fall by the scale
/// with each pixel to the right and down, as in MissionMap::point of the game. The scale is above
/// zero for c1, c2 and t1, and below zero for c3 and c4.
/// </summary>
public sealed record MapRecon(
    string ImageFile, double MetresPerPixel, double OffsetX, double OffsetZ)
{
    /// <summary>
    /// The top of the picture is north, and the game turns its compass by the same scale. So north
    /// is +Z on some worlds and -Z on others.
    /// </summary>
    public bool IsNorthPositiveZ => MetresPerPixel > 0;
}

/// <summary>What the map view shows of a base operation, read from the prepared cache.</summary>
public sealed record MapData(
    string Base, MapTerrain Terrain, IReadOnlyDictionary<string, MapMesh> ObjectShapes,
    MapRecon Recon, string TextureFolder, IReadOnlyList<string> MissingTextures,
    MapOriginalParts Original)
{
    // The largest stock ground has about 11,000 triangles. These limits only stop a damaged file
    // from using up the computer's memory.
    private const long MaxFileBytes = 256L * 1024 * 1024;
    private const int MaxVertices = 1_000_000;
    private const int MaxTriangles = 2_000_000;
    private const float MaxCoordinate = 1_000_000f;

    public static MapData Read(MapPreviewFiles files)
    {
        ArgumentNullException.ThrowIfNull(files);
        var terrain = ReadDocument(files.TerrainFile, ReadTerrain);
        var shapes = ReadDocument(files.ObjectsFile, root => root.EnumerateObject()
            .ToDictionary(shape => shape.Name, shape => ReadMesh(shape.Value),
                StringComparer.Ordinal));
        var original = ReadDocument(files.SceneryFile, ReadOriginalParts);
        return new MapData(files.Base, terrain, shapes, ReadRecon(files.ReconFolder),
            files.TextureFolder, files.MissingTextures, original);
    }

    /// <summary>The picture for a texture, or null when the game's archives don't hold it.</summary>
    public string? TextureFile(string name)
    {
        // Names come from the cache, so a damaged one must not lead out of the texture folder.
        if (name.Length == 0 || name != Path.GetFileName(name)) return null;
        var path = Path.Combine(TextureFolder, name + ".png");
        return File.Exists(path) ? path : null;
    }

    /// <summary>Reads only the ground, as the height check writes it.</summary>
    public static MapTerrain ReadTerrainFile(string file) => ReadDocument(file, ReadTerrain);

    private static MapTerrain ReadTerrain(JsonElement root)
    {
        var mesh = ReadMesh(root);
        int count = mesh.Triangles.Length / 3;
        var textures = Items(root, "face_textures", count).Select(item =>
            item.ValueKind == JsonValueKind.Null ? null : item.GetString()).ToArray();
        var coordinates = Items(root, "face_uvs", count).Select(ReadTextureCoordinates).ToArray();
        var locked = new HashSet<int>();
        foreach (var item in root.GetProperty("locked_vertices").EnumerateArray())
            locked.Add(RequireIndex(item, mesh.Vertices.Length));
        var area = root.GetProperty("area");
        var limits = new MapArea(Number(area, "min_x"), Number(area, "max_x"),
            Number(area, "min_z"), Number(area, "max_z"));
        if (limits.MinX >= limits.MaxX || limits.MinZ >= limits.MaxZ)
            throw new InvalidDataException("the map area is empty");
        if (mesh.Vertices.Length == 0) throw new InvalidDataException("the ground is empty");
        var places = Items(root, "vertex_places", mesh.Vertices.Length).Select(item =>
            item.GetArrayLength() == 2
                ? (PlaceNumber(item[0]), PlaceNumber(item[1]))
                : throw new InvalidDataException("a vertex place is not a pair")).ToArray();
        return new MapTerrain(mesh, textures, coordinates, locked, limits, places);
    }

    // The scenery document lists the original map's parts as triangle ranges of one mesh,
    // each with its bounds as two corners of three numbers.
    private static MapOriginalParts ReadOriginalParts(JsonElement root)
    {
        var mesh = ReadMesh(root);
        int faces = mesh.Triangles.Length / 3;
        var parts = new List<MapOriginalPart>();
        // A part's range must lie inside the faces, and the parts must be in order and must
        // not overlap, so that each triangle has at most one owner.
        int next = 0;
        foreach (var item in root.GetProperty("parts").EnumerateArray())
        {
            string name = PartText(item, "name");
            int first = PartWhole(item, "first_face");
            int count = PartWhole(item, "face_count");
            // Subtracting, because the sum of two damaged numbers can be too large for an int.
            if (first < next || first > faces || count < 0 || count > faces - first)
                throw new InvalidDataException(
                    "a part's triangle range is out of order, overlaps another part or lies "
                    + "outside the mesh");
            next = first + count;
            bool uncertain = PartFlag(item, "uncertain");
            bool floor = PartFlag(item, "floor");
            var bounds = item.GetProperty("bounds");
            if (bounds.GetArrayLength() != 2)
                throw new InvalidDataException("a part's bounds are not two corners");
            parts.Add(new MapOriginalPart(name, first, count, uncertain, floor,
                PartCorner(bounds[0]), PartCorner(bounds[1])));
        }
        return new MapOriginalParts(mesh, parts);
    }

    private static string PartText(JsonElement item, string name)
    {
        var value = item.GetProperty(name);
        return value.ValueKind == JsonValueKind.String
            ? value.GetString()!
            : throw new InvalidDataException($"a part's {name} is not a string");
    }

    private static int PartWhole(JsonElement item, string name)
    {
        var value = item.GetProperty(name);
        return value.ValueKind == JsonValueKind.Number && value.TryGetInt32(out int number)
            ? number
            : throw new InvalidDataException($"a part's {name} is not a whole number");
    }

    private static bool PartFlag(JsonElement item, string name)
    {
        var value = item.GetProperty(name);
        return value.ValueKind is JsonValueKind.True or JsonValueKind.False
            ? value.GetBoolean()
            : throw new InvalidDataException($"a part's {name} is not true or false");
    }

    // A bounds corner is three coordinates, read like the mesh's own vertices.
    private static Vector3 PartCorner(JsonElement item)
    {
        if (item.GetArrayLength() != 3)
            throw new InvalidDataException("a bounds corner doesn't have three coordinates");
        return new Vector3(Coordinate(item[0]), Coordinate(item[1]), Coordinate(item[2]));
    }

    private static MapMesh ReadMesh(JsonElement root)
    {
        var vertices = root.GetProperty("vertices");
        var faces = root.GetProperty("faces");
        if (vertices.GetArrayLength() > MaxVertices || faces.GetArrayLength() > MaxTriangles)
            throw new InvalidDataException("the mesh is too large");
        var positions = vertices.EnumerateArray().Select(vertex =>
        {
            if (vertex.GetArrayLength() != 3)
                throw new InvalidDataException("a vertex doesn't have three coordinates");
            return new Vector3(Coordinate(vertex[0]), Coordinate(vertex[1]), Coordinate(vertex[2]));
        }).ToArray();
        var triangles = new int[faces.GetArrayLength() * 3];
        int next = 0;
        foreach (var face in faces.EnumerateArray())
        {
            if (face.GetArrayLength() != 3)
                throw new InvalidDataException("a face is not a triangle");
            foreach (var corner in face.EnumerateArray())
                triangles[next++] = RequireIndex(corner, positions.Length);
        }
        return new MapMesh(positions, triangles);
    }

    private static Vector2[]? ReadTextureCoordinates(JsonElement item)
    {
        if (item.ValueKind == JsonValueKind.Null) return null;
        if (item.GetArrayLength() != 3)
            throw new InvalidDataException("a triangle doesn't have three texture coordinates");
        return item.EnumerateArray().Select(pair =>
            pair.GetArrayLength() == 2
                ? new Vector2(Coordinate(pair[0]), Coordinate(pair[1]))
                : throw new InvalidDataException("a texture coordinate is not a pair")).ToArray();
    }

    private static MapRecon ReadRecon(string folder) =>
        ReadDocument(Path.Combine(folder, "calibration.json"), root =>
        {
            var offset = root.GetProperty("offset");
            double scale = Number(root, "mpp");
            if (scale == 0 || offset.GetArrayLength() != 3)
                throw new InvalidDataException("the scale or offset is not usable");
            var image = Path.Combine(folder, "recon.png");
            if (!File.Exists(image)) throw new InvalidDataException("recon.png is missing");
            return new MapRecon(image, scale, Coordinate(offset[0]), Coordinate(offset[2]));
        });

    // Every failure names the file, because the fix is always the same: prepare the cache again.
    private static T ReadDocument<T>(string path, Func<JsonElement, T> read)
    {
        try
        {
            ExportSource.RequireUnlinkedPath(path);
            using var stream = File.OpenRead(path);
            if (stream.Length > MaxFileBytes) throw new InvalidDataException("it is too large");
            using var document = JsonDocument.Parse(stream);
            return read(document.RootElement);
        }
        catch (Exception error) when (error is JsonException or InvalidDataException
            or KeyNotFoundException or InvalidOperationException or FormatException
            or ArgumentException or IOException)
        {
            throw new InvalidDataException(
                $"The prepared map file {Path.GetFileName(path)} is damaged: {error.Message}",
                error);
        }
    }

    private static IEnumerable<JsonElement> Items(JsonElement root, string name, int count)
    {
        var items = root.GetProperty(name);
        if (items.GetArrayLength() != count)
            throw new InvalidDataException($"{name} has the wrong number of entries");
        return items.EnumerateArray();
    }

    private static int RequireIndex(JsonElement item, int count)
    {
        int index = item.GetInt32();
        return index >= 0 && index < count
            ? index : throw new InvalidDataException("a vertex number is out of range");
    }

    private static double Number(JsonElement root, string name) =>
        Coordinate(root.GetProperty(name));

    // Kept as a double, because a float can't hold 0.0001 m at the size of a map.
    private static double PlaceNumber(JsonElement item)
    {
        double value = item.GetDouble();
        return Math.Abs(value) <= MaxCoordinate
            ? value : throw new InvalidDataException("a number is out of range");
    }

    private static float Coordinate(JsonElement item)
    {
        double value = item.GetDouble();
        // The comparison is also false for a value that is not a number.
        return Math.Abs(value) <= MaxCoordinate
            ? (float)value : throw new InvalidDataException("a number is out of range");
    }
}
