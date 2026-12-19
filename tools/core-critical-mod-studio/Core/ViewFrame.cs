using System.Globalization;
using System.Numerics;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>Maps source geometry through converter normalization into the viewport frame.</summary>
public sealed class ViewFrame
{
    private readonly int[] axes;
    private readonly int[] signs;
    private readonly double units;
    private readonly double[] offset;

    private ViewFrame(int[] axes, int[] signs, double units, double[] offset)
    {
        this.axes = axes;
        this.signs = signs;
        this.units = units;
        this.offset = offset;
    }

    public static ViewFrame FromNormalization(JsonNode? node)
    {
        var identity = new ViewFrame([0, 1, 2], [1, 1, 1], 1, [0, 0, 0]);
        // Exactly three keys on purpose: the converter's normalization() refuses any
        // unknown field (mech_model_converter/data.py), so a config with extras never
        // converts and must not be shown as if it would.
        if (node is not JsonObject config || config.Count != 3
            || config["axes"] is not JsonArray { Count: 3 } axisValues
            || config["offset"] is not JsonArray { Count: 3 } offsetValues
            || !TryNumber(config["units"], out double units) || units <= 0 || units > 10000)
            return identity;

        var axes = new int[3];
        var signs = new int[3];
        var offset = new double[3];
        for (int row = 0; row < 3; row++)
        {
            if (axisValues[row] is not JsonValue value
                || !value.TryGetValue<string>(out var axis) || axis is null || axis.Length != 2
                || (axis[0] != '+' && axis[0] != '-')
                || !TryNumber(offsetValues[row], out offset[row]))
                return identity;
            int sourceAxis = "XYZ".IndexOf(axis[1]);
            if (sourceAxis < 0 || axes.Take(row).Contains(sourceAxis)) return identity;
            axes[row] = sourceAxis;
            signs[row] = axis[0] == '-' ? -1 : 1;
        }
        return new ViewFrame(axes, signs, units, offset);
    }

    private static bool TryNumber(JsonNode? node, out double number)
    {
        number = 0;
        // JsonValue can hold a parsed JsonElement or an editor-created numeric CLR value.
        return node is JsonValue value && value.GetValueKind() == JsonValueKind.Number
            && double.TryParse(value.ToJsonString(), NumberStyles.Float,
                CultureInfo.InvariantCulture, out number) && double.IsFinite(number);
    }

    public Vector3 Position(Vector3 source)
    {
        double x = (double)source[axes[0]] * signs[0] * units + offset[0];
        double y = (double)source[axes[1]] * signs[1] * units + offset[1];
        double z = (double)source[axes[2]] * signs[2] * units + offset[2];
        // MW3 and its converter use Z-up; the viewport uses Y-up. This rotation
        // preserves handedness, unlike swapping Y and Z alone.
        return new Vector3(ToViewport(x), ToViewport(z), ToViewport(-y));
    }

    // A finite source float times units up to 10000, plus a large finite offset, can
    // exceed float range. Clamping keeps every viewport coordinate finite, as Normal does,
    // so one extreme vertex cannot turn the mesh bounds into Infinity.
    private static float ToViewport(double coordinate)
    {
        return (float)Math.Clamp(coordinate, float.MinValue, float.MaxValue);
    }

    public Vector3 Normal(Vector3 source)
    {
        double x = (double)source[axes[0]] * signs[0];
        double y = (double)source[axes[1]] * signs[1];
        double z = (double)source[axes[2]] * signs[2];
        // Uniform positive units and translation do not change normal direction.
        // Double precision keeps normalization finite for all finite source floats.
        double length = Math.Sqrt(x * x + y * y + z * z);
        if (length == 0) return Vector3.Zero;
        return new Vector3((float)(x / length), (float)(z / length), (float)(-y / length));
    }
}
