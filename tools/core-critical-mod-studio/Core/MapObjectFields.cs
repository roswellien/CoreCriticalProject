using System.Globalization;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

public enum MapFieldKind { Text, Number, WholeNumber, Choice, Switch }

public sealed record MapFieldChoice(string Value, string Name);

/// <summary>One field of a placed object, as the inspector shows it.</summary>
/// <param name="Support">The name of its row in map_support.json.</param>
public sealed record MapObjectField(string Key, string Name, MapFieldKind Kind, string Group,
    string Support, double Least = double.MinValue, double Most = double.MaxValue,
    IReadOnlyList<MapFieldChoice>? Choices = null)
{
    /// <summary>Reads what someone typed. Gives the value, or why it can't be used.</summary>
    public (JsonNode? Value, string? Problem) Parse(string text)
    {
        if (Kind is MapFieldKind.Text or MapFieldKind.Choice) return (JsonValue.Create(text), null);
        if (!MapObjectFields.TryReadNumber(text, out var number)) return (null, "Enter a number.");
        if (Kind == MapFieldKind.WholeNumber && number != Math.Truncate(number))
            return (null, "Enter a whole number.");
        if (number < Least || number > Most) return (null, $"Enter {Least:0} to {Most:0}.");
        return Kind == MapFieldKind.WholeNumber
            ? (JsonValue.Create((int)number), null) : (JsonValue.Create(number), null);
    }
}

/// <summary>The inspector's fields, with the limits and stored values of the browser Studio.</summary>
public static class MapObjectFields
{
    public const string Position = "Position";
    public const string Side = "Side and health";
    public const string Objective = "Objective";
    public const string Pilot = "Computer pilot";
    public const string Trigger = "Trigger";

    private const string Placement = "objects.placement";
    private const string Combat = "objects.combat";

    public static readonly IReadOnlyList<MapObjectField> All =
    [
        new(MapFields.Name, "Name", MapFieldKind.Text, Position, Placement),
        new(MapFields.X, "X (m)", MapFieldKind.Number, Position, Placement),
        new(MapFields.Y, "Y, height (m)", MapFieldKind.Number, Position, Placement),
        new(MapFields.Z, "Z (m)", MapFieldKind.Number, Position, Placement),
        new(MapFields.YawDegrees, "Turned by (degrees)", MapFieldKind.Number, Position, Placement,
            -360, 360),
        new(MapFields.HeightOffset, "Above the ground (m)", MapFieldKind.Number, Position,
            Placement, -20, 100),
        new(MapFields.Faction, "Side", MapFieldKind.Choice, Side, Combat, Choices:
        [
            new("player", "Player"), new("friendly", "Friendly"), new("enemy", "Enemy"),
            new("neutral", "Neutral")
        ]),
        new(MapFields.Health, "Health", MapFieldKind.WholeNumber, Side, Combat, 10, 500),
        new(MapFields.IsObjective, "Mission objective", MapFieldKind.Switch, Objective,
            "objects.objective"),
        new(MapFields.ObjectiveText, "Objective text", MapFieldKind.Text, Objective,
            "objects.objective"),
        new(MapFields.AiSkill, "Skill", MapFieldKind.Choice, Pilot, Combat, Choices:
        [
            new("green", "Green"), new("regular", "Regular"), new("veteran", "Veteran"),
            new("elite", "Elite")
        ]),
        new(MapFields.AiStance, "Behaviour", MapFieldKind.Choice, Pilot, Combat, Choices:
        [
            new("guard", "Guard its place"), new("patrol", "Patrol the nav points"),
            new("ambush", "Wait for a trigger"), new("free_fire", "Seek and destroy")
        ]),
        new(MapFields.AiRange, "Fighting range", MapFieldKind.Choice, Pilot, Combat, Choices:
        [
            new("short", "Short, up to 300 m"), new("medium", "Medium, up to 500 m"),
            new("long", "Long, up to 1000 m")
        ]),
        new(MapFields.AiRetreatHealth, "Retreat at health (%)", MapFieldKind.WholeNumber, Pilot,
            Combat, 0, 50),
        new(MapFields.TriggerRadius, "Radius (m)", MapFieldKind.Number, Trigger, "triggers", 5, 500),
        new(MapFields.TriggerAction, "Action", MapFieldKind.Choice, Trigger, "triggers", Choices:
        [
            new("evac_complete", "Complete the evacuation"),
            new("spawn_ambush", "Start an ambush"), new("sound_alarm", "Sound the alarm"),
            new("radio_callout", "Radio message"), new("minefield_detonate", "Set off the mines")
        ]),
        new(MapFields.TriggerMessage, "Message", MapFieldKind.Text, Trigger, "triggers"),
        new(MapFields.TriggerAudio, "Sound", MapFieldKind.Choice, Trigger, "triggers", Choices:
        [
            new("betty_alarm", "Betty: perimeter alert"),
            new("radio_clan_incoming", "Clan radio: targets sighted"),
            new("hq_roger", "Headquarters: orders received"),
            // "custom_file" isn't offered, because no field holds the file and an export refuses it.
            new("dropship_inbound", "Dropship: on its way")
        ])
    ];

    /// <summary>
    /// The choices to offer for a field of the selected objects. The builder only takes "enemy"
    /// for a mech's side (map_enemies.py), so when every selected object is a mech only Enemy is
    /// offered; a saved other value stays visible and is labelled as refused.
    /// </summary>
    public static IReadOnlyList<MapFieldChoice> ChoicesFor(
        MapObjectField field, IReadOnlyList<string> types) =>
        field.Key == MapFields.Faction && types.Count > 0 && types.All(MapObjectCatalog.IsMech)
            ? [new("enemy", "Enemy")]
            : field.Choices ?? [];

    /// <summary>Whether a field means anything for a type of object.</summary>
    public static bool AppliesTo(MapObjectField field, string type)
    {
        bool isTrigger = type.StartsWith("trig_", StringComparison.Ordinal);
        bool isPoint = type is "spawn" or "nav";
        return field.Group switch
        {
            Trigger => isTrigger,
            Pilot => MapObjectCatalog.IsMech(type)
                || type.StartsWith("turret_", StringComparison.Ordinal),
            Side or Objective => !isTrigger && !isPoint,
            _ => true
        };
    }

    /// <summary>The map_support.json row that says whether the game uses a field of an object.</summary>
    public static string SupportRow(MapObjectField field, string type)
    {
        if (MapObjectCatalog.IsMech(type)) return field.Key switch
        {
            MapFields.Health => "enemies.health",
            MapFields.AiSkill => "enemies.skill",
            MapFields.AiStance => "enemies.stance",
            MapFields.AiRange => "enemies.range",
            MapFields.AiRetreatHealth => "enemies.retreat",
            _ => field.Group == Objective ? field.Support : "enemies"
        };
        if (field.Support != Placement) return field.Support;
        if (type is "spawn" or "nav") return type;
        return type.StartsWith("trig_", StringComparison.Ordinal) ? "triggers" : Placement;
    }

    /// <summary>The stored value as text, or the value the builder uses when there is none.</summary>
    public static string Read(MapObjectField field, MapObject item) => field.Key switch
    {
        MapFields.Name => item.Name,
        MapFields.X => Write(item.X),
        MapFields.Y => Write(item.Y),
        MapFields.Z => Write(item.Z),
        MapFields.YawDegrees => Write(item.YawDegrees),
        MapFields.HeightOffset => Write(item.HeightOffset),
        MapFields.Faction => item.Faction,
        MapFields.Health => Write(item.Health),
        MapFields.IsObjective => item.IsObjective ? "true" : "false",
        MapFields.ObjectiveText => item.ObjectiveText,
        MapFields.AiSkill => item.AiSkill,
        MapFields.AiStance => item.AiStance,
        MapFields.AiRange => item.AiRange,
        MapFields.AiRetreatHealth => Write(item.AiRetreatHealth),
        MapFields.TriggerRadius => Write(item.TriggerRadius),
        MapFields.TriggerAction => item.TriggerAction,
        MapFields.TriggerMessage => item.TriggerMessage,
        MapFields.TriggerAudio => item.TriggerAudio,
        _ => throw new ArgumentException($"{field.Key} isn't an inspector field.", nameof(field))
    };

    /// <summary>Takes a comma or a point as the decimal sign, but never as a thousands sign.</summary>
    public static bool TryReadNumber(string text, out double number) =>
        double.TryParse(text.Trim().Replace(',', '.'),
            NumberStyles.AllowLeadingSign | NumberStyles.AllowDecimalPoint,
            CultureInfo.InvariantCulture, out number)
        && double.IsFinite(number);

    private static string Write(double value) =>
        value.ToString("0.###", CultureInfo.InvariantCulture);
}
