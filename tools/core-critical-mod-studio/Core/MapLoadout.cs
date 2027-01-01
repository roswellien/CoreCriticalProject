using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>One weapon the drop loadout may mount, as the options reply lists it.</summary>
/// <param name="Names">
/// Every name the rules match to this weapon, so the Studio needs no copy of that rule.
/// </param>
public sealed record MapLoadoutWeapon(string Id, string Name, IReadOnlyList<string> Names)
{
    public bool Matches(string value) =>
        Names.Contains(value.Trim(), StringComparer.OrdinalIgnoreCase);
}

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
/// rules: the weapons with every name a saved value can mean, and each mech with its mounts
/// and stock values.
/// </summary>
public sealed record MapLoadoutChoices(
    IReadOnlyList<MapLoadoutWeapon> Weapons, IReadOnlyDictionary<string, MapLoadoutMech> Mechs)
{
    public MapLoadoutMech? Mech(string id) => Mechs.TryGetValue(id, out var mech) ? mech : null;

    /// <summary>The weapon a saved name means, by the names the reply lists, or null.</summary>
    public MapLoadoutWeapon? WeaponFor(string value) =>
        string.IsNullOrWhiteSpace(value)
            ? null : Weapons.FirstOrDefault(weapon => weapon.Matches(value));

    /// <summary>"mech_madcat" is shown as "Madcat".</summary>
    public static string NameOfMech(string id) =>
        id.StartsWith("mech_", StringComparison.Ordinal) && id.Length > 5
            ? char.ToUpperInvariant(id[5]) + id[6..]
            : id;

    /// <summary>Reads the "options" object of a map-loadout-options reply.</summary>
    public static MapLoadoutChoices Read(JsonObject reply)
    {
        var fields = new BridgeReply(reply, "map-loadout-options");
        var weapons = fields.Items("weapons").Select(weapon => new MapLoadoutWeapon(
            weapon.Text("id"), weapon.Text("name"), weapon.Texts("names"))).ToList();
        if (weapons.Count == 0)
            throw new InvalidDataException("The map-loadout-options reply offers no weapons.");
        fields.Object("mechs");
        var mechs = new Dictionary<string, MapLoadoutMech>(StringComparer.Ordinal);
        foreach (var (key, node) in reply["mechs"]!.AsObject())
        {
            if (node is not JsonObject entry)
                throw new InvalidDataException(
                    $"The map-loadout-options reply's mechs.\"{key}\" is not an object.");
            var mech = ReadMech(key, entry);
            mechs[mech.Id] = mech;
        }
        if (mechs.Count == 0)
            throw new InvalidDataException("The map-loadout-options reply offers no mechs.");
        return new MapLoadoutChoices(weapons, mechs);
    }

    private static MapLoadoutMech ReadMech(string key, JsonObject entry)
    {
        var fields = new BridgeReply(entry, "map-loadout-options");
        var id = fields.Text("player_mech");
        var tons = fields.Number("max_tons");
        var weaponIds = fields.Texts("weapons");
        fields.Object("parts");
        var mounts = new Dictionary<string, IReadOnlyList<string>>(StringComparer.Ordinal);
        foreach (var (part, node) in entry["parts"]!.AsObject())
        {
            if (node is not JsonArray list)
                throw new InvalidDataException(
                    $"The map-loadout-options reply's mechs.\"{key}\".parts.\"{part}\" "
                    + "is not a list.");
            mounts[part] = list.Select(mount => MountFirepoint(key, part, mount)).ToList();
        }
        fields.Object("stock");
        var stockFields = new BridgeReply(entry["stock"]!.AsObject(), "map-loadout-options");
        var stockWeapons = new Dictionary<string, IReadOnlyList<string>>(StringComparer.Ordinal);
        stockFields.Object("weapons");
        foreach (var (part, node) in entry["stock"]!["weapons"]!.AsObject())
        {
            if (NamesOf(node) is not { } names)
                throw new InvalidDataException(
                    $"The map-loadout-options reply's mechs.\"{key}\".stock.weapons.\"{part}\" is "
                    + "neither a name nor a list of names.");
            stockWeapons[part] = names;
        }
        return new MapLoadoutMech(id, tons, weaponIds, mounts, new MapLoadoutStock(
            stockFields.Number("armor_tons"),
            WholeOf(stockFields, "heatsinks", key),
            WholeOf(stockFields, "jump_jets", key),
            stockWeapons));
    }

    private static string MountFirepoint(string mechKey, string part, JsonNode? mount)
    {
        if (mount is JsonObject mountObject && mountObject["firepoint"] is JsonValue value
            && value.GetValueKind() == JsonValueKind.String
            && value.TryGetValue<string>(out var firepoint))
            return firepoint;
        throw new InvalidDataException(
            $"The map-loadout-options reply's mechs.\"{mechKey}\".parts.\"{part}\" has a mount "
            + "without a firepoint.");
    }

    private static int WholeOf(BridgeReply fields, string field, string mechKey)
    {
        var number = fields.Number(field);
        if (number != Math.Truncate(number) || number < 0)
            throw new InvalidDataException(
                $"The map-loadout-options reply's mechs.\"{mechKey}\".stock.\"{field}\" is not a "
                + "whole count.");
        return (int)number;
    }

    // A part's weapons in the reply: one name or a list of names.
    private static IReadOnlyList<string>? NamesOf(JsonNode? node)
    {
        if (node is JsonValue value && value.GetValueKind() == JsonValueKind.String
            && value.TryGetValue<string>(out var name))
            return [name];
        if (node is JsonArray array)
        {
            var names = new List<string>();
            foreach (var item in array)
                if (item is JsonValue itemValue && itemValue.GetValueKind() == JsonValueKind.String
                    && itemValue.TryGetValue<string>(out var name))
                    names.Add(name);
            return names;
        }
        return null;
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

    // The orders the browser editor's demo writes for a lancemate.
    public static readonly IReadOnlyList<MapFieldChoice> OrderChoices =
        [new("escort", "Escort"), new("free_fire", "Free fire")];

    // The keys UsePilots takes off; everything else in drop_config always stays.
    private static readonly string[] OwnKeys =
        ["player_mech", "weapons", "armor_tons", "heatsinks", "jump_jets"];

    public MapProject Project => project;

    private JsonObject? Drop => project.Document[Section] as JsonObject;

    /// <summary>
    /// The map sets the player's mech itself, instead of the pilot's own. A key without a
    /// player_mech counts too: an export refuses it, so the editor has to show it.
    /// </summary>
    public bool IsOwn => Drop is { } drop && OwnKeys.Any(drop.ContainsKey);

    public string? MechId => Text(Drop, "player_mech");

    public double? ArmorTons => Number("armor_tons");
    public int? HeatSinks => Whole("heatsinks");
    public int? JumpJets => Whole("jump_jets");

    /// <summary>The drop_config as it is saved, for a check through the bridge.</summary>
    public JsonObject CheckDocument() => (JsonObject)(Drop?.DeepClone() ?? new JsonObject());

    /// <summary>drop_type and tonnage, which this editor keeps but doesn't use.</summary>
    public IReadOnlyList<string> KeptFields()
    {
        if (Drop is not { } drop) return [];
        return new[] { "drop_type", "tonnage" }.Where(drop.ContainsKey).ToList();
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
        edits.Add((drop, "weapons", StockWeapons(mech)));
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

    /// <summary>The weapons of each part, as a list whether one name or a list was saved.</summary>
    public IReadOnlyDictionary<string, IReadOnlyList<string>> Weapons()
    {
        var result = new Dictionary<string, IReadOnlyList<string>>(StringComparer.Ordinal);
        if (Drop?["weapons"] is JsonObject weapons)
            foreach (var (part, node) in weapons)
                if (NamesOf(node) is { } names)
                    result[part] = names;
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

    // A part's weapons are always written as a list, as the builder reads them.
    private void StoreWeapons(string part, IReadOnlyList<string> names, string label) =>
        project.SetDocumentField([Section, "weapons"], part,
            new JsonArray(names.Select(name => (JsonNode)JsonValue.Create(name)).ToArray()), label);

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

    private static JsonObject StockWeapons(MapLoadoutMech mech)
    {
        var weapons = new JsonObject();
        foreach (var (part, names) in mech.Stock.Weapons)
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
        Number(key) is { } number && number == Math.Truncate(number) ? (int)number : null;

    private static string? Text(JsonObject? owner, string key) =>
        owner?[key] is JsonValue value && value.GetValueKind() == JsonValueKind.String
            && value.TryGetValue<string>(out var text) ? text : null;

    // A part's saved value is one name or a list of names.
    private static IReadOnlyList<string>? NamesOf(JsonNode? node)
    {
        if (node is JsonValue value && value.GetValueKind() == JsonValueKind.String
            && value.TryGetValue<string>(out var name))
            return [name];
        if (node is JsonArray array)
        {
            var names = new List<string>();
            foreach (var item in array)
                if (item is JsonValue itemValue && itemValue.GetValueKind() == JsonValueKind.String
                    && itemValue.TryGetValue<string>(out var name))
                    names.Add(name);
            return names;
        }
        return null;
    }
}
