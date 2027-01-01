using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

public sealed record CampaignMap(
    string Id,
    string Name,
    string Version,
    string Fingerprint,
    bool Usable,
    string? Problem,
    IReadOnlyList<CampaignMapMission> Missions);

public sealed record CampaignMapMission(CampaignMap Map, string World, int Number);

public sealed record CampaignProblem(string Code, string Message, int? Mission);

public sealed record CampaignMapLibrary(
    bool CardKeysSupported,
    bool BranchesSupported,
    bool RuntimeQueried,
    IReadOnlyList<CampaignMap> Packs);

public sealed record CampaignBuildResult(
    string Archive,
    string EntryId,
    IReadOnlyList<string> Notes);

public sealed record CampaignCheckResult(string Pack, string EntryId, string Message);

/// <summary>Runs the four campaign bridge commands and validates every reply field.</summary>
public sealed class CampaignBridge
{
    public static readonly TimeSpan MapsTimeout = BridgeClient.CheckTimeout;
    public static readonly TimeSpan ValidateTimeout = BridgeClient.CheckTimeout;
    public static readonly TimeSpan BuildTimeout = BridgeClient.BuildTimeout;
    public static readonly TimeSpan CheckTimeout = BridgeClient.CheckTimeout;

    // \z instead of $ avoids accepting a trailing newline in .NET Regex.
    private static readonly Regex EntryIdPattern =
        new(@"\A[a-z0-9][a-z0-9_-]{0,39}~[A-Za-z0-9_-]{1,32}\z", RegexOptions.Compiled);

    private readonly string bridgePath;
    private readonly BridgeClient client;

    public CampaignBridge(ModStudioLayout layout)
    {
        ArgumentNullException.ThrowIfNull(layout);
        bridgePath = layout.BridgePath;
        client = new BridgeClient(layout);
    }

    public CampaignBridge(
        string bridgePath,
        Func<IReadOnlyList<string>, TimeSpan, CancellationToken, Task<JsonObject>> run)
    {
        this.bridgePath = bridgePath;
        client = new BridgeClient(bridgePath, run);
    }

    public async Task<CampaignMapLibrary> ListMapsAsync(
        string runtime, string stock, string packLibrary,
        CancellationToken cancellation = default)
    {
        var arguments = new[]
        {
            "-I", "-B", bridgePath, "campaign-maps",
            "--runtime", Path.GetFullPath(runtime),
            "--install", Path.GetFullPath(stock),
            "--pack-library", Path.GetFullPath(packLibrary)
        };
        var result = await client.SendPackAsync(arguments, MapsTimeout, cancellation);
        var cardKeysSupported = RequireBool(result, "card_keys_supported", "campaign-maps");
        var branchesSupported = RequireBool(result, "branches_supported", "campaign-maps");
        var packsArray = RequireArray(result, "packs", "campaign-maps");
        // Optional field: older bridges omit it, and then listing packs means the game
        // was asked (an empty pack library never starts the runtime).
        bool? runtimeQueried = OptionalBool(result, "runtime_queried");
        var packs = new List<CampaignMap>(packsArray.Count);
        foreach (var item in packsArray)
        {
            if (item is not JsonObject packObject)
                throw new InvalidDataException("The bridge returned a non-object map pack entry.");
            var id = RequireString(packObject, "id", "campaign-maps pack", allowEmpty: false);
            var name = RequireString(packObject, "name", "campaign-maps pack", allowEmpty: true);
            var version = RequireString(
                packObject, "version", "campaign-maps pack", allowEmpty: true);
            var fingerprint = RequireString(
                packObject, "fingerprint", "campaign-maps pack", allowEmpty: true);
            var usable = RequireBool(packObject, "usable", "campaign-maps pack");
            var problem = RequireNullableString(packObject, "problem", "campaign-maps pack");
            var missionsArray = RequireArray(packObject, "missions", "campaign-maps pack");

            var mapMissions = new List<CampaignMapMission>(missionsArray.Count);
            var map = new CampaignMap(
                id, name, version, fingerprint, usable, problem, mapMissions.AsReadOnly());
            foreach (var missionItem in missionsArray)
            {
                if (missionItem is not JsonObject missionObject)
                    throw new InvalidDataException(
                        "The bridge returned a non-object map mission entry.");
                var world = RequireString(
                    missionObject, "world", "campaign-maps mission", allowEmpty: false);
                var number = RequireInt(missionObject, "number", "campaign-maps mission");
                if (number is < 1 or > 99)
                    throw new InvalidDataException(
                        "The bridge returned an out-of-range campaign-maps mission number.");
                mapMissions.Add(new CampaignMapMission(map, world, number));
            }
            packs.Add(map);
        }
        return new CampaignMapLibrary(
            cardKeysSupported, branchesSupported, runtimeQueried ?? packs.Count > 0,
            packs.AsReadOnly());
    }

    public async Task<IReadOnlyList<CampaignProblem>> ValidateAsync(
        string project, string runtime, string stock, string packLibrary,
        CancellationToken cancellation = default)
    {
        var arguments = new[]
        {
            "-I", "-B", bridgePath, "campaign-validate",
            "--project", Path.GetFullPath(project),
            "--runtime", Path.GetFullPath(runtime),
            "--install", Path.GetFullPath(stock),
            "--pack-library", Path.GetFullPath(packLibrary)
        };
        var result = await client.SendPackAsync(arguments, ValidateTimeout, cancellation);
        var problemsArray = RequireArray(result, "problems", "campaign-validate");
        var problems = new List<CampaignProblem>(problemsArray.Count);
        foreach (var item in problemsArray)
        {
            if (item is not JsonObject problemObject)
                throw new InvalidDataException(
                    "The bridge returned a non-object campaign problem.");
            var code = RequireString(
                problemObject, "code", "campaign-validate problem", allowEmpty: false);
            var message = RequireString(
                problemObject, "message", "campaign-validate problem", allowEmpty: false);
            var mission = RequireNullableInt(
                problemObject, "mission", "campaign-validate problem");
            if (mission is < 0)
                throw new InvalidDataException(
                    "The bridge returned a negative campaign problem mission index.");
            problems.Add(new CampaignProblem(code, message, mission));
        }
        return problems.AsReadOnly();
    }

    public async Task<CampaignBuildResult> BuildAsync(
        string project, string output, string runtime, string stock, string packLibrary,
        CancellationToken cancellation = default)
    {
        var expectedOutput = Path.TrimEndingDirectorySeparator(Path.GetFullPath(output));
        var arguments = new[]
        {
            "-I", "-B", bridgePath, "campaign-build",
            "--project", Path.GetFullPath(project),
            "--output", expectedOutput,
            "--runtime", Path.GetFullPath(runtime),
            "--install", Path.GetFullPath(stock),
            "--pack-library", Path.GetFullPath(packLibrary)
        };
        var result = await client.SendPackAsync(arguments, BuildTimeout, cancellation);
        var archive = BridgeClient.ResponsePath(result, "archive");
        var prefix = Path.EndsInDirectorySeparator(expectedOutput)
            ? expectedOutput
            : expectedOutput + Path.DirectorySeparatorChar;
        if (!archive.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)
            || !Path.GetExtension(archive).Equals(".mw3pack", StringComparison.OrdinalIgnoreCase))
        {
            throw new InvalidDataException(
                "The bridge returned an archive outside the owned output directory.");
        }
        var entry = RequireEntryId(result, "entry", "campaign-build");
        var notesArray = RequireArray(result, "notes", "campaign-build");
        var notes = new List<string>(notesArray.Count);
        foreach (var noteItem in notesArray)
        {
            if (noteItem is not JsonValue noteValue
                || noteValue.GetValueKind() != JsonValueKind.String
                || !noteValue.TryGetValue<string>(out var note)
                || note is null)
            {
                throw new InvalidDataException(
                    "The bridge returned a non-string campaign-build note.");
            }
            notes.Add(note);
        }
        return new CampaignBuildResult(archive, entry, notes.AsReadOnly());
    }

    public async Task<CampaignCheckResult> CheckAsync(
        string pack, string runtime, string stock, string packLibrary,
        CancellationToken cancellation = default)
    {
        var expectedPack = Path.GetFullPath(pack);
        var arguments = new[]
        {
            "-I", "-B", bridgePath, "campaign-check",
            "--pack", expectedPack,
            "--runtime", Path.GetFullPath(runtime),
            "--install", Path.GetFullPath(stock),
            "--pack-library", Path.GetFullPath(packLibrary)
        };
        var result = await client.SendPackAsync(arguments, CheckTimeout, cancellation);
        var checkedPack = BridgeClient.ResponsePath(result, "pack");
        if (!checkedPack.Equals(expectedPack, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The bridge checked an unexpected pack path.");
        var entry = RequireEntryId(result, "entry", "campaign-check");
        var message = RequireString(result, "message", "campaign-check", allowEmpty: true);
        return new CampaignCheckResult(checkedPack, entry, message);
    }

    private static bool RequireBool(JsonObject obj, string field, string context)
    {
        if (obj.TryGetPropertyValue(field, out var node)
            && node is JsonValue value
            && value.GetValueKind() is JsonValueKind.True or JsonValueKind.False
            && value.TryGetValue<bool>(out var flag))
        {
            return flag;
        }
        throw new InvalidDataException($"The bridge returned a malformed {context} '{field}'.");
    }

    // Returns null when the field is absent or malformed, for optional reply fields that
    // older bridges never sent.
    private static bool? OptionalBool(JsonObject obj, string field)
    {
        if (obj.TryGetPropertyValue(field, out var node)
            && node is JsonValue value
            && value.GetValueKind() is JsonValueKind.True or JsonValueKind.False
            && value.TryGetValue<bool>(out var flag))
        {
            return flag;
        }
        return null;
    }

    private static string RequireString(
        JsonObject obj, string field, string context, bool allowEmpty)
    {
        if (obj.TryGetPropertyValue(field, out var node)
            && node is JsonValue value
            && value.GetValueKind() == JsonValueKind.String
            && value.TryGetValue<string>(out var text)
            && text is not null
            && (allowEmpty || !string.IsNullOrWhiteSpace(text)))
        {
            return text;
        }
        throw new InvalidDataException($"The bridge returned a malformed {context} '{field}'.");
    }

    private static string? RequireNullableString(JsonObject obj, string field, string context)
    {
        if (!obj.TryGetPropertyValue(field, out var node))
            throw new InvalidDataException($"The bridge omitted {context} '{field}'.");
        if (node is null)
            return null;
        if (node is JsonValue value
            && value.GetValueKind() == JsonValueKind.String
            && value.TryGetValue<string>(out var text))
        {
            return text;
        }
        throw new InvalidDataException($"The bridge returned a malformed {context} '{field}'.");
    }

    private static int RequireInt(JsonObject obj, string field, string context)
    {
        if (obj.TryGetPropertyValue(field, out var node)
            && node is JsonValue value
            && value.GetValueKind() == JsonValueKind.Number
            && value.TryGetValue<int>(out var number))
        {
            return number;
        }
        throw new InvalidDataException($"The bridge returned a malformed {context} '{field}'.");
    }

    private static int? RequireNullableInt(JsonObject obj, string field, string context)
    {
        if (!obj.TryGetPropertyValue(field, out var node))
            throw new InvalidDataException($"The bridge omitted {context} '{field}'.");
        if (node is null)
            return null;
        if (node is JsonValue value
            && value.GetValueKind() == JsonValueKind.Number
            && value.TryGetValue<int>(out var number))
        {
            return number;
        }
        throw new InvalidDataException($"The bridge returned a malformed {context} '{field}'.");
    }

    private static JsonArray RequireArray(JsonObject obj, string field, string context)
    {
        if (obj.TryGetPropertyValue(field, out var node) && node is JsonArray array)
            return array;
        throw new InvalidDataException($"The bridge returned a malformed {context} '{field}'.");
    }

    private static string RequireEntryId(JsonObject obj, string field, string context)
    {
        var entry = RequireString(obj, field, context, allowEmpty: false);
        if (!EntryIdPattern.IsMatch(entry))
            throw new InvalidDataException($"The bridge returned an invalid {context} entry ID.");
        return entry;
    }
}
