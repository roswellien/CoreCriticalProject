using System.Net;
using System.Net.Sockets;

namespace MW3RemasterLauncher.Core;

/// <summary>One dedicated server as the SERVERS page knows it.</summary>
public sealed record GameServerInfo
{
    /// <summary>The public list's id, or the address of a server that the player added.</summary>
    public required string Id { get; init; }
    public string Name { get; init; } = "";
    public string Map { get; init; } = "";
    /// <summary>"waiting", "lobby" or "playing"; empty if unknown.</summary>
    public string State { get; init; } = "";
    public int Players { get; init; }
    public int MaxPlayers { get; init; }
    public uint Protocol { get; init; }
    public uint GameVersion { get; init; }
    /// <summary>In milliseconds; null if unknown.</summary>
    public int? EstimatedPing { get; init; }
    public int? MeasuredPing { get; init; }
    public bool IsAddedByPlayer { get; init; }
    public bool IsFavourite { get; init; }

    public int? Ping => MeasuredPing ?? EstimatedPing;
    public bool IsFull => MaxPlayers > 0 && Players >= MaxPlayers;

    // The values of the game this launcher is released with: kProtocol in net_enet.cpp and
    // kGameVersion in mp_version.h. ServerBrowserChecks compares them with those files.
    public const uint OwnProtocol = 2;
    public const uint OwnGameVersion = 0x28;
    public const string OwnVersion = "2.40"; // as Version below
    /// <summary>The network's version and the game's. The launcher's own number says neither.</summary>
    public string Version => $"{Protocol}.{GameVersion}";
    /// <summary>A server that has not answered yet (Protocol 0) counts as the same.</summary>
    public bool IsOtherVersion =>
        Protocol != 0 && (Protocol != OwnProtocol || GameVersion != OwnGameVersion);
}

public enum ServerSort { Name, Map, Players, Ping }

/// <summary>Which servers the page shows, and in which order.</summary>
public sealed record ServerFilter
{
    public string Search { get; init; } = "";
    public bool HideFull { get; init; }
    public bool HideEmpty { get; init; }
    public ServerSort Sort { get; init; } = ServerSort.Players;
    public bool IsReversed { get; init; }

    public IReadOnlyList<GameServerInfo> Apply(IEnumerable<GameServerInfo> servers)
    {
        var search = Search.Trim();
        var shown = servers.Where(server =>
            (search.Length == 0 || Contains(server.Name, search) || Contains(server.Map, search)) &&
            !(HideFull && server.IsFull) && !(HideEmpty && server.Players == 0)).ToList();
        shown.Sort(Compare);
        return shown;
    }

    private static bool Contains(string text, string search) =>
        text.Contains(search, StringComparison.CurrentCultureIgnoreCase);

    private int Compare(GameServerInfo one, GameServerInfo other)
    {
        // Favourites stay on top whatever the order is.
        if (one.IsFavourite != other.IsFavourite) return one.IsFavourite ? -1 : 1;
        var byName = string.Compare(one.Name, other.Name, StringComparison.CurrentCultureIgnoreCase);
        var order = Sort switch
        {
            ServerSort.Name => byName,
            ServerSort.Map => string.Compare(one.Map, other.Map, StringComparison.CurrentCultureIgnoreCase),
            // Most players first, as that is what one looks for.
            ServerSort.Players => other.Players.CompareTo(one.Players),
            _ => (one.Ping ?? int.MaxValue).CompareTo(other.Ping ?? int.MaxValue)
        };
        if (order != 0) return IsReversed ? -order : order;
        return byName != 0 ? byName : string.CompareOrdinal(one.Id, other.Id);
    }
}

/// <summary>An address as a player types it: "host" or "host:port".</summary>
public static class ServerAddress
{
    public const int UsualPort = 27930;
    private const int LongestHostName = 253; // The system refuses longer ones.

    /// <summary>Returns it in one spelling, or null if it is no address.</summary>
    public static string? Normalize(string text)
    {
        var parts = text.Trim().ToLowerInvariant().Split(':');
        if (parts.Length > 2 || parts[0].Length > LongestHostName || Uri.CheckHostName(parts[0]) is not (UriHostNameType.Dns or UriHostNameType.IPv4))
            return null;
        // "1.2.3" would pass as a name, and the system would take it for 1.2.0.3.
        if (parts[0].All(character => char.IsAsciiDigit(character) || character == '.') &&
            (parts[0].Count(character => character == '.') != 3 || !IPAddress.TryParse(parts[0], out _)))
            return null;
        var port = UsualPort;
        if (parts.Length == 2 && (!int.TryParse(parts[1], System.Globalization.NumberStyles.None,
                System.Globalization.CultureInfo.InvariantCulture, out port) || port is < 1 or > 65535))
            return null;
        return $"{parts[0]}:{port}";
    }

    /// <summary>Finds the IPv4 address, the only kind that the game speaks.</summary>
    public static async Task<IPEndPoint> ResolveAsync(string normalized, CancellationToken cancellation)
    {
        var colon = normalized.LastIndexOf(':');
        var port = int.Parse(normalized[(colon + 1)..], System.Globalization.CultureInfo.InvariantCulture);
        var addresses = await Dns.GetHostAddressesAsync(normalized[..colon], AddressFamily.InterNetwork,
            cancellation).ConfigureAwait(false);
        if (addresses.Length == 0) throw new SocketException((int)SocketError.HostNotFound);
        return new IPEndPoint(addresses[0], port);
    }
}
