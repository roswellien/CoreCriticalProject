using System.IO;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

/// <summary>Saved edits are separate from the immutable decoded MW3 definition.</summary>
public static class DonorLoadout
{
    public static JsonObject Create() => new()
    {
        ["version"] = 1,
        ["definition_sha256"] = null,
        ["configurations"] = new JsonObject(),
        ["equipment"] = new JsonObject(),
        ["canned_effects"] = new JsonObject(),
        ["omissions"] = new JsonArray()
    };

    internal static void Validate(JsonObject loadout)
    {
        string[] fields = ["version", "definition_sha256", "configurations", "equipment",
            "canned_effects", "omissions"];
        if (loadout.Count != fields.Length || fields.Any(field => !loadout.ContainsKey(field))
            || loadout["version"] is not JsonValue version
            || !version.TryGetValue<int>(out var value) || value != 1)
            throw new InvalidDataException("loadout.json must be a version 1 donor loadout.");
        if (loadout["definition_sha256"] is { } digest
            && (digest is not JsonValue hash || !hash.TryGetValue<string>(out var text)
                || !Regex.IsMatch(text, @"\A[0-9a-f]{64}\z")))
            throw new InvalidDataException("loadout.json has an invalid definition digest.");
        foreach (var (field, maximum) in new[] { ("configurations", 256), ("equipment", 4096), ("canned_effects", 1024) })
        {
            if (loadout[field] is not JsonObject entries || entries.Count > maximum
                || entries.Any(entry => entry.Value is not JsonObject
                    || !IsStableId(JsonValue.Create(entry.Key))))
                throw new InvalidDataException($"loadout.json {field} must be keyed by stable IDs.");
            if (loadout["definition_sha256"] is null && entries.Count != 0)
                throw new InvalidDataException("Loadout edits require the decoded definition digest.");
            foreach (var entry in entries)
            {
                switch (field)
                {
                    case "configurations": ValidateConfiguration(entry.Value); break;
                    case "equipment":
                        var equipment = ValidateRecord(entry.Value, ["configuration", "kind", "location", "count", "remove"], []);
                        RequireIds(equipment, ["configuration", "kind", "location"]);
                        RequireCount(equipment["count"]);
                        RequireBoolean(equipment["remove"]);
                        break;
                    case "canned_effects":
                        var effect = ValidateRecord(entry.Value, ["configuration", "effect", "remove"], []);
                        RequireIds(effect, ["configuration", "effect"]);
                        RequireBoolean(effect["remove"]);
                        break;
                }
            }
        }
        if (loadout["omissions"] is not JsonArray omissions
            || omissions.Any(item => item is not JsonValue omission
                || !omission.TryGetValue<string>(out var text) || string.IsNullOrWhiteSpace(text))
            || omissions.Count > 2
            || omissions.Any(item => item!.GetValue<string>() is not ("narc_visual" or "chassis_voice"))
            || (loadout["definition_sha256"] is null && omissions.Count != 0)
            || omissions.Select(item => item!.GetValue<string>()).Distinct().Count() != omissions.Count)
            throw new InvalidDataException("loadout.json omissions must be unique stable IDs.");
    }

    internal static bool IsStableId(JsonNode? node) => node is JsonValue value
        && value.TryGetValue<string>(out var text)
        && Regex.IsMatch(text, @"\A[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}\z");

    internal static void ValidateMap(JsonNode? node, int maximum, Action<JsonNode?> validate)
    {
        if (node is not JsonObject entries || entries.Count > maximum)
            throw new InvalidDataException("Expected a bounded stable-ID object.");
        foreach (var entry in entries)
        {
            if (!IsStableId(JsonValue.Create(entry.Key))) throw new InvalidDataException("Invalid stable ID.");
            validate(entry.Value);
        }
    }

    internal static JsonObject ValidateRecord(JsonNode? node, string[] required, string[] optional)
    {
        if (node is not JsonObject record || required.Any(field => !record.ContainsKey(field))
            || record.Any(field => !required.Contains(field.Key) && !optional.Contains(field.Key)))
            throw new InvalidDataException("Missing or unknown donor record fields.");
        return record;
    }

    internal static void ValidateIds(JsonNode? node, int maximum)
    {
        if (node is not JsonArray ids || ids.Count > maximum || ids.Any(id => !IsStableId(id))
            || ids.Select(id => id!.GetValue<string>()).Distinct(StringComparer.Ordinal).Count() != ids.Count)
            throw new InvalidDataException("Expected unique stable IDs within the collection limit.");
    }

    private static void ValidateConfiguration(JsonNode? node)
    {
        var configuration = ValidateRecord(node, [], ["label", "mass", "armor", "equipment"]);
        if (configuration.ContainsKey("label") && (configuration["label"] is not JsonValue label
            || !label.TryGetValue<string>(out var text) || text.Length is < 1 or > 1024))
            throw new InvalidDataException("Invalid configuration label.");
        if (configuration["mass"] is { } mass && (mass is not JsonValue number
            || !number.TryGetValue<double>(out double amount) || !double.IsFinite(amount) || amount <= 0 || amount > 1e12))
            throw new InvalidDataException("Invalid configuration mass.");
        if (configuration.ContainsKey("armor")) ValidateMap(configuration["armor"], 256, RequireCount);
        if (configuration.ContainsKey("equipment")) ValidateIds(configuration["equipment"], 256);
    }

    private static void RequireIds(JsonObject record, string[] fields)
    {
        if (fields.Any(field => !IsStableId(record[field]))) throw new InvalidDataException("Invalid donor entry ID.");
    }

    private static void RequireCount(JsonNode? node)
    {
        if (node is not JsonValue value || !value.TryGetValue<int>(out int count) || count is < 0 or > 536870912)
            throw new InvalidDataException("Invalid donor equipment or armor count.");
    }

    private static void RequireBoolean(JsonNode? node)
    {
        if (node is not JsonValue value || !value.TryGetValue<bool>(out _))
            throw new InvalidDataException("Donor remove must be true or false.");
    }
}
