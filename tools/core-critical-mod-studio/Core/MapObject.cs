using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>JSON keys of one entry of a map project's "assets" array.</summary>
public static class MapFields
{
    public const string AssetId = "asset_id";
    public const string AssetType = "asset_type";
    public const string Name = "name";
    public const string X = "x";
    public const string Y = "y";
    public const string Z = "z";
    public const string YawDegrees = "yaw_deg";
    public const string Faction = "faction";
    public const string ModelName = "model_name";
    public const string Health = "health";
    public const string IsObjective = "is_objective";
    public const string ObjectiveText = "objective_desc";
    public const string TriggerRadius = "trigger_radius";
    public const string TriggerAction = "trigger_action";
    public const string TriggerMessage = "trigger_message";
    public const string TriggerAudio = "trigger_audio";
    public const string HeightOffset = "height_offset";
    public const string AiSkill = "ai_skill";
    public const string AiStance = "ai_stance";
    public const string AiRange = "ai_range";
    public const string AiRetreatHealth = "ai_retreat_health";
}

/// <summary>
/// Typed read-only view over one JsonObject of the project's "assets" array. A missing field
/// reads as the default MapPackProject.from_dict gives it (faction defaults to "neutral").
/// Reading never writes to the node.
/// </summary>
public sealed class MapObject
{
    internal MapObject(JsonObject node) => Node = node;

    internal JsonObject Node { get; }

    public string AssetId => ReadString(MapFields.AssetId, string.Empty);

    public string AssetType => ReadString(MapFields.AssetType, "prop");

    public string Name => ReadString(MapFields.Name, string.Empty);

    public double X => ReadDouble(MapFields.X, 0.0);

    public double Y => ReadDouble(MapFields.Y, 0.0);

    public double Z => ReadDouble(MapFields.Z, 0.0);

    public double YawDegrees => ReadDouble(MapFields.YawDegrees, 0.0);

    public string Faction => ReadString(MapFields.Faction, "neutral");

    public string ModelName => ReadString(MapFields.ModelName, string.Empty);

    public int Health => ReadWhole(MapFields.Health, 100);

    public bool IsObjective => ReadBool(MapFields.IsObjective, false);

    public string ObjectiveText => ReadString(MapFields.ObjectiveText, string.Empty);

    public double TriggerRadius => ReadDouble(MapFields.TriggerRadius, 40.0);

    public string TriggerAction => ReadString(MapFields.TriggerAction, string.Empty);

    public string TriggerMessage => ReadString(MapFields.TriggerMessage, string.Empty);

    public string TriggerAudio => ReadString(MapFields.TriggerAudio, "betty_alarm");

    public double HeightOffset => ReadDouble(MapFields.HeightOffset, 0.0);

    public string AiSkill => ReadString(MapFields.AiSkill, "regular");

    public string AiStance => ReadString(MapFields.AiStance, "guard");

    public string AiRange => ReadString(MapFields.AiRange, "medium");

    public int AiRetreatHealth => ReadWhole(MapFields.AiRetreatHealth, 15);

    public bool IsTrigger => AssetType.StartsWith("trig_", StringComparison.Ordinal);

    public bool IsSpawn => AssetType == "spawn";

    public bool IsNav => AssetType == "nav";

    private string ReadString(string key, string fallback) =>
        Node.TryGetPropertyValue(key, out var node)
        && node is JsonValue value
        && value.GetValueKind() == JsonValueKind.String
        && value.TryGetValue<string>(out var text)
            ? text
            : fallback;

    private double ReadDouble(string key, double fallback) =>
        Node.TryGetPropertyValue(key, out var node)
        && node is JsonValue value
        && value.GetValueKind() == JsonValueKind.Number
        && value.TryGetValue<double>(out var number)
            ? number
            : fallback;

    private int ReadWhole(string key, int fallback)
    {
        // 8 and 8.0 are both whole numbers, so read through double.
        if (Node.TryGetPropertyValue(key, out var node)
            && node is JsonValue value
            && value.GetValueKind() == JsonValueKind.Number
            && value.TryGetValue<double>(out var number)
            && double.IsFinite(number)
            && number == Math.Truncate(number)
            && number is >= int.MinValue and <= int.MaxValue)
        {
            return (int)number;
        }
        return fallback;
    }

    private bool ReadBool(string key, bool fallback) =>
        Node.TryGetPropertyValue(key, out var node)
        && node is JsonValue value
        && (value.GetValueKind() == JsonValueKind.True
            || value.GetValueKind() == JsonValueKind.False)
        && value.TryGetValue<bool>(out var flag)
            ? flag
            : fallback;
}
