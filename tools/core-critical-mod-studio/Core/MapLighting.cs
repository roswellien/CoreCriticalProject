using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <param name="Count">How many numbers it holds: 3 for a colour, 0 for a switch.</param>
/// <param name="Group">Its group in map_support.json, or null when it has none.</param>
public sealed record MapLightingField(
    string Name, int Count, double Least, double Most, string? Group);

public sealed record MapLightingPreset(string Id, string Title, JsonObject Values);

/// <summary>The values an earlier version's preset or time of day had, and today's.</summary>
public sealed record MapLightingCorrection(string Title, JsonObject Old, JsonObject New);

/// <summary>
/// What a map's lighting can be. The map tools describe it, so Studio has no copy of their limits
/// and formulas.
/// </summary>
/// <param name="Day">The values for each step of a day, from midnight on.</param>
public sealed record MapLightingChoices(IReadOnlyList<MapLightingField> Fields,
    JsonObject Defaults, IReadOnlyList<MapLightingPreset> Presets, IReadOnlyList<JsonObject> Day)
{
    public IReadOnlyList<MapLightingCorrection> Corrections { get; init; } = [];

    /// <summary>What an earlier version took for a field that a project doesn't have.</summary>
    public JsonObject OldDefaults { get; init; } = Defaults;

    public double HoursPerStep => 24.0 / Day.Count;

    public static MapLightingChoices Read(JsonObject reply)
    {
        try
        {
            var fields = new List<MapLightingField>();
            foreach (var item in reply["fields"]!.AsArray())
            {
                var name = item!["name"]!.GetValue<string>();
                // A colour has 3 numbers, a switch 0; anything else can't be shown.
                if (!JsonNumber.TryRead(item["count"], out var count)
                    || count < 0 || count > 3)
                    throw new InvalidOperationException(
                        $"The lighting field {name} has a count outside 0 to 3.");
                fields.Add(new MapLightingField(name, (int)count, item["least"]!.GetValue<double>(),
                    item["most"]!.GetValue<double>(), item["group"]?.GetValue<string>()));
            }
            var presets = reply["presets"]!.AsArray().Select(item => new MapLightingPreset(
                item!["id"]!.GetValue<string>(), item["title"]!.GetValue<string>(),
                RequireNoNulls(item["values"]!.AsObject(), "a preset"))).ToList();
            var day = reply["day"]!.AsArray().Select(item =>
                RequireNoNulls(item!.AsObject(), "a step of the day")).ToList();
            if (fields.Count == 0 || day.Count == 0) throw new InvalidOperationException("It is empty.");
            var corrections = (reply["replaced"]?.AsArray() ?? []).Select(item =>
                new MapLightingCorrection(item!["title"]!.GetValue<string>(),
                    item["old"]!.AsObject(), item["new"]!.AsObject())).ToList();
            return new MapLightingChoices(fields, reply["defaults"]!.AsObject(), presets, day)
            {
                Corrections = corrections,
                OldDefaults = (reply["old_defaults"] ?? reply["defaults"])!.AsObject()
            };
        }
        catch (Exception error) when (error is InvalidOperationException or NullReferenceException
            or FormatException)
        {
            throw new InvalidDataException("The map tools described the lighting wrongly.", error);
        }
    }

    // An explicit null is a value of its own, and no field of a preset or a day step may hold one.
    private static JsonObject RequireNoNulls(JsonObject values, string what)
    {
        foreach (var (key, value) in values)
            if (value is null)
                throw new InvalidOperationException($"The {what} has a null value for {key}.");
        return values;
    }
}

/// <summary>
/// The lighting of one map project. Without any, the map keeps the lighting of its base operation,
/// which isn't the same as having the default values.
/// </summary>
public sealed class MapLighting(MapProject project, MapLightingChoices choices)
{
    public const string Field = "lighting";

    // The browser editor's first version used these names for two of the fields.
    private static readonly Dictionary<string, string> OldNames = new()
    {
        ["sun_strength"] = "strength", ["ambient_strength"] = "ambient"
    };

    private MapLightingCorrection? corrected;

    public MapLightingChoices Choices => choices;

    /// <summary>What to say while the map has the values that UseCorrected gave it.</summary>
    public string? CorrectedNote =>
        corrected is not null && Matches(corrected.New, choices.Defaults)
        ? $"This map had the old values of \"{corrected.Title}\", which were too dark in the game. "
            + "It has the corrected ones now. Undo brings the old ones back."
        : null;

    public bool IsOwn => project.Document[Field] is not null;

    public void UseBase() =>
        project.SetDocumentField([], Field, null, "Use the base map's lighting");

    public void UseOwn()
    {
        if (!IsOwn)
            project.SetDocumentField([], Field, choices.Defaults.DeepClone(), "Use own lighting");
    }

    public double TimeOfDay => Numbers("time_of_day") is [var hour] ? hour : 0;

    /// <summary>The numbers of a field, or null when the project holds something else there.</summary>
    public double[]? Numbers(string name)
    {
        var value = Value(name);
        if (value is JsonArray array)
        {
            var numbers = array.Select(NumberOf).ToList();
            return numbers.Contains(null) ? null : numbers.Select(number => number!.Value).ToArray();
        }
        return NumberOf(value) is { } single ? [single] : null;
    }

    public bool Flag(string name) =>
        Value(name) is JsonValue value && value.TryGetValue<bool>(out var flag) && flag;

    public void Set(string name, double[] numbers, string label, string? mergeKey = null)
    {
        JsonNode value = numbers.Length == 1 ? JsonValue.Create(numbers[0])
            : new JsonArray(numbers.Select(number => (JsonNode)JsonValue.Create(number)).ToArray());
        Store([(name, value)], label, mergeKey);
    }

    public void Set(string name, bool flag, string label) =>
        Store([(name, JsonValue.Create(flag))], label, null);

    /// <summary>Takes over all values of a preset or a time of day, as one undo step.</summary>
    public void Apply(JsonObject values, string label, string? mergeKey = null) =>
        Store(values.Select(pair => (pair.Key, pair.Value!.DeepClone())).ToList(), label, mergeKey);

    /// <summary>
    /// Replaces a preset's or a time's old values with the corrected ones, as one undo step. A map
    /// whose lighting was changed by hand in any way keeps it.
    /// </summary>
    public void UseCorrected()
    {
        var found = choices.Corrections.FirstOrDefault(
            item => Matches(item.Old, choices.OldDefaults));
        if (found is null) return;
        corrected = found;
        Apply(found.New, $"Use the corrected lighting of {found.Title}");
    }

    /// <summary>Called when a drag or a held key ends, so that the next one is its own undo step.</summary>
    public void EndMerge() => project.History.BreakMerge();

    /// <summary>What the game can't take. The map tools would change it without a word.</summary>
    public IReadOnlyList<string> Problems()
    {
        if (!IsOwn) return [];
        if (project.Document[Field] is not JsonObject) return ["The lighting isn't readable."];
        var problems = new List<string>();
        foreach (var field in choices.Fields)
        {
            var name = MapLightingNames.Of(field.Name);
            if (field.Count == 0)
            {
                if (Value(field.Name)?.GetValueKind() is not (JsonValueKind.True or JsonValueKind.False))
                    problems.Add($"{name} isn't readable.");
                continue;
            }
            // A field of one number doesn't take an array.
            if (field.Count == 1 && Value(field.Name) is JsonArray)
            {
                problems.Add($"{name} isn't readable.");
                continue;
            }
            var numbers = Numbers(field.Name);
            if (numbers?.Length != field.Count) problems.Add($"{name} isn't readable.");
            else if (numbers.Any(number => number < field.Least || number > field.Most))
                problems.Add(string.Create(CultureInfo.InvariantCulture,
                    $"{name} must be {field.Least:0.##} to {field.Most:0.##}."));
        }
        if (Numbers("horizon_low") is [var low] && Numbers("horizon_high") is [var high] && low >= high
            && !(Flag("is_interior") && low == 0 && high == 0))
            problems.Add("The lower edge of the horizon must be below its upper edge.");
        // The time of day isn't one of the fields the map tools describe, but the game refuses
        // one that isn't a number from 0 to 24 (validate_environment in environment.py).
        var timeName = MapLightingNames.Of("time_of_day");
        if (Numbers("time_of_day") is not [var hour])
            problems.Add($"{timeName} isn't readable.");
        else if (hour < 0 || hour > 24)
            problems.Add($"{timeName} must be 0 to 24.");
        return problems;
    }

    internal bool Matches(JsonObject values, JsonObject defaults) =>
        project.Document[Field] is JsonObject own && values.All(pair =>
            // The name is only a label: the browser editor gives the same values other names.
            pair.Key == "preset_name"
                || IsSame(ValueIn(own, NameIn(own, pair.Key), defaults[pair.Key]), pair.Value));

    private static bool IsSame(JsonNode? saved, JsonNode? wanted)
    {
        if (saved is JsonArray one && wanted is JsonArray other)
            return one.Count == other.Count
                && one.Zip(other).All(pair => IsSame(pair.First, pair.Second));
        if (NumberOf(saved) is { } number && NumberOf(wanted) is { } expected)
            return Math.Abs(number - expected) < 1e-6;
        return JsonNode.DeepEquals(saved, wanted);
    }

    private JsonNode? Value(string name)
    {
        var own = project.Document[Field] as JsonObject;
        if (own is null) return choices.Defaults[name];
        var key = NameIn(own, name);
        // An explicit JSON null is not a missing key: it reads as null, and Problems names it.
        return own.ContainsKey(key) ? own[key] : choices.Defaults[name];
    }

    // The saved value of a key, or the default when the key is missing; an explicit null stays.
    private static JsonNode? ValueIn(JsonObject own, string key, JsonNode? fallback) =>
        own.ContainsKey(key) ? own[key] : fallback;

    private static string NameIn(JsonObject own, string name) =>
        !own.ContainsKey(name) && OldNames.TryGetValue(name, out var old) && own.ContainsKey(old)
            ? old : name;

    private void Store(
        IReadOnlyList<(string Name, JsonNode Value)> values, string label, string? mergeKey)
    {
        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>();
        if (project.Document[Field] is not JsonObject own)
            edits.Add((project.Document, Field, own = []));
        foreach (var (name, value) in values) edits.Add((own, NameIn(own, name), value));
        project.EditFields(label, mergeKey, edits);
    }

    private static double? NumberOf(JsonNode? node) =>
        JsonNumber.TryRead(node, out var number) ? number : null;
}

/// <summary>What the lighting fields and their groups are called on the screen.</summary>
public static class MapLightingNames
{
    private static readonly Dictionary<string, string> Fields = new()
    {
        ["time_of_day"] = "Time of day",
        ["azimuth"] = "Sun direction (degrees)", ["elevation"] = "Sun height (degrees)",
        ["sun_color"] = "Sun colour", ["sun_strength"] = "Sun strength",
        ["ambient_color"] = "Ambient colour", ["ambient_strength"] = "Ambient strength",
        ["night_world_gain"] = "Brightness of unlit surfaces", ["shadows"] = "Shadows",
        ["shadow_range"] = "Shadow range (m)", ["shadow_bias"] = "Shadow bias",
        ["shadow_darkness"] = "Shadow darkness", ["sky_tint"] = "Sky colour",
        ["sky_brightness"] = "Sky brightness", ["sky_glow_color"] = "Glow colour",
        ["sky_glow_strength"] = "Glow strength", ["sky_glow_focus"] = "Glow focus",
        ["sky_grade"] = "Sky grading", ["horizon_low"] = "Horizon, lower edge",
        ["horizon_high"] = "Horizon, upper edge", ["haze_color"] = "Haze colour",
        ["haze_scale"] = "Haze scale", ["fog_distance"] = "Fog distance (m)",
        ["rain_intensity"] = "Rain", ["wet_reflection"] = "Wet ground",
        ["has_lightning"] = "Lightning", ["valley_fog_altitude"] = "Valley fog height (m)",
        ["valley_fog_density"] = "Valley fog density", ["dust_intensity"] = "Dust",
        ["smog_intensity"] = "Smog", ["heat_shimmer"] = "Heat shimmer",
        ["volcanic_ash"] = "Volcanic ash", ["lava_glow"] = "Lava glow",
        ["is_interior"] = "Indoors, without a sky"
    };

    private static readonly Dictionary<string, string> Groups = new()
    {
        ["time_of_day"] = "Time of day", ["sun"] = "Sun, ambient light and shadows",
        ["sky"] = "Sky", ["haze"] = "Haze", ["fog"] = "Fog", ["rain"] = "Rain",
        ["weather"] = "Other weather"
    };

    // A field that a newer version of the map tools adds still shows, under its own name.
    public static string Of(string field) => Fields.GetValueOrDefault(field, field);
    public static string OfGroup(string? group) =>
        group is null ? "Indoors" : Groups.GetValueOrDefault(group, group);
}

/// <summary>The direction and colours that the map view can show of a map's lighting.</summary>
/// <param name="ToSun">Points from the ground to the sun, with the length 1.</param>
public sealed record MapLight(
    (double X, double Y, double Z) ToSun, double[] Sun, double[] Ambient, double[] Sky)
{
    public static MapLight? From(MapLighting lighting)
    {
        if (!lighting.IsOwn) return null;
        // A field outside its limits is refused by the panel too, so it isn't shown as light.
        foreach (var field in lighting.Choices.Fields)
        {
            if (field.Count == 0) continue;
            if (lighting.Numbers(field.Name) is { } numbers
                && numbers.Any(number => number < field.Least || number > field.Most))
                return null;
        }
        if (Single("azimuth") is not { } azimuth
            || Single("elevation") is not { } elevation
            || Colour("sun_color", "sun_strength") is not { } sun
            || Colour("ambient_color", "ambient_strength") is not { } ambient
            || Colour("sky_tint", "sky_brightness") is not { } sky) return null;
        return new MapLight(Direction(azimuth, elevation), sun, ambient, sky);

        double? Single(string name) => lighting.Numbers(name) is [var number] ? number : null;

        double[]? Colour(string colour, string strength) =>
            lighting.Numbers(colour) is { Length: 3 } parts && Single(strength) is { } factor
                ? parts.Select(part => Math.Clamp(part * factor, 0, 1)).ToArray() : null;
    }

    /// <summary>
    /// As the game does it in sun_lighting.hpp: 0 degrees is +X and 90 is +Z. Where the
    /// compass points depends on the world, see <see cref="MapRecon.IsNorthPositiveZ"/>.
    /// </summary>
    public static (double X, double Y, double Z) Direction(double azimuth, double elevation)
    {
        double turn = azimuth * Math.PI / 180, height = elevation * Math.PI / 180;
        return (Math.Cos(height) * Math.Cos(turn), Math.Sin(height),
            Math.Cos(height) * Math.Sin(turn));
    }
}
