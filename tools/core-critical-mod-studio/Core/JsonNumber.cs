using System.Globalization;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>Reads JSON numbers of any origin.</summary>
internal static class JsonNumber
{
    /// <summary>
    /// A number that was read from a file converts to any type. One that was made in code, such as
    /// JsonValue.Create(100), only answers to its own type, so it is read through its text.
    /// </summary>
    public static bool TryRead(JsonNode? node, out double number)
    {
        number = 0;
        if (node is not JsonValue value || value.GetValueKind() != JsonValueKind.Number) return false;
        return value.TryGetValue(out number) || double.TryParse(
            value.ToString(), NumberStyles.Float, CultureInfo.InvariantCulture, out number);
    }
}
