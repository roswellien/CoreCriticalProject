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

    internal static StudioCamera? ReadCamera(JsonObject camera)
    {
        var position = ReadVector(camera, "position");
        var look = ReadVector(camera, "look");
        var up = ReadVector(camera, "up");
        if (position is null || look is null || up is null) return null;
        if (!FitsGraphicsPrecision(position) || !AreUsableAxes(look, up)) return null;
        return new StudioCamera(position, look, up);
    }

    // The renderer uses 32-bit floats, so a larger number would reach it as Infinity.
    private static bool FitsGraphicsPrecision(double[] vector) =>
        vector.All(coordinate => float.IsFinite((float)coordinate));

    // A camera needs a direction to look in and an up direction that is not parallel to it.
    // Helix normalises look/up as floats, so the float lengths must be finite and non-zero.
    private static bool AreUsableAxes(double[] look, double[] up)
    {
        if (!FitsGraphicsPrecision(look) || !FitsGraphicsPrecision(up)) return false;
        double lookLength = Length(look);
        double upLength = Length(up);
        if ((float)lookLength == 0 || (float)upLength == 0) return false;
        // Float normalisation overflows to Infinity or underflows to zero for extreme
        // components, which would leave the camera axes NaN.
        float lookLengthF = MathF.Sqrt(look.Sum(c => (float)c * (float)c));
        float upLengthF = MathF.Sqrt(up.Sum(c => (float)c * (float)c));
        if (!float.IsFinite(lookLengthF) || lookLengthF == 0
            || !float.IsFinite(upLengthF) || upLengthF == 0) return false;
        double[] cross =
        [
            look[1] * up[2] - look[2] * up[1],
            look[2] * up[0] - look[0] * up[2],
            look[0] * up[1] - look[1] * up[0]
        ];
        double sineOfAngle = Length(cross) / lookLength / upLength;
        return sineOfAngle > 1e-6;
    }

    private static double Length(double[] vector) =>
        Math.Sqrt(vector.Sum(coordinate => coordinate * coordinate));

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
