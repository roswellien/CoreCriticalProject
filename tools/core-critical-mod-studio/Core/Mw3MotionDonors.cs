using System.Buffers.Binary;
using System.IO;
using System.Text;

namespace CoreCriticalModStudio.Core;

/// <summary>One mech of the installed game. Its knees decide which models it can move.</summary>
public sealed record Mw3MotionDonor(string Name, bool ReverseKnees)
{
    /// <summary>True for the mech that Studio thinks fits the imported model best.</summary>
    public bool IsSuggested { get; init; }

    /// <summary>Why an import can't move like this mech yet; null when it can.</summary>
    public string? Refusal { get; init; }

    public bool CanBeChosen => Refusal is null;

    public string Label => BoneNames.Capitalise(Name) + (IsSuggested ? " – suggested" : "");

    public string Details => Refusal is null
        ? $"Knees bend {(ReverseKnees ? "backwards" : "forwards")}"
        : Refusal;

    // Screen readers and typing in the list use this text.
    public override string ToString() => $"{Label}. {Details}";
}

/// <summary>
/// Lists the mechs in the installed game, so that nobody has to type a name. Only the names and
/// the knee setting are read here; the game's own runtime decodes the chosen mech.
/// </summary>
public static class Mw3MotionDonors
{
    private const long MaximumArchiveBytes = 64L * 1024 * 1024;

    // zbd archives end with a table of 148-byte entries (start, length, a 64-byte name and
    // fields that don't matter here), then a version and the number of entries.
    private const int EntryBytes = 148;
    private const int NameOffset = 8;
    private const int NameBytes = 64;
    private const int TrailerBytes = 8;
    private const int MaximumEntries = 4096;

    private const string DefinitionPrefix = "dfn_";
    private const string DefinitionSuffix = ".zrd";

    // Battle armour has a definition like a mech, but no mech skeleton to follow.
    private const string BattleArmour = "elemental";

    public static IReadOnlyList<Mw3MotionDonor> Read(string stockRoot)
    {
        var path = Path.Combine(stockRoot, "zbd", "reader.zbd");
        ExportSource.RequireUnlinkedPath(path);
        if (!File.Exists(path))
            throw new FileNotFoundException(
                "The MW3 game files are incomplete: zbd\\reader.zbd is missing. "
                + "Check the game folder in the launcher's setup.");
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
        if (stream.Length is < TrailerBytes or > MaximumArchiveBytes)
            throw Damaged();
        var archive = new byte[stream.Length];
        stream.ReadExactly(archive);
        return Parse(archive);
    }

    internal static IReadOnlyList<Mw3MotionDonor> Parse(byte[] archive)
    {
        if (archive.Length < TrailerBytes) throw Damaged();
        int trailer = archive.Length - TrailerBytes;
        uint version = BinaryPrimitives.ReadUInt32LittleEndian(archive.AsSpan(trailer));
        uint count = BinaryPrimitives.ReadUInt32LittleEndian(archive.AsSpan(trailer + 4));
        if (version != 1 || count > MaximumEntries || count * EntryBytes > trailer) throw Damaged();

        var donors = new List<Mw3MotionDonor>();
        int table = trailer - (int)count * EntryBytes;
        for (int index = 0; index < count; index++)
        {
            var entry = archive.AsSpan(table + index * EntryBytes, EntryBytes);
            string file = ReadName(entry.Slice(NameOffset, NameBytes));
            if (!file.StartsWith(DefinitionPrefix, StringComparison.OrdinalIgnoreCase)
                || !file.EndsWith(DefinitionSuffix, StringComparison.OrdinalIgnoreCase)) continue;
            string name =
                file[DefinitionPrefix.Length..^DefinitionSuffix.Length].ToLowerInvariant();
            if (name == BattleArmour || !MechProject.IsValidIdentifier(name)) continue;

            long start = BinaryPrimitives.ReadUInt32LittleEndian(entry);
            long length = BinaryPrimitives.ReadUInt32LittleEndian(entry[4..]);
            if (start + length > table) throw Damaged();
            bool? reverseKnees = ReadKneeSetting(archive.AsSpan((int)start, (int)length));
            if (reverseKnees is { } reverse) donors.Add(new Mw3MotionDonor(name, reverse));
        }
        if (donors.Count == 0)
            throw new InvalidDataException(
                "No mechs were found in the MW3 game files. "
                + "Check the game folder in the launcher's setup.");
        return donors.OrderBy(donor => donor.Name, StringComparer.Ordinal).ToList();
    }

    private static string ReadName(ReadOnlySpan<byte> field)
    {
        int end = field.IndexOf((byte)0);
        return Encoding.ASCII.GetString(end < 0 ? field : field[..end]);
    }

    /// <summary>Finds chicken ( "true" ) in a definition; null when it isn't there.</summary>
    private static bool? ReadKneeSetting(ReadOnlySpan<byte> definition)
    {
        // Every value starts with its kind: 3 is text (then its length), 4 is a list (then its
        // number of items plus one). So this is the text "chicken" followed by a one-item list.
        ReadOnlySpan<byte> key =
        [
            3, 0, 0, 0, 7, 0, 0, 0, .. "chicken"u8, 4, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0
        ];
        int found = definition.IndexOf(key);
        if (found < 0) return null;
        var value = definition[(found + key.Length)..];
        if (value.StartsWith("\u0004\0\0\0true"u8)) return true;
        if (value.StartsWith("\u0005\0\0\0false"u8)) return false;
        return null;
    }

    private static InvalidDataException Damaged() =>
        new("zbd\\reader.zbd is damaged or from an unknown version of the game.");
}
