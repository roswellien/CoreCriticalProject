using System.IO;
using System.Text.Json;

namespace MW3RemasterLauncher.Core;

/// <summary>The player's favourites and own servers, kept in servers.json in the data folder.</summary>
public sealed class SavedServers
{
    private const int MostEntries = 200;
    private const long MostBytes = 256 * 1024;
    private static readonly JsonSerializerOptions Options = new(JsonSerializerDefaults.Web) { WriteIndented = true };
    private readonly string _path;
    private HashSet<string> _favourites = new(StringComparer.Ordinal);
    // By address. The name is what the server last said, to know it by while it is off.
    private SortedDictionary<string, string> _added = new(StringComparer.Ordinal);

    public SavedServers(string dataRoot)
    {
        _path = Path.Combine(dataRoot, "servers.json");
        try
        {
            if (!File.Exists(_path) || new FileInfo(_path).Length > MostBytes) return;
            var content = JsonSerializer.Deserialize<Content>(File.ReadAllText(_path), Options);
            foreach (var id in (content?.Favourites ?? []).Take(MostEntries))
                if (id != null) _favourites.Add(id);
            foreach (var (address, name) in (content?.Added ?? []).Take(MostEntries))
                if (ServerAddress.Normalize(address) == address) _added[address] = ServerText.Clean(name);
        }
        // A damaged file costs the player this list, but never the page.
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException) { }
    }

    public IReadOnlyDictionary<string, string> Added => _added;
    public bool IsFavourite(string id) => _favourites.Contains(id);

    public void SetFavourite(string id, bool isFavourite)
    {
        if (isFavourite && _favourites.Count >= MostEntries) return;
        var favourites = new HashSet<string>(_favourites, StringComparer.Ordinal);
        var isChanged = isFavourite ? favourites.Add(id) : favourites.Remove(id);
        if (isChanged) Save(favourites, _added);
    }

    /// <summary>Takes an address in the spelling of <see cref="ServerAddress.Normalize"/>.</summary>
    public void Add(string address, string name = "")
    {
        if (_added.TryGetValue(address, out var known) ? known == name || name.Length == 0 : _added.Count >= MostEntries)
            return;
        Save(_favourites, new(_added, StringComparer.Ordinal) { [address] = name });
    }

    public void Remove(string address)
    {
        var favourites = new HashSet<string>(_favourites, StringComparer.Ordinal);
        var added = new SortedDictionary<string, string>(_added, StringComparer.Ordinal);
        var wasFavourite = favourites.Remove(address);
        if (added.Remove(address) || wasFavourite) Save(favourites, added);
    }

    // What cannot be saved does not count, so that the page never shows more than there will be.
    private void Save(HashSet<string> favourites, SortedDictionary<string, string> added)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(_path)!);
        var newPath = _path + ".new";
        File.WriteAllText(newPath, JsonSerializer.Serialize(new Content([.. favourites], new(added)), Options));
        File.Move(newPath, _path, overwrite: true);
        (_favourites, _added) = (favourites, added);
    }

    private sealed record Content(string?[]? Favourites, Dictionary<string, string>? Added);
}
