using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>Three finite camera coordinates read from studio.json.</summary>
public sealed record StudioCamera(double[] Position, double[] Look, double[] Up);

/// <summary>
/// App-only view preferences from studio.json. Parsing never throws: every malformed
/// value (null array element, non-integer LOD, wrong type) falls back to the default,
/// so a broken studio.json cannot stop the portable converter project from opening.
/// </summary>
public sealed record StudioViewSettings(
    double? Width, double? Height, double? ObjectsWidth, int Lod, StudioCamera? Camera)
{
    public static StudioViewSettings Parse(JsonObject studio)
    {
        double? width = null;
        double? height = null;
        double? objectsWidth = null;
        var lod = 0;
        if (studio["layout"] is JsonObject layout)
        {
            width = ReadDouble(layout, "width");
            height = ReadDouble(layout, "height");
            objectsWidth = ReadDouble(layout, "objects_width");
            lod = ReadInt(layout, "lod") ?? 0;
        }
        StudioCamera? camera = null;
        if (studio["camera"] is JsonObject savedCamera) camera = ReadCamera(savedCamera);
        return new StudioViewSettings(width, height, objectsWidth, lod, camera);
    }

    private static double? ReadDouble(JsonObject parent, string key)
    {
        if (parent[key] is JsonValue value
            && value.TryGetValue<double>(out var number) && double.IsFinite(number))
            return number;
        return null;
    }

    private static int? ReadInt(JsonObject parent, string key)
    {
        // TryGetValue<int> rejects non-integral numbers such as 1.5 and non-numeric types.
        if (parent[key] is JsonValue value && value.TryGetValue<int>(out var number))
            return number;
        return null;
    }

    private static StudioCamera? ReadCamera(JsonObject camera)
    {
        var position = ReadVector(camera, "position");
        var look = ReadVector(camera, "look");
        var up = ReadVector(camera, "up");
        if (position is null || look is null || up is null) return null;
        return new StudioCamera(position, look, up);
    }

    private static double[]? ReadVector(JsonObject parent, string key)
    {
        if (parent[key] is not JsonArray values || values.Count != 3) return null;
        var coordinates = new double[3];
        for (var index = 0; index < 3; index++)
        {
            // A JSON null element parses to a null JsonNode; reject it and non-numbers.
            if (values[index] is not JsonValue value
                || !value.TryGetValue<double>(out var coordinate)
                || !double.IsFinite(coordinate))
                return null;
            coordinates[index] = coordinate;
        }
        return coordinates;
    }
}
