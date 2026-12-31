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
                || !Regex.IsMatch(text, "^[0-9a-f]{64}$")))
            throw new InvalidDataException("loadout.json has an invalid definition digest.");
        foreach (var (field, maximum) in new[] { ("configurations", 256), ("equipment", 4096), ("canned_effects", 1024) })
        {
            if (loadout[field] is not JsonObject entries || entries.Count > maximum
                || entries.Any(entry => entry.Value is not JsonObject
                    || !Regex.IsMatch(entry.Key, "^[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}$")))
                throw new InvalidDataException($"loadout.json {field} must be keyed by stable IDs.");
            if (loadout["definition_sha256"] is null && entries.Count != 0)
                throw new InvalidDataException("Loadout edits require the decoded definition digest.");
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
}
