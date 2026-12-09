namespace CoreCriticalModStudio.Core;

/// <summary>Reads the context strings that bridge and converter errors carry.</summary>
public static class ErrorContext
{
    /// <summary>
    /// Extract the object name from a per-object error context. The converter reports
    /// "LOD n, object X, material Y", "LOD n, object X" or a bare object name; the
    /// trailing ", material ..." part must be stripped so the matching row is selected.
    /// </summary>
    public static string ObjectName(string context)
    {
        var text = context;
        const string objectMarker = ", object ";
        var marker = text.IndexOf(objectMarker, StringComparison.Ordinal);
        if (marker >= 0) text = text[(marker + objectMarker.Length)..];
        const string materialMarker = ", material ";
        var material = text.IndexOf(materialMarker, StringComparison.Ordinal);
        if (material >= 0) text = text[..material];
        return text;
    }
}
