using System.IO;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>One weapon the drop loadout may mount, as the options reply lists it.</summary>
public sealed record MapLoadoutWeapon(string Id, string Name);

/// <summary>The stock values of one mech's primary loadout, as drop_config writes them.</summary>
public sealed record MapLoadoutStock(
    double ArmorTons, int HeatSinks, int JumpJets,
    IReadOnlyDictionary<string, IReadOnlyList<string>> Weapons);

/// <summary>One mech the drop loadout may use.</summary>
/// <param name="Id">Its player_mech value, such as "mech_madcat".</param>
/// <param name="Tons">The most tons the mech weighs.</param>
/// <param name="Weapons">The weapon ids it can carry.</param>
/// <param name="Mounts">The free mounts (firepoints) of each part that has any.</param>
public sealed record MapLoadoutMech(
    string Id, double Tons, IReadOnlyList<string> Weapons,
    IReadOnlyDictionary<string, IReadOnlyList<string>> Mounts, MapLoadoutStock Stock);

/// <summary>
/// What a map's drop loadout may use. The map tools list it, so Studio has no copy of their
/// rules: the weapons, and each mech with its mounts and stock values.
/// </summary>
/// <param name="Aliases">
/// The weapons that each older name can mean. A mech gets the first one that it can carry.
/// </param>
public sealed record MapLoadoutChoices(
    IReadOnlyList<MapLoadoutWeapon> Weapons, IReadOnlyDictionary<string, MapLoadoutMech> Mechs,
    IReadOnlyDictionary<string, IReadOnlyList<string>> Aliases)
{
    // The builder reads "mech_MadCat " like "mech_madcat", so a map can hold either.
    public MapLoadoutMech? Mech(string id) =>
        Mechs.TryGetValue(id.TrimEnd(), out var mech) ? mech : null;

    /// <summary>The weapon that a saved ID or an older name means on a mech, or null.</summary>
    public MapLoadoutWeapon? WeaponFor(string value, MapLoadoutMech? mech)
    {
        var name = value.Trim();
        var byId = Weapons.FirstOrDefault(
            weapon => weapon.Id.Equals(name, StringComparison.OrdinalIgnoreCase));
        if (byId is not null || !Aliases.TryGetValue(name, out var ids)) return byId;
        var meant = ids.FirstOrDefault(id => mech?.Weapons.Contains(id) == true) ?? ids[0];
        return Weapons.First(weapon => weapon.Id == meant);
    }

    /// <summary>"mech_madcat" is shown as "Madcat".</summary>
    public static string NameOfMech(string id) =>
        id.StartsWith("mech_", StringComparison.Ordinal) && id.Length > 5
            ? char.ToUpperInvariant(id[5]) + id[6..]
            : id;

    public static MapLoadoutChoices Read(JsonObject options) =>
        Read(new BridgeReply(options, "map-loadout-options"));

    /// <summary>Reads the "options" object of a map-loadout-options reply.</summary>
    internal static MapLoadoutChoices Read(BridgeReply options)
    {
        var weapons = options.Items("weapons").Select(weapon => new MapLoadoutWeapon(
            weapon.Text("id"), weapon.Text("name"))).ToList();
        if (weapons.Count == 0)
            throw new InvalidDataException("The map-loadout-options reply offers no weapons.");
        var aliases = new Dictionary<string, IReadOnlyList<string>>(
            StringComparer.OrdinalIgnoreCase);
        var aliasReply = options.Object("weapon_aliases");
        foreach (var (name, _) in options.Members("weapon_aliases"))
        {
            var ids = aliasReply.Texts(name);
            if (ids.Count == 0 || !ids.All(id => weapons.Any(weapon => weapon.Id == id)))
                throw new InvalidDataException(
                    $"The map-loadout-options reply has no weapon for the name {name}.");
            aliases[name] = ids;
        }
        var byKey = options.Object("mechs");
        var mechs = new Dictionary<string, MapLoadoutMech>(StringComparer.OrdinalIgnoreCase);
        foreach (var (key, _) in options.Members("mechs"))
        {
            var mech = ReadMech(key, byKey.Object(key));
            mechs[mech.Id] = mech;
        }
        if (mechs.Count == 0)
            throw new InvalidDataException("The map-loadout-options reply offers no mechs.");
        return new MapLoadoutChoices(weapons, mechs, aliases);
    }

    private static MapLoadoutMech ReadMech(string key, BridgeReply fields)
    {
        var weaponIds = fields.Texts("weapons");
        if (weaponIds.Count == 0)
            throw new InvalidDataException(
                $"The map-loadout-options reply offers no weapons for {key}.");
        var mounts = new Dictionary<string, IReadOnlyList<string>>(StringComparer.Ordinal);
        var parts = fields.Object("parts");
        foreach (var (part, _) in fields.Members("parts"))
            mounts[part] = parts.Items(part).Select(mount => mount.Text("firepoint")).ToList();
        var stock = fields.Object("stock");
        var stockWeapons = new Dictionary<string, IReadOnlyList<string>>(StringComparer.Ordinal);
        foreach (var (part, node) in stock.Members("weapons"))
            stockWeapons[part] = MapLoadout.NamesOf(node) ?? throw new InvalidDataException(
                $"The map-loadout-options reply has malformed stock weapons for {key}.");
        return new MapLoadoutMech(fields.Text("player_mech"), fields.Number("max_tons"), weaponIds,
            mounts, new MapLoadoutStock(stock.Number("armor_tons"), stock.WholeNumber("heatsinks"),
                stock.WholeNumber("jump_jets"), stockWeapons));
    }
}

/// <summary>
/// The drop_config of one map project: the player's mech with its weapons by body part, its
/// armour, heat sinks and jump jets, and the lancemates. Every edit goes through the project's
/// history; lancemates, drop_type, tonnage and unknown keys are never touched.
/// </summary>
public sealed class MapLoadout(MapProject project)
{
    public const string Section = "drop_config";

    // The part keys a weapon may go on, as map_loadout.DROP_PARTS names them.
    public static readonly IReadOnlyList<string> Parts =
    [
        "left_arm", "right_arm", "left_torso", "right_torso", "center_torso",
        "left_leg", "right_leg", "head"
    ];

    /// <summary>
    /// The part keys the builder takes in "weapons", as map_loadout.DROP_PARTS names them. The
    /// other parts of <see cref="Parts"/> can't hold a weapon, and the builder refuses their key
    /// itself, even with an empty list.
    /// </summary>
    public static readonly IReadOnlySet<string> WeaponParts = new HashSet<string>(
    [
        "left_arm", "right_arm", "left_torso", "right_torso", "center_torso", "head"
    ], StringComparer.Ordinal);

    // The orders the browser editor's demo writes for a lancemate.
    public static readonly IReadOnlyList<MapFieldChoice> OrderChoices =
        [new("escort", "Escort"), new("free_fire", "Free fire")];

    // The keys UsePilots takes off; everything else in drop_config always stays.
    private static readonly string[] OwnKeys =
        ["player_mech", "weapons", "armor_tons", "heatsinks", "jump_jets"];

    public MapProject Project => project;

    /// <summary>
    /// The stock values of the mechs. The builder uses them for whatever a map leaves out, so they
    /// are shown, and the first change of a weapon starts from them.
    /// </summary>
    public MapLoadoutChoices? Choices { get; set; }

    private MapLoadoutStock? Stock => MechId is { } id ? Choices?.Mech(id)?.Stock : null;

    private JsonObject? Drop => project.Document[Section] as JsonObject;

    /// <summary>
    /// The map sets the player's mech itself, instead of the pilot's own. A key without a
    /// player_mech counts too: an export refuses it, so the editor has to show it.
    /// </summary>
    public bool IsOwn => Drop is { } drop && OwnKeys.Any(drop.ContainsKey);

    public string? MechId => TextOf(Drop?["player_mech"]);

    public double? ArmorTons => IsSaved("armor_tons") ? Number("armor_tons") : Stock?.ArmorTons;
    public int? HeatSinks => IsSaved("heatsinks") ? Whole("heatsinks") : Stock?.HeatSinks;
    public int? JumpJets => IsSaved("jump_jets") ? Whole("jump_jets") : Stock?.JumpJets;

    /// <summary>The drop_config as it is saved, for a check through the bridge.</summary>
    public JsonObject CheckDocument() => (JsonObject)(Drop?.DeepClone() ?? new JsonObject());

    /// <summary>drop_type and tonnage, which this editor keeps but doesn't use.</summary>
    public IReadOnlyList<string> KeptFields()
    {
        if (Drop is not { } drop) return [];
        return new[] { ("drop_type", "Drop type"), ("tonnage", "Tonnage") }
            .Where(field => drop.ContainsKey(field.Item1)).Select(field => field.Item2).ToList();
    }

    /// <summary>Sets the mech and its stock weapons, armour, sinks and jets in one step.</summary>
    public void UseOwn(string mechId, MapLoadoutChoices choices)
    {
        ArgumentException.ThrowIfNullOrEmpty(mechId);
        ArgumentNullException.ThrowIfNull(choices);
        if (!choices.Mechs.TryGetValue(mechId, out var mech))
            throw new ArgumentException(
                $"'{mechId}' is not one of the offered mechs.", nameof(mechId));
        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>();
        var drop = DropForEdit(edits);
        edits.Add((drop, "player_mech", JsonValue.Create(mech.Id)));
        edits.Add((drop, "weapons", StockWeapons(mech.Stock)));
        edits.Add((drop, "armor_tons", JsonValue.Create(mech.Stock.ArmorTons)));
        edits.Add((drop, "heatsinks", JsonValue.Create(mech.Stock.HeatSinks)));
        edits.Add((drop, "jump_jets", JsonValue.Create(mech.Stock.JumpJets)));
        project.EditFields(
            $"Use the {MapLoadoutChoices.NameOfMech(mech.Id)} as the player's mech",
            mergeKey: null, edits);
    }

    /// <summary>
    /// Takes only the own keys off in one undo step, so the pilot's own mech decides again.
    /// </summary>
    public void UsePilots()
    {
        if (Drop is not { } drop) return;
        var edits = OwnKeys.Where(drop.ContainsKey)
            .Select(key => (drop, key, (JsonNode?)null)).ToList();
        if (edits.Count == 0) return;
        project.EditFields("Use the pilots' own mechs", mergeKey: null, edits);
    }

    /// <summary>
    /// The weapons of each part, as a list whether one name or a list was saved. These are the
    /// stock ones when the map names none. A part with an explicit null is included without
    /// names, so that it can be removed.
    /// </summary>
    public IReadOnlyDictionary<string, IReadOnlyList<string>> Weapons()
    {
        if (UsesStockWeapons && Stock is { } stock) return stock.Weapons;
        var result = new Dictionary<string, IReadOnlyList<string>>(StringComparer.Ordinal);
        if (Drop?["weapons"] is JsonObject weapons)
            foreach (var (part, node) in weapons)
            {
                if (NamesOf(node) is { } names) result[part] = names;
                else if (node is null) result[part] = [];
            }
        return result;
    }

    public void SetWeapon(string part, int index, string name)
    {
        var names = new List<string>(WeaponNames(part));
        if (index < 0 || index >= names.Count)
            throw new ArgumentOutOfRangeException(nameof(index));
        names[index] = name;
        StoreWeapons(part, names, $"Change a weapon on the {PartName(part)}");
    }

    public void AddWeapon(string part, string name)
    {
        var names = new List<string>(WeaponNames(part)) { name };
        StoreWeapons(part, names, $"Add a weapon on the {PartName(part)}");
    }

    public void RemoveWeapon(string part, int index)
    {
        var names = new List<string>(WeaponNames(part));
        if (index < 0 || index >= names.Count)
            throw new ArgumentOutOfRangeException(nameof(index));
        names.RemoveAt(index);
        StoreWeapons(part, names, $"Remove a weapon on the {PartName(part)}");
    }

    /// <summary>
    /// Takes a part's key out of "weapons" entirely, as removing its last weapon does.
    /// </summary>
    public void RemovePart(string part) =>
        StoreWeapons(part, [], $"Remove the {PartName(part)}");

    public void SetArmorTons(double tons) =>
        project.SetDocumentField([Section], "armor_tons", JsonValue.Create(tons),
            "Change the armour");

    public void SetHeatSinks(int count) =>
        project.SetDocumentField([Section], "heatsinks", JsonValue.Create(count),
            "Change the heat sinks");

    public void SetJumpJets(int count) =>
        project.SetDocumentField([Section], "jump_jets", JsonValue.Create(count),
            "Change the jump jets");

    /// <summary>The lancemate entries, which keep every field this editor doesn't name.</summary>
    public IReadOnlyList<JsonObject> Lancemates()
    {
        var result = new List<JsonObject>();
        if (Drop?["lancemates"] is JsonArray list)
            foreach (var entry in list)
                if (entry is JsonObject obj)
                    result.Add(obj);
        return result;
    }

    public void AddLancemate(string name, string mech, string orders)
    {
        var entry = new JsonObject
        {
            ["name"] = name, ["mech"] = mech, ["orders"] = orders
        };
        StoreLancemates("Add a lancemate", list => list.Add(entry));
    }

    /// <summary>Changes a lancemate's name, mech and orders in one step, keeping others.</summary>
    public void SetLancemate(int index, string name, string mech, string orders)
    {
        var entry = Lancemates()[index];
        project.EditFields("Change a lancemate", mergeKey: null,
        [
            (entry, "name", JsonValue.Create(name)),
            (entry, "mech", JsonValue.Create(mech)),
            (entry, "orders", JsonValue.Create(orders))
        ]);
    }

    public void RemoveLancemate(int index) =>
        StoreLancemates("Remove a lancemate", list => list.RemoveAt(index));

    public static string PartName(string part) => part switch
    {
        "left_arm" => "Left arm",
        "right_arm" => "Right arm",
        "left_torso" => "Left torso",
        "right_torso" => "Right torso",
        "center_torso" => "Center torso",
        "left_leg" => "Left leg",
        "right_leg" => "Right leg",
        "head" => "Head",
        _ => part
    };

    private IReadOnlyList<string> WeaponNames(string part) =>
        Weapons().TryGetValue(part, out var names) ? names : [];

    private bool IsSaved(string key) => Drop?.ContainsKey(key) == true;

    // The builder takes an empty object like a missing one: the mech keeps its stock weapons.
    private bool UsesStockWeapons =>
        !IsSaved("weapons") || Drop!["weapons"] is JsonObject { Count: 0 };

    // A part's weapons are always written as a list, as the builder reads them.
    private void StoreWeapons(string part, IReadOnlyList<string> names, string label)
    {
        var saved = new JsonArray(names.Select(name => (JsonNode)JsonValue.Create(name)).ToArray());
        if (UsesStockWeapons && Stock is { } stock)
        {
            // One named part replaces all stock weapons, so the other parts are written too.
            var weapons = StockWeapons(stock);
            weapons[part] = saved;
            project.SetDocumentField([Section], "weapons", weapons, label);
            return;
        }
        if (names.Count == 0 && !WeaponParts.Contains(part)
            && Drop?["weapons"] is JsonObject existing)
        {
            // The builder refuses the key of a part that can't hold weapons, even with an empty
            // list, so the key goes. Without any key the mech would get its stock weapons again,
            // so an empty list on a part that can hold them then says that it has none.
            var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>
            {
                (existing, part, null)
            };
            if (existing.All(pair => pair.Key == part))
                edits.Add((existing, "center_torso", new JsonArray()));
            project.EditFields(label, mergeKey: null, edits);
            return;
        }
        project.SetDocumentField([Section, "weapons"], part, saved, label);
    }

    private void StoreLancemates(string label, Action<List<JsonObject>> change)
    {
        // Entries that aren't objects stay in the list, but have no fields to edit.
        var all = (Drop?["lancemates"] as JsonArray)?.Select(entry => entry?.DeepClone()).ToList()
            ?? [];
        var entries = all.Where(entry => entry is JsonObject).Cast<JsonObject>().ToList();
        change(entries);
        var others = all.Where(entry => entry is not JsonObject);
        project.SetDocumentField([Section], "lancemates",
            new JsonArray([.. entries, .. others]), label);
    }

    private static JsonObject StockWeapons(MapLoadoutStock stock)
    {
        var weapons = new JsonObject();
        foreach (var (part, names) in stock.Weapons)
            weapons[part] = new JsonArray(
                names.Select(name => (JsonNode)JsonValue.Create(name)).ToArray());
        return weapons;
    }

    // The drop_config object for an edit, created inside the same undo step when missing.
    private JsonObject DropForEdit(List<(JsonObject Owner, string Key, JsonNode? Value)> edits)
    {
        if (project.Document[Section] is JsonObject existing)
            return existing;
        var created = new JsonObject();
        edits.Add((project.Document, Section, created));
        return created;
    }

    private double? Number(string key) =>
        Drop?[key] is { } node && JsonNumber.TryRead(node, out var number) ? number : null;

    private int? Whole(string key) =>
        Number(key) is { } number && number == Math.Truncate(number)
        && number is >= int.MinValue and <= int.MaxValue ? (int)number : null;

    /// <summary>
    /// A part's weapons: one name or a list of names. "none" and "" mean no weapon
    /// (map_loadout._no_weapon), so they are left out.
    /// </summary>
    internal static IReadOnlyList<string>? NamesOf(JsonNode? node) => node switch
    {
        JsonArray list => list.Select(TextOf).OfType<string>().Where(IsWeaponName).ToList(),
        _ => TextOf(node) is { } name && IsWeaponName(name) ? [name] : null
    };

    private static bool IsWeaponName(string name)
    {
        var trimmed = name.Trim();
        return trimmed.Length > 0
            && !trimmed.Equals("none", StringComparison.OrdinalIgnoreCase);
    }

    private static string? TextOf(JsonNode? node) =>
        node is JsonValue value && value.TryGetValue<string>(out var text) ? text : null;
}
