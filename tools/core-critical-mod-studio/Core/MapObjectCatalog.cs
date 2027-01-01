namespace CoreCriticalModStudio.Core;

/// <summary>A type of thing that can be placed on a map.</summary>
/// <param name="Hint">What to know before placing it, or null.</param>
public sealed record MapObjectType(
    string Id, string Name, string Category, string Side, string? Hint = null);

/// <summary>
/// The palette: every type the browser Map Studio offered, and every type the game can place. What
/// the game can place on a base comes from <see cref="MapSupport"/>, not from this list.
/// </summary>
public static class MapObjectCatalog
{
    public const string Mechs = "BattleMechs";
    public const string Defenses = "Defenses";
    public const string Facilities = "Base facilities";
    public const string Props = "Environment and props";
    public const string Points = "Start and nav points";
    public const string Triggers = "Triggers";

    /// <summary>The most enemy mechs on one map, the same as in map_enemies.py.</summary>
    public const int MostEnemies = 24;

    public static readonly IReadOnlyList<string> Categories =
        [Mechs, Defenses, Facilities, Props, Points, Triggers];

    public static readonly IReadOnlyList<MapObjectType> All =
    [
        new("mech_madcat", "Mad Cat / Timber Wolf", Mechs, "enemy"),
        new("mech_bushwacker", "Bushwacker", Mechs, "enemy"),
        new("mech_thor", "Thor / Summoner", Mechs, "enemy"),
        new("mech_shadowcat", "Shadow Cat", Mechs, "enemy"),
        new("mech_vulture", "Vulture / Mad Dog", Mechs, "enemy"),
        new("mech_daishi", "Daishi / Dire Wolf", Mechs, "enemy"),
        new("mech_annihilator", "Annihilator", Mechs, "enemy"),
        new("mech_avatar", "Avatar", Mechs, "enemy"),
        new("mech_blackhawk", "Black Hawk / Nova", Mechs, "enemy"),
        new("mech_cauldron", "Cauldron-Born / Ebon Jaguar", Mechs, "enemy"),
        new("mech_champion", "Champion", Mechs, "enemy"),
        new("mech_dragonfly", "Dragonfly / Viper", Mechs, "enemy"),
        new("mech_firefly", "Firefly", Mechs, "enemy"),
        new("mech_orion", "Orion", Mechs, "enemy"),
        new("mech_strider", "Strider", Mechs, "enemy"),
        new("mech_sunder", "Sunder", Mechs, "enemy"),
        new("mech_supernova", "Supernova", Mechs, "enemy"),
        new("mech_owens", "Owens", Mechs, "enemy"),
        new("mech_puma", "Puma / Adder", Mechs, "enemy"),
        new("mech_marauder", "Marauder", Mechs, "enemy"),
        new("turret_srm", "SRM turret", Defenses, "enemy"),
        new("turret_laser", "Laser turret", Defenses, "enemy"),
        new("turret_lrm", "LRM turret", Defenses, "enemy"),
        new("turret_streak", "Streak SRM turret", Defenses, "enemy"),
        new("turret_lbx", "LB-X turret", Defenses, "enemy"),
        new("turret_small_laser", "Small laser turret", Defenses, "enemy"),
        new("turret_ultra", "Ultra autocannon turret", Defenses, "enemy"),
        new("turret_ppc", "PPC turret", Defenses, "enemy"),
        new("turret_ams", "Anti-missile turret", Defenses, "enemy"),
        new("turret_tripod", "Tripod turret", Defenses, "enemy"),
        new("bunker", "Command bunker", Facilities, "enemy"),
        new("comm_center", "Radar dish", Facilities, "neutral"),
        new("fuel_tank", "Coolant silo", Facilities, "neutral"),
        new("city_building", "City building", Facilities, "neutral"),
        // The game repairs at a station only in multiplayer.
        new("repair_station", "Repair station (scenery only)", Facilities, "neutral"),
        // The game's own one stands with its back against a ridge.
        new("factory", "Mech factory", Facilities, "neutral",
            "Open at the back. Place it against a slope, or so that nobody sees its back."),
        new("hangar", "Hangar", Facilities, "neutral"),
        new("bridge_span", "Bridge span", Props, "neutral"),
        new("ramp", "Vehicle ramp", Props, "neutral"),
        new("dock", "Dock", Props, "neutral"),
        new("defense_wall", "Defense wall", Props, "neutral"),
        new("security_gate", "Security gate", Props, "neutral"),
        new("powerline_pole", "Power pole", Props, "neutral"),
        new("crate", "Crate", Props, "neutral"),
        new("barrels", "Barrels", Props, "neutral"),
        new("boat", "Boat", Props, "neutral"),
        new("cabin", "Cabin", Props, "neutral"),
        new("farm", "Farm", Props, "neutral"),
        new("spawn", "Start position", Points, "player"),
        new("nav", "Nav point", Points, "neutral"),
        new("trig_evac", "Evacuation zone", Triggers, "neutral"),
        new("trig_ambush", "Ambush trigger", Triggers, "neutral"),
        new("trig_sensor", "Sensor grid", Triggers, "neutral"),
        new("trig_minefield", "Minefield", Triggers, "neutral")
    ];

    /// <summary>
    /// The mechs the game has, as "mech_" plus each name of map_loadout.GAME_MECHS (the 18 of
    /// MECH_ROSTER without the Elemental). Every other mech_* is refused by the game.
    /// </summary>
    public static readonly IReadOnlySet<string> GameMechs = new HashSet<string>(
    [
        "mech_annihilator", "mech_avatar", "mech_blackhawk", "mech_bushwacker", "mech_cauldron",
        "mech_champion", "mech_daishi", "mech_firefly", "mech_madcat", "mech_orion", "mech_owens",
        "mech_puma", "mech_shadowcat", "mech_strider", "mech_sunder", "mech_supernova", "mech_thor",
        "mech_vulture"
    ], StringComparer.Ordinal);

    /// <summary>A known type, or one made up from the ID for a type only the project knows.</summary>
    public static MapObjectType Find(string id) =>
        All.FirstOrDefault(type => type.Id == id)
        ?? (id.StartsWith("trig_", StringComparison.Ordinal)
            ? new MapObjectType(id, "Trigger (type not known)", Triggers, "neutral")
            : new MapObjectType(id, $"{id.Replace('_', ' ')} (not known)", Props, "neutral"));

    /// <summary>
    /// What keeps one more object of a type out of the game, or null when it works there. Every
    /// type can still be placed and saved.
    /// </summary>
    /// <param name="alreadyPlaced">Objects of this type before this one.</param>
    /// <param name="allPlaced">Objects of every type before this one.</param>
    /// <param name="triggerAction">What a placed trigger does. Null for one not placed yet.</param>
    /// <param name="faction">The placed object's side. Null for one not placed yet.</param>
    /// <param name="enemiesPlaced">Mechs of every type before this one.</param>
    public static string? WhyNotInGame(
        string type, string baseOperation, MapSupport support, int alreadyPlaced,
        int allPlaced = 0, string? triggerAction = null, string? faction = null,
        int enemiesPlaced = 0)
    {
        ArgumentNullException.ThrowIfNull(support);
        string saved = support.States.GetValueOrDefault("saved", "Saved, not used in game yet.");
        if (type.StartsWith("trig_", StringComparison.Ordinal))
            return TriggerWorks(support, triggerAction) ? null : saved;
        if (type is "spawn" or "nav") return Works(support, type) ? null : saved;
        if (IsMech(type))
        {
            if (!Works(support, "enemies")) return saved;
            if (!GameMechs.Contains(type)) return "The game has no such mech.";
            // The builder only takes "enemy" for a mech (map_enemies.py).
            if (faction is not null && faction != "enemy")
                return "A mech must be on the enemy side; the game refuses another side.";
            return enemiesPlaced < MostEnemies ? null
                : $"A map has room for {MostEnemies} enemy mechs, and all are used.";
        }
        if (!support.ObjectsByBase.TryGetValue(baseOperation, out var counts)
            || !counts.TryGetValue(type, out var limit))
            return $"The game can't place this on {baseOperation} yet. It is only saved.";
        if (limit is { } most && alreadyPlaced >= most)
            return $"{baseOperation} has room for {most}, and all are used.";
        return support.ObjectLimit is { } total && allPlaced >= total
            ? $"A map has room for {total} objects, and all are used." : null;
    }

    /// <summary>Whether an object counts towards the most objects that one map can have.</summary>
    public static bool Counts(MapObject item) =>
        !item.IsSpawn && !item.IsNav && !item.IsTrigger && !IsMech(item.AssetType);

    public static bool IsMech(string type) => type.StartsWith("mech_", StringComparison.Ordinal);

    /// <summary>
    /// The support table has a row for each action that works. Any of them is enough for a trigger
    /// that isn't placed yet, because its action can still be chosen.
    /// </summary>
    public static bool TriggerWorks(MapSupport support, string? action) =>
        action is not null ? Works(support, "triggers." + action)
            : support.Fields.Any(field => field.Value.WorksInGame
                && field.Key.StartsWith("triggers.", StringComparison.Ordinal));

    private static bool Works(MapSupport support, string field) =>
        support.Fields.TryGetValue(field, out var state) && state.WorksInGame;
}
