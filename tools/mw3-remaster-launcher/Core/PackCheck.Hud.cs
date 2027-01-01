using System.Buffers.Binary;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace MW3RemasterLauncher.Core;

// Install-time checks for named HUD artwork. Legacy UI registries keep their own meaning.
public static partial class PackCheck
{
    private const string HudProfile = "modular-hud-v1";
    private const long MaxHudRegistryBytes = 1_048_576;
    private const long MaxHudDecodedBytes = 536_870_912;

    internal static JsonDocument LoadHudSchemaDocument()
    {
        using var stream = typeof(PackCheck).Assembly.GetManifestResourceStream(
            "MW3RemasterLauncher.Core.hud-artwork-v1.schema.json") ??
            throw new FileNotFoundException("The launcher is missing its HUD artwork contract.");
        return JsonDocument.Parse(stream);
    }

    private static bool IsTypedHud(JsonElement visual) =>
        visual.ValueKind == JsonValueKind.Object &&
        visual.TryGetProperty("options", out var options) &&
        options.ValueKind == JsonValueKind.Object && options.TryGetProperty("hud_profile", out _);

    private static bool SupportsHudProfile(JsonElement profile) =>
        profile.ValueKind == JsonValueKind.String && profile.GetString() == HudProfile;

    internal static List<PackProblem> CheckHudBindings(JsonElement manifest)
    {
        var problems = new List<PackProblem>();
        // Callers run the manifest schema first, which rejects other shapes; the guard
        // keeps this method from throwing if a caller ever does not.
        if (manifest.ValueKind == JsonValueKind.Object &&
            manifest.TryGetProperty("visuals", out var visuals) &&
            visuals.ValueKind == JsonValueKind.Array)
        {
            int index = 0;
            foreach (var visual in visuals.EnumerateArray())
            {
                if (IsTypedHud(visual)) problems.AddRange(HudBindingProblems(visual, index));
                index++;
            }
        }
        return problems;
    }

    private static List<PackProblem> HudBindingProblems(JsonElement visual, int index)
    {
        var registry = "(missing registry)";
        if (visual.TryGetProperty("files", out var files) &&
            files.ValueKind == JsonValueKind.Object &&
            files.TryGetProperty("registry", out var path))
            registry = path.ToString();
        var where = $"visual {index}, {registry}";
        if (!SupportsHudProfile(visual.GetProperty("options").GetProperty("hud_profile")))
            return new() { new("hud-profile-unsupported",
                $"{where}: use HUD profile {HudProfile}") };

        using var schema = LoadSchemaDocument();
        var violations = JsonSchemaSubset.FindViolations(visual,
            schema.RootElement.GetProperty("$defs").GetProperty("hud_visual"), schema.RootElement);
        if (violations.Count > 0)
            return new() { new("hud-binding-invalid",
                $"{where}: fix the HUD binding ({ViolationDetails(violations)})") };
        return new();
    }

    private static string ViolationDetails(IEnumerable<SchemaViolation> violations) =>
        string.Join("; ", violations.Select(item =>
            $"{(item.Path.Length == 0 ? "/" : item.Path)}: {item.Message}"));

    // Check every component below the pack root, even a dangling link. A reparse point
    // can redirect a portable spelling outside the pack or to a different in-pack file.
    private static void RefuseLinkedFiles(string packFolder, string relativePath, string what)
    {
        // Path.GetDirectoryName drops a trailing separator (except on a drive root, which
        // the trim also leaves alone), so a root that keeps one would never match and the
        // walk would go on above the pack folder.
        var root = Path.TrimEndingDirectorySeparator(Path.GetFullPath(packFolder));
        var path = Path.GetFullPath(Path.Combine(root, relativePath));
        var prefix = Path.EndsInDirectorySeparator(root) ? root :
            root + Path.DirectorySeparatorChar;
        if (!path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException($"Keep the {what} inside the pack.");
        for (var component = path; component != null &&
            !component.Equals(root, StringComparison.OrdinalIgnoreCase);
            component = Path.GetDirectoryName(component))
        {
            FileAttributes attributes;
            try { attributes = File.GetAttributes(component); }
            catch (FileNotFoundException) { continue; }
            catch (DirectoryNotFoundException) { continue; }
            if ((attributes & FileAttributes.ReparsePoint) != 0)
                throw new InvalidDataException(
                    $"Replace the {what} link with a regular file inside the pack.");
        }
    }

    private static long? HudImageBytes(string packFolder, string image,
        uint maxSide = 8192, string what = "image")
    {
        RefuseLinkedFiles(packFolder, image, what);
        var path = Path.Combine(packFolder, image);
        FileAttributes attributes;
        try { attributes = File.GetAttributes(path); }
        catch (FileNotFoundException) { return null; }
        catch (DirectoryNotFoundException) { return null; }
        if ((attributes & (FileAttributes.Directory | FileAttributes.Device)) != 0)
            throw new InvalidDataException($"Replace the {what} with a regular file.");

        using var stream = File.OpenRead(path);
        return ValidateHudImageHeaderWithin(stream, maxSide);
    }

    // Kept separate from path access so a bounded stream can verify the read contract.
    internal static long ValidateHudImageHeader(Stream stream) =>
        ValidateHudImageHeaderWithin(stream, 8192);

    internal static long ValidateHudImageHeaderWithin(Stream stream, uint maxSide)
    {
        long size = stream.Length;
        Span<byte> header = stackalloc byte[28];
        if (stream.ReadAtLeast(header, header.Length, throwOnEndOfStream: false) != header.Length)
            throw new InvalidDataException("Supply the complete 28-byte MW3H-v1 header.");
        if (!header[..4].SequenceEqual("MW3H"u8))
            throw new InvalidDataException("Supply an MW3H-v1 image beginning with MW3H.");
        uint width = BinaryPrimitives.ReadUInt32LittleEndian(header[4..]);
        uint height = BinaryPrimitives.ReadUInt32LittleEndian(header[8..]);
        if (width < 1 || width > maxSide || height < 1 || height > maxSide)
            throw new InvalidDataException($"Use image width and height from 1 to {maxSide}.");
        float u0 = BinaryPrimitives.ReadSingleLittleEndian(header[12..]);
        float v0 = BinaryPrimitives.ReadSingleLittleEndian(header[16..]);
        float u1 = BinaryPrimitives.ReadSingleLittleEndian(header[20..]);
        float v1 = BinaryPrimitives.ReadSingleLittleEndian(header[24..]);
        if (!(float.IsFinite(u0) && float.IsFinite(v0) && float.IsFinite(u1) &&
            float.IsFinite(v1) && 0 <= u0 && u0 < u1 && u1 <= 1 &&
            0 <= v0 && v0 < v1 && v1 <= 1))
            throw new InvalidDataException(
                "Use finite UVs with 0 <= u0 < u1 <= 1 and 0 <= v0 < v1 <= 1.");
        long decodedBytes = (long)width * height * 4;
        if (size != 28 + decodedBytes)
            throw new InvalidDataException(
                "Supply exactly width * height * 4 pixel bytes after the header.");
        return decodedBytes;
    }

    // What a bad pack can make the HUD checks throw: filesystem failures, invalid UTF-8,
    // invalid JSON, and the checks' own InvalidDataException. Anything else is a defect
    // in the check and must stay visible instead of reading as a bad pack.
    private static bool IsPackFault(Exception error) =>
        error is IOException or UnauthorizedAccessException or InvalidDataException or
            JsonException or DecoderFallbackException;

    private static List<PackProblem> HudRegistryProblems(string packFolder, JsonElement visual,
        int index, Dictionary<string, JsonElement> fileTable, long registryLimit, long decodedLimit)
    {
        var registryPath = visual.GetProperty("files").GetProperty("registry").GetString()!;
        var path = Path.Combine(packFolder, registryPath);
        var where = $"visual {index}, {registryPath}";
        if (!fileTable.ContainsKey(registryPath) || !PathIsSafe(registryPath) || !File.Exists(path))
            return new();

        var limitMessage = $"{where}: reduce the registry to at most {registryLimit} bytes";
        JsonDocument document;
        try
        {
            RefuseLinkedFiles(packFolder, registryPath, "registry");
            if (new FileInfo(path).Length > registryLimit)
                return new() { new("hud-limit-exceeded", limitMessage) };
            using var stream = File.OpenRead(path);
            // Read in small pieces and stop one byte past the limit: a file growing after
            // the size check cannot evade the limit, and a small registry stays small in
            // memory.
            using var registryBytes = new MemoryStream();
            var piece = new byte[65536];
            while (registryBytes.Length <= registryLimit)
            {
                long bytesUntilOnePastLimit = registryLimit + 1 - registryBytes.Length;
                int request = (int)Math.Min(piece.Length, bytesUntilOnePastLimit);
                int pieceLength = stream.Read(piece, 0, request);
                if (pieceLength == 0) break;
                registryBytes.Write(piece, 0, pieceLength);
            }
            if (registryBytes.Length > registryLimit)
                return new() { new("hud-limit-exceeded", limitMessage) };
            var text = new UTF8Encoding(false, true).GetString(
                registryBytes.GetBuffer(), 0, (int)registryBytes.Length);
            document = JsonDocument.Parse(text, new JsonDocumentOptions { MaxDepth = 1024 });
            try { PackStorage.ValidateUniqueProperties(document.RootElement); }
            catch { document.Dispose(); throw; }
        }
        catch (Exception error) when (IsPackFault(error))
        {
            return new() { new("hud-registry-invalid",
                $"{where}: supply valid UTF-8 JSON and regular in-pack files ({error.Message})") };
        }
        using var registryLifetime = document;
        var registry = document.RootElement;
        if (registry.ValueKind == JsonValueKind.Object)
        {
            bool otherVersion = registry.TryGetProperty("schema_version", out var version) &&
                (version.ValueKind != JsonValueKind.Number || version.GetRawText() != "1");
            bool otherProfile = registry.TryGetProperty("profile", out var profile) &&
                !SupportsHudProfile(profile);
            if (otherVersion || otherProfile)
                return new() { new("hud-registry-unsupported",
                    $"{where}: use schema_version 1 and profile {HudProfile}") };
        }

        using var schema = LoadHudSchemaDocument();
        var names = schema.RootElement.GetProperty("$defs").GetProperty("artwork_name")
            .GetProperty("enum").EnumerateArray().Select(name => name.GetString()!)
            .ToHashSet(StringComparer.Ordinal);
        var imageSchema = schema.RootElement.GetProperty("properties").GetProperty("artwork")
            .GetProperty("items").GetProperty("properties").GetProperty("image");
        // Membership and path spelling are record errors, after registry-wide shape errors.
        var shape = JsonNode.Parse(schema.RootElement.GetRawText())!;
        shape["$defs"]!["artwork_name"] = new JsonObject { ["type"] = "string" };
        shape["properties"]!["artwork"]!["items"]!["properties"]!["image"] =
            new JsonObject { ["type"] = "string" };
        using var shapeSchema = JsonSerializer.SerializeToDocument(shape);
        var violations = JsonSchemaSubset.FindViolations(registry, shapeSchema.RootElement);
        if (violations.Count > 0)
            return new() { new("hud-registry-invalid",
                $"{where}: fix the registry ({ViolationDetails(violations)})") };

        var records = registry.GetProperty("artwork").EnumerateArray().ToArray();
        var seenNames = new HashSet<string>(StringComparer.Ordinal);
        foreach (var record in records)
        {
            var name = record.GetProperty("name").GetString()!;
            if (!seenNames.Add(name))
                return new() { new("hud-artwork-duplicate",
                    $"{where}, artwork '{name}': keep only one record for this name") };
        }
        var problems = new List<PackProblem>();
        var chargedImages = new HashSet<string>(StringComparer.Ordinal);
        long decodedTotal = 0;
        foreach (var record in records.OrderBy(record => record.GetProperty("name").GetString(),
            StringComparer.Ordinal))
        {
            var name = record.GetProperty("name").GetString()!;
            var image = record.GetProperty("image").GetString()!;
            var recordWhere = $"{where}, artwork '{name}', image '{image}'";
            if (!names.Contains(name))
            {
                problems.Add(new("hud-name-unknown",
                    $"{recordWhere}: choose a name from the HUD catalogue"));
                continue;
            }
            long? decodedBytes;
            try
            {
                if (!PathIsSafe(image) || JsonSchemaSubset.FindViolations(
                    JsonSerializer.SerializeToElement(image), imageSchema).Count > 0)
                    throw new InvalidDataException(
                        "Use a safe pack-relative path ending in lowercase .rgba.");
                if (!fileTable.TryGetValue(image, out var entry))
                    throw new InvalidDataException("List the image in the manifest files table.");
                decodedBytes = HudImageBytes(packFolder, image);
                if (decodedBytes == null) continue;
                if (!entry.TryGetProperty("format", out var format) ||
                    format.GetString() != "MW3H-v1")
                    throw new InvalidDataException(
                        "Declare format MW3H-v1 in the image's files entry.");
            }
            catch (Exception error) when (IsPackFault(error))
            {
                problems.Add(new("hud-resource-invalid", $"{recordWhere}: {error.Message}"));
                continue;
            }
            if (chargedImages.Contains(image)) continue;
            if (decodedBytes.Value > decodedLimit - decodedTotal)
            {
                problems.Add(new("hud-limit-exceeded",
                    $"{recordWhere}: reduce decoded HUD images to at most {decodedLimit} bytes"));
                continue;
            }
            chargedImages.Add(image);
            decodedTotal += decodedBytes.Value;
        }
        return problems;
    }
}
