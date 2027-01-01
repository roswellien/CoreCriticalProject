using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

/// <summary>One goal of a mission.</summary>
/// <param name="Target">What must be destroyed or reached.</param>
/// <param name="Problem">Why the target can't work on this map, or null.</param>
public sealed record MapGoal(string Id, string Text, string Target, string? Problem);

public sealed record MapGoalTarget(string Value, string Name);

/// <summary>
/// The goals and the briefing of one map project. Without goals of its own, a map keeps those of
/// the mission it is built on.
/// </summary>
public sealed class MapMission(MapProject project)
{
    public const string Primary = "primary";
    public const string Secondary = "secondary";
    public const string AnyEnemy = "any_enemy";
    private const string Objectives = "objectives";
    private const string BriefingField = "briefing_text";
    private const string MusicField = "audio_track";

    // An older map can have a goal's text under either name.
    private const string TextField = "desc";
    private const string OtherTextField = "description";

    public static readonly IReadOnlyList<MapFieldChoice> MusicChoices =
    [
        new("action_theme_1", "Combat"), new("action_theme_2", "Heavy combat"),
        new("ambient_winds", "Barren winds"), new("tranquil_night", "Quiet night")
    ];

    public MapProject Project => project;

    public string Briefing => Text(Section, BriefingField);
    public string Music => Text(Section, MusicField);

    // A text box ends its lines with two characters, and the game's briefing screen with one.
    public void SetBriefing(string text, string? mergeKey = null) =>
        SetField(BriefingField, text.ReplaceLineEndings("\n"), "Change the briefing", mergeKey);

    // The same limits as map_briefing.py, whose full check runs before an export.
    public const int BriefingLines = 20;
    public const int BriefingLineLength = 80;

    /// <summary>Why the briefing doesn't fit the game's screen, or null when it does.</summary>
    public string? BriefingProblem
    {
        get
        {
            if (string.IsNullOrWhiteSpace(Briefing)) return null;
            var typedLines = Briefing.Split('\n');
            for (int index = 0; index < typedLines.Length; index++)
                if (LineProblem(typedLines[index]) is { } problem)
                    return $"Line {index + 1} {problem}";
            int shownLines = typedLines.Sum(line => WrapLine(line).Count);
            return shownLines <= BriefingLines ? null
                : $"The game shows {BriefingLines} lines. The briefing takes {shownLines}.";
        }
    }

    private static string? LineProblem(string typedLine)
    {
        int longestWord = typedLine.Split(' ').Max(word => word.Length);
        if (longestWord > BriefingLineLength)
            return $"has a word of {longestWord} characters, and {BriefingLineLength} fit.";
        // The game's fonts have only these characters.
        foreach (char character in typedLine)
            if (character is < ' ' or > '~')
                return character == '\t' ? "has a tab. Use spaces."
                    : $"has \u201c{character}\u201d. Use plain English letters, digits and signs.";
        // The game takes the text as a format, where a % stands for a value.
        if (typedLine.Contains('%')) return "has a % sign, which the game can't show here.";
        return WrapLine(typedLine).Any(line => line.StartsWith("MSG_", StringComparison.Ordinal))
            ? "starts with MSG_, which the game reads as the name of one of its own texts." : null;
    }

    /// <summary>A typed line as the game shows it, wrapped like map_briefing.screen_lines.</summary>
    private static List<string> WrapLine(string typedLine)
    {
        var lines = new List<string>();
        var current = "";
        foreach (Match match in Regex.Matches(typedLine, "( *)([^ ]+)"))
        {
            var spacesAndWord = match.Value;
            if (current.Length + spacesAndWord.Length <= BriefingLineLength)
            {
                current += spacesAndWord;
                continue;
            }
            if (current.Length > 0) lines.Add(current);
            current = match.Groups[2].Value;
        }
        // A blank line is shown as a gap.
        if (current.Length > 0 || lines.Count == 0) lines.Add(current);
        return lines;
    }

    public void SetMusic(string track) => SetField(MusicField, track, "Change the music", null);

    /// <summary>
    /// Whether the map has only secondary goals. The game counts a mission as won through its
    /// primary goals, and a marked object is one of these.
    /// </summary>
    public bool LacksPrimaryGoal => Goals(Secondary).Count > 0 && Goals(Primary).Count == 0
        && !HasMarkedObject;

    public bool HasMarkedObject => project.Objects.Any(item => item is { IsObjective: true,
        IsTrigger: false, IsNav: false } && CanBeGoal(item));

    public IReadOnlyList<MapGoal> Goals(string kind) => Entries(kind).Select(entry =>
    {
        var target = Text(entry, "target");
        return new MapGoal(Text(entry, "id"), Text(entry, TextKeyOf(entry)), target,
            ProblemOf(target));
    }).ToList();

    /// <summary>What a goal can aim at on this map: the same three kinds as the map builder.</summary>
    public IReadOnlyList<MapGoalTarget> Targets()
    {
        var targets = new List<MapGoalTarget> { new(AnyEnemy, "All enemy mechs") };
        // A trigger's type is enough while the map has only one of it. The builder looks for an
        // object with that ID first, and always reads "any_enemy" as all enemy mechs.
        targets.AddRange(project.Objects.Where(item => item.IsTrigger)
            .GroupBy(item => item.AssetType).Where(group => group.Count() == 1
                && !project.Objects.Any(item => item.AssetId == group.Key))
            .Select(group => new MapGoalTarget(
                group.Key, $"The {MapObjectCatalog.Find(group.Key).Name.ToLowerInvariant()}")));
        targets.AddRange(project.Objects.Where(CanBeGoal).Select(item =>
            new MapGoalTarget(item.AssetId, NameOf(item))));
        return targets;
    }

    public void Add(string kind)
    {
        var goal = new JsonObject
        {
            ["id"] = NewId(kind), [TextField] = "New goal", ["target"] = AnyEnemy,
            ["completed"] = false
        };
        StoreList(kind, "Add a goal", list => list.Add(goal));
    }

    public void Remove(string kind, int index) =>
        StoreList(kind, "Remove a goal", list => list.RemoveAt(index));

    public void Move(string kind, int index, int step)
    {
        int next = index + step;
        if (next < 0 || next >= Entries(kind).Count) return;
        StoreList(kind, "Move a goal", list =>
        {
            var goal = list[index];
            list.RemoveAt(index);
            list.Insert(next, goal);
        });
    }

    /// <summary>The map builder only reads the first name, so a text under the other one moves.
    /// </summary>
    public void SetText(string kind, int index, string text, string? mergeKey = null)
    {
        var entry = Entries(kind)[index];
        var edits = new List<(JsonObject, string, JsonNode?)>
        {
            (entry, TextField, JsonValue.Create(text))
        };
        if (entry.ContainsKey(OtherTextField)) edits.Add((entry, OtherTextField, null));
        project.EditFields("Change a goal", mergeKey, edits);
    }

    public void SetTarget(string kind, int index, string target) =>
        project.EditFields("Change a goal's target", mergeKey: null,
            [(Entries(kind)[index], "target", JsonValue.Create(target))]);

    public static string NameOf(MapObject item) =>
        string.IsNullOrEmpty(item.Name) ? item.AssetId : item.Name;

    /// <summary>Whether a goal can aim at this one object.</summary>
    public static bool CanBeGoal(MapObject item) => WhyNoGoal(item) is null;

    /// <summary>Why a goal can't aim at this object, or null when it can.</summary>
    public static string? WhyNoGoal(MapObject item) => item.AssetType switch
    {
        _ when item.IsSpawn => "The start position can't be a goal.",
        _ when item.AssetId == AnyEnemy =>
            $"The builder reads the ID \"{AnyEnemy}\" as all enemy mechs, so this can't be a goal.",
        // The types of map_objectives.UNDESTROYABLE_OBJECTS; a Python test compares the two.
        "repair_station" => "A repair station can't be destroyed, so it can't be a goal.",
        "factory" =>
            "A factory that a map places can't be destroyed yet, so it can't be a goal.",
        _ => null
    };

    private string? ProblemOf(string target)
    {
        if (target == AnyEnemy) return null;
        if (project.Objects.FirstOrDefault(item => item.AssetId == target) is { } aim)
            return WhyNoGoal(aim);
        int ofType = project.Objects.Count(item => item.IsTrigger && item.AssetType == target);
        if (ofType == 1) return null;
        if (ofType > 1) return "The map has more than one trigger of this type. Choose one.";
        // The browser editor could aim at a type of object, which the map builder doesn't know.
        if (project.Objects.Any(item => item.AssetType == target))
            return "A goal aims at one object, not at a type. Choose one of them.";
        return target.Length == 0 ? "Choose a target."
            : $"\"{target}\" isn't on this map. Choose another target.";
    }

    private JsonObject? Section => project.Document[Objectives] as JsonObject;

    private List<JsonObject> Entries(string kind) =>
        (Section?[kind] as JsonArray)?.OfType<JsonObject>().ToList() ?? [];

    private static string TextKeyOf(JsonObject entry) =>
        !entry.ContainsKey(TextField) && entry.ContainsKey(OtherTextField)
            ? OtherTextField : TextField;

    private static string Text(JsonObject? owner, string key) =>
        owner?[key] is JsonValue value && value.GetValueKind() == JsonValueKind.String
            ? value.GetValue<string>() : "";

    private string NewId(string kind)
    {
        var used = Entries(Primary).Concat(Entries(Secondary))
            .Select(entry => Text(entry, "id")).ToHashSet();
        var start = kind == Primary ? "obj_pri_" : "obj_sec_";
        int number = 1;
        while (used.Contains(start + number)) number++;
        return start + number;
    }

    private void SetField(string key, string text, string label, string? mergeKey) =>
        project.SetDocumentField([Objectives], key, JsonValue.Create(text), label, mergeKey);

    // An entry that isn't an object stays in the list, but it has no place on the screen.
    private void StoreList(string kind, string label, Action<List<JsonNode?>> change)
    {
        var all = (Section?[kind] as JsonArray)?.Select(entry => entry?.DeepClone()).ToList() ?? [];
        var goals = all.Where(entry => entry is JsonObject).ToList();
        change(goals);
        var others = all.Where(entry => entry is not JsonObject);
        project.SetDocumentField([Objectives], kind, new JsonArray([.. goals, .. others]), label);
    }
}
