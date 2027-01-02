using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// One file as a run's report records it: where it is, its digest and its length.
/// </summary>
internal sealed record RecordedFile(string Path, string Sha256, long Bytes)
{
    public static RecordedFile Read(JsonNode? node, string label)
    {
        if (node is JsonObject record
            && record["path"] is JsonValue path && path.TryGetValue<string>(out var name)
            && record["sha256"] is JsonValue digest && digest.TryGetValue<string>(out var sha256)
            && record["bytes"] is JsonValue length && length.TryGetValue<long>(out var bytes))
            return new RecordedFile(name, sha256, bytes);
        throw new InvalidDataException($"The {label} record is damaged. Press Fit again.");
    }
}

/// <summary>
/// Reads and numbers the run folders that a fit leaves in a project. A finished run never
/// changes, so every read compares the file with its recorded digest.
/// </summary>
internal static class DonorRunFiles
{
    public const long MaximumJsonBytes = 64L * 1024 * 1024;

    /// <summary>The next unused folder, such as fit/run-002, without creating it.</summary>
    public static string NextFolder(string projectFolder, string parentName, string prefix)
    {
        int newest = Numbered(projectFolder, parentName, prefix).Select(run => run.Number)
            .DefaultIfEmpty(0).Max();
        return Path.Combine(
            Path.GetFullPath(projectFolder), parentName, $"{prefix}{newest + 1:000}");
    }

    /// <summary>The run folders that exist, newest first.</summary>
    public static IReadOnlyList<(int Number, string Name)> Numbered(
        string projectFolder, string parentName, string prefix)
    {
        var parent = Path.Combine(Path.GetFullPath(projectFolder), parentName);
        ExportSource.RequireUnlinkedPath(parent, allowMissing: true);
        if (!Directory.Exists(parent)) return [];
        var runs = new List<(int Number, string Name)>();
        foreach (var folder in Directory.GetDirectories(parent, prefix + "*"))
        {
            var name = Path.GetFileName(folder);
            if (int.TryParse(name.AsSpan(prefix.Length), NumberStyles.None,
                CultureInfo.InvariantCulture, out int number)) runs.Add((number, name));
        }
        return runs.OrderByDescending(run => run.Number).ToList();
    }

    /// <summary>
    /// The full path of a file that must lie inside a folder, with no links on the way.
    /// </summary>
    public static string Resolve(string folder, string relativePath)
    {
        var root = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        bool isPlain = relativePath.Length > 0 && !relativePath.Contains('\\')
            && !relativePath.Contains(':') && !relativePath.StartsWith('/')
            && !relativePath.Split('/').Any(segment => segment is "" or "." or "..");
        if (!isPlain)
            throw new InvalidDataException($"'{relativePath}' is not a file inside the project.");
        var path = Path.Combine(root, relativePath.Replace('/', Path.DirectorySeparatorChar));
        // A missing file gets a clearer message from whoever reads it.
        ExportSource.RequireUnlinkedPath(path, allowMissing: true);
        return path;
    }

    public static byte[] ReadVerified(string folder, RecordedFile record, long maximumBytes)
    {
        using var stream = OpenVerified(folder, record, maximumBytes);
        var bytes = new byte[stream.Length];
        stream.ReadExactly(bytes);
        return bytes;
    }

    /// <summary>
    /// Opens a file whose contents match its record. Nobody can change it while the stream is open.
    /// </summary>
    public static FileStream OpenVerified(string folder, RecordedFile record, long maximumBytes)
    {
        var path = Resolve(folder, record.Path);
        if (!File.Exists(path))
            throw new FileNotFoundException($"{record.Path} is missing. Press Fit again.", path);
        var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
        try
        {
            bool matches = stream.Length == record.Bytes && stream.Length <= maximumBytes
                && Hash(stream).Equals(record.Sha256, StringComparison.Ordinal);
            if (!matches)
                throw new InvalidDataException(
                    $"{record.Path} is not the file that was fitted. Press Fit again.");
            stream.Position = 0;
            return stream;
        }
        catch { stream.Dispose(); throw; }
    }

    public static string HashFile(string path)
    {
        using var stream = OpenHeld(path);
        return Hash(stream);
    }

    /// <summary>Opens a file that nobody can change while the stream is open.</summary>
    public static FileStream OpenHeld(string path)
    {
        ExportSource.RequireUnlinkedPath(path);
        return new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
    }

    public static string Hash(byte[] bytes) =>
        Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

    public static string Hash(Stream stream) =>
        Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();

    public static JsonObject ParseObject(byte[] bytes, string label)
    {
        try { return JsonFieldWriter.Parse(bytes, label).Model; }
        catch (JsonException error)
        {
            throw new InvalidDataException($"{label} is damaged: {error.Message}", error);
        }
    }
}
