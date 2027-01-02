using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Reads the fields of one bridge reply. A missing or wrong-typed field means the bridge and the
/// app don't match, so it is an error that names the command and the field.
/// </summary>
internal sealed class BridgeReply(JsonObject reply, string command)
{
    public string Text(string field, bool allowEmpty = false)
    {
        if (reply[field] is JsonValue value && value.TryGetValue<string>(out var text)
            && (allowEmpty || !string.IsNullOrWhiteSpace(text)))
            return text;
        throw Malformed(field);
    }

    public string? OptionalText(string field)
    {
        if (!reply.ContainsKey(field)) throw Malformed(field);
        return reply[field] is null ? null : Text(field, allowEmpty: true);
    }

    public bool Flag(string field) =>
        reply[field] is JsonValue value && value.TryGetValue<bool>(out var flag)
            ? flag : throw Malformed(field);

    public int WholeNumber(string field) =>
        reply[field] is JsonValue value && value.GetValueKind() == JsonValueKind.Number
            && value.TryGetValue<int>(out var number) ? number : throw Malformed(field);

    public int? OptionalWholeNumber(string field) =>
        reply[field] is null ? null : WholeNumber(field);

    /// <summary>A number of any origin, read through JsonNumber like every JSON number.</summary>
    public double Number(string field) =>
        JsonNumber.TryRead(reply[field], out var number) ? number : throw Malformed(field);

    /// <summary>An optional number: null is allowed, anything but a number is not.</summary>
    public double? OptionalNumber(string field)
    {
        if (!reply.ContainsKey(field)) throw Malformed(field);
        return reply[field] is null ? null : Number(field);
    }

    public IReadOnlyList<BridgeReply> Items(string field) =>
        Array(field).Select(item => item is JsonObject entry
            ? new BridgeReply(entry, command) : throw Malformed(field)).ToList();

    public IReadOnlyList<string> Texts(string field) =>
        Array(field).Select(item => item is JsonValue value && value.TryGetValue<string>(out var text)
            ? text : throw Malformed(field)).ToList();

    public BridgeReply Object(string field) =>
        reply[field] is JsonObject entry ? new BridgeReply(entry, command) : throw Malformed(field);

    /// <summary>The members of an object field whose names aren't known in advance.</summary>
    public JsonObject Members(string field) =>
        reply[field] as JsonObject ?? throw Malformed(field);

    /// <summary>An existing file or folder inside <paramref name="root"/>, without links.</summary>
    public string PathInside(string field, string root)
    {
        var path = BridgeClient.ResponsePath(reply, field);
        var prefix = Path.TrimEndingDirectorySeparator(Path.GetFullPath(root))
            + Path.DirectorySeparatorChar;
        if (!path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException(
                $"The {command} reply's {field} is outside the folder it was given.");
        ExportSource.RequireUnlinkedPath(path);
        return path;
    }

    private JsonArray Array(string field) => reply[field] as JsonArray ?? throw Malformed(field);

    private InvalidDataException Malformed(string field) =>
        new($"The {command} reply has a missing or malformed '{field}'.");
}
