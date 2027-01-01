using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Reads games/mw3/mod-tools/editor/core/map_support.json so Mod Studio only offers object
/// types the game can actually place on each base, and knows the support state, tracking issue
/// and modder-facing note of every project field.
/// </summary>
public sealed class MapSupport
{
    public const string ExpectedSchema = "mw3-map-support-v1";

    public sealed record FieldSupport(string Key, string State, int? Issue, string Note)
    {
        public bool WorksInGame => string.Equals(State, "game", StringComparison.Ordinal);
    }

    private static readonly Dictionary<string, string> FieldNames = new(StringComparer.Ordinal)
    {
        ["terrain.heights"] = "ground heights", ["objects.placement"] = "objects",
        ["objects.combat"] = "side, health and computer pilot of objects",
        ["objects.objective"] = "objects marked as an objective", ["spawn"] = "start position",
        ["nav"] = "nav points", ["triggers"] = "triggers",
        ["triggers.evac_complete"] = "evacuation triggers",
        ["triggers.sound_alarm"] = "alarm triggers",
        ["triggers.radio_callout"] = "radio message triggers",
        ["triggers.minefield_detonate"] = "minefields", ["triggers.spawn_ambush"] = "ambushes",
        ["enemies"] = "enemy mechs", ["enemies.stance"] = "behaviour of enemies",
        ["enemies.range"] = "fighting range of enemies", ["enemies.health"] = "health of enemies",
        ["enemies.skill"] = "skill of enemies", ["enemies.retreat"] = "retreat of enemies",
        ["objectives"] = "goals", ["briefing"] = "briefing", ["music"] = "music",
        ["drop_config.player"] = "player's mech", ["drop_config.lance"] = "lancemates",
        ["drop_config.drop_type"] = "drop type", ["drop_config.tonnage"] = "drop tonnage",
        ["lighting.time_of_day"] = "time of day", ["lighting.sun"] = "sun and shadows",
        ["lighting.sky"] = "sky", ["lighting.haze"] = "haze", ["lighting.fog"] = "fog",
        ["lighting.rain"] = "rain", ["lighting.weather"] = "other weather",
        ["textures"] = "ground textures"
    };

    /// <summary>What a row of the table is called on the screen, or the row's own key.</summary>
    public static string NameOf(string field) => FieldNames.GetValueOrDefault(field, field);

    private static readonly IReadOnlyDictionary<string, int?> EmptyObjects =
        new Dictionary<string, int?>(StringComparer.Ordinal);

    private readonly Dictionary<string, string> states;
    private readonly Dictionary<string, FieldSupport> fields;
    private readonly Dictionary<string, IReadOnlyDictionary<string, int?>> objectsByBase;

    private MapSupport(
        Dictionary<string, string> states,
        Dictionary<string, FieldSupport> fields,
        int? objectLimit,
        Dictionary<string, IReadOnlyDictionary<string, int?>> objectsByBase)
    {
        this.states = states;
        this.fields = fields;
        ObjectLimit = objectLimit;
        this.objectsByBase = objectsByBase;
    }

    /// <summary>Total objects a map can place across all types, or null when uncapped.</summary>
    public int? ObjectLimit { get; }

    public IReadOnlyDictionary<string, string> States => states;

    public IReadOnlyDictionary<string, FieldSupport> Fields => fields;

    public IReadOnlyDictionary<string, IReadOnlyDictionary<string, int?>> ObjectsByBase =>
        objectsByBase;

    public static string PathFrom(ModStudioLayout layout)
    {
        ArgumentNullException.ThrowIfNull(layout);
        return PathFromToolsRoot(layout.ToolsRoot);
    }

    public static string PathFromToolsRoot(string toolsRoot)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(toolsRoot);
        return Path.Combine(
            toolsRoot, "games", "mw3", "mod-tools", "editor", "core", "map_support.json");
    }

    public static MapSupport Load(ModStudioLayout layout) => LoadFile(PathFrom(layout));

    public static MapSupport LoadFile(string path)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(path);
        if (!File.Exists(path))
            throw new FileNotFoundException(
                "Map support metadata (map_support.json) is missing. Reinstall Mod Tools.",
                path);
        return Parse(File.ReadAllText(path), Path.GetFileName(path));
    }

    public static MapSupport Parse(string json, string sourceName = "map_support.json")
    {
        ArgumentNullException.ThrowIfNull(json);
        JsonObject root;
        try
        {
            root = JsonNode.Parse(json) as JsonObject
                ?? throw new InvalidDataException($"{sourceName} must be a JSON object.");
        }
        catch (JsonException error)
        {
            throw new InvalidDataException($"Malformed {sourceName}: {error.Message}", error);
        }

        var schema = ReadRequiredString(root, "schema", sourceName);
        if (!string.Equals(schema, ExpectedSchema, StringComparison.Ordinal))
            throw new InvalidDataException(
                $"{sourceName} schema '{schema}' is not supported; expected '{ExpectedSchema}'.");

        var states = ParseStates(root, sourceName);
        var fields = ParseFields(root, states, sourceName);
        var objectLimit = ReadOptionalWholeLimit(root, "object_limit", sourceName);
        var objectsByBase = ParseObjects(root, sourceName);
        return new MapSupport(states, fields, objectLimit, objectsByBase);
    }

    public FieldSupport? Field(string key) =>
        fields.TryGetValue(key, out var support) ? support : null;

    public IReadOnlyDictionary<string, int?> ObjectsForBase(string baseOperation)
    {
        var resolved = MapBases.ResolveAlias(baseOperation) ?? baseOperation;
        return objectsByBase.TryGetValue(resolved, out var allowed) ? allowed : EmptyObjects;
    }

    public bool CanPlaceObject(string baseOperation, string assetType)
    {
        var allowed = ObjectsForBase(baseOperation);
        if (!allowed.TryGetValue(assetType, out var limit))
            return false;
        return limit is null || limit.Value > 0;
    }

    /// <summary>
    /// Null when every object type and count can be placed on the given base, otherwise a
    /// modder-facing explanation of why it cannot.
    /// </summary>
    public string? CheckLayoutPlacement(
        string baseOperation, IReadOnlyDictionary<string, int> countsByType)
    {
        ArgumentNullException.ThrowIfNull(countsByType);
        if (countsByType.Count == 0)
            return null;

        var resolved = MapBases.ResolveAlias(baseOperation) ?? baseOperation;
        var allowed = ObjectsForBase(resolved);
        if (allowed.Count == 0)
            return $"Base '{resolved}' does not support placing objects in the game yet.";

        int total = 0;
        foreach (var (assetType, count) in countsByType)
        {
            if (count <= 0) continue;
            total += count;
            if (!allowed.TryGetValue(assetType, out var maxForType))
                return $"Base '{resolved}' cannot place '{assetType}' objects yet.";
            if (maxForType is int limit && count > limit)
                return $"Base '{resolved}' allows at most {limit} '{assetType}' object(s); "
                    + $"this layout has {count}.";
        }
        if (ObjectLimit is int totalLimit && total > totalLimit)
            return $"Base '{resolved}' allows at most {totalLimit} object(s); "
                + $"this layout has {total}.";
        return null;
    }

    private static Dictionary<string, string> ParseStates(JsonObject root, string sourceName)
    {
        if (root["states"] is not JsonObject statesObj)
            throw new InvalidDataException($"{sourceName} \"states\" must be an object.");
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var (key, node) in statesObj)
        {
            if (node is not JsonValue value
                || value.GetValueKind() != JsonValueKind.String
                || !value.TryGetValue<string>(out var description))
            {
                throw new InvalidDataException(
                    $"{sourceName} states.\"{key}\" must be a string.");
            }
            result[key] = description;
        }
        return result;
    }

    private static Dictionary<string, FieldSupport> ParseFields(
        JsonObject root, Dictionary<string, string> states, string sourceName)
    {
        if (root["fields"] is not JsonObject fieldsObj)
            throw new InvalidDataException($"{sourceName} \"fields\" must be an object.");
        var result = new Dictionary<string, FieldSupport>(StringComparer.Ordinal);
        foreach (var (key, node) in fieldsObj)
        {
            if (node is not JsonObject entry)
                throw new InvalidDataException(
                    $"{sourceName} fields.\"{key}\" must be an object.");
            var state = ReadRequiredString(entry, "state", $"{sourceName} fields.\"{key}\"");
            int? issue = ReadOptionalPositiveInt(entry, "issue", $"{sourceName} fields.\"{key}\"");
            var explicitNote = ReadOptionalString(entry, "note", $"{sourceName} fields.\"{key}\"");
            var note = explicitNote
                ?? (states.TryGetValue(state, out var stateNote) ? stateNote : state);
            result[key] = new FieldSupport(key, state, issue, note);
        }
        return result;
    }

    private static Dictionary<string, IReadOnlyDictionary<string, int?>> ParseObjects(
        JsonObject root, string sourceName)
    {
        if (root["objects"] is not JsonObject objectsObj)
            throw new InvalidDataException($"{sourceName} \"objects\" must be an object.");
        var result = new Dictionary<string, IReadOnlyDictionary<string, int?>>(
            StringComparer.Ordinal);
        foreach (var (baseId, baseNode) in objectsObj)
        {
            if (baseNode is not JsonObject typesObj)
                throw new InvalidDataException(
                    $"{sourceName} objects.\"{baseId}\" must be an object.");
            var allowed = new Dictionary<string, int?>(StringComparer.Ordinal);
            foreach (var (assetType, limitNode) in typesObj)
            {
                allowed[assetType] = ParseOptionalLimitNode(
                    limitNode, $"{sourceName} objects.\"{baseId}\".\"{assetType}\"");
            }
            result[baseId] = allowed;
        }
        return result;
    }

    private static string ReadRequiredString(JsonObject obj, string key, string label)
    {
        if (!obj.TryGetPropertyValue(key, out var node)
            || node is not JsonValue value
            || value.GetValueKind() != JsonValueKind.String
            || !value.TryGetValue<string>(out var text)
            || string.IsNullOrEmpty(text))
        {
            throw new InvalidDataException($"{label} \"{key}\" must be a non-empty string.");
        }
        return text;
    }

    private static string? ReadOptionalString(JsonObject obj, string key, string label)
    {
        if (!obj.TryGetPropertyValue(key, out var node) || node is null)
            return null;
        if (node is not JsonValue value
            || value.GetValueKind() != JsonValueKind.String
            || !value.TryGetValue<string>(out var text))
        {
            throw new InvalidDataException($"{label} \"{key}\" must be a string.");
        }
        return text;
    }

    private static int? ReadOptionalPositiveInt(JsonObject obj, string key, string label)
    {
        if (!obj.TryGetPropertyValue(key, out var node) || node is null)
            return null;
        if (node is not JsonValue value
            || value.GetValueKind() != JsonValueKind.Number
            || !value.TryGetValue<int>(out var number)
            || number <= 0)
        {
            throw new InvalidDataException($"{label} \"{key}\" must be a positive integer.");
        }
        return number;
    }

    private static int? ReadOptionalWholeLimit(JsonObject obj, string key, string label)
    {
        if (!obj.TryGetPropertyValue(key, out var node))
            return null;
        return ParseOptionalLimitNode(node, $"{label} \"{key}\"");
    }

    private static int? ParseOptionalLimitNode(JsonNode? node, string label)
    {
        if (node is null)
            return null;
        if (node is not JsonValue value
            || value.GetValueKind() != JsonValueKind.Number
            || !value.TryGetValue<int>(out var number)
            || number < 0)
        {
            throw new InvalidDataException($"{label} must be null or a non-negative integer.");
        }
        return number;
    }
}
