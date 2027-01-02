using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Http.Json;
using System.Net.Sockets;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace MW3RemasterLauncher.Core;

/// <summary>The public server list on corecritical.dev (website/functions/api/servers).</summary>
public sealed class ServerListClient
{
    private static readonly Uri Endpoint = new("https://corecritical.dev/api/servers");
    private static readonly HttpClient SharedClient = CreateClient();
    private const int MostServers = 2000;
    private readonly HttpClient _client;
    private readonly Uri _endpoint;

    public ServerListClient(HttpClient? client = null, Uri? endpoint = null)
    {
        _client = client ?? SharedClient;
        _endpoint = endpoint ?? Endpoint;
    }

    private static HttpClient CreateClient()
    {
        // Over IPv4, like the servers' own reports: only then does the list notice that a player
        // is in the same home network as a server, where the public address does not work.
        var handler = new SocketsHttpHandler { ConnectCallback = ConnectOverIpv4Async };
        var client = new HttpClient(handler)
        {
            Timeout = TimeSpan.FromSeconds(10), MaxResponseContentBufferSize = 2 * 1024 * 1024
        };
        client.DefaultRequestHeaders.UserAgent.ParseAdd("CoreCriticalLauncher-Servers/1.0");
        return client;
    }

    private static async ValueTask<Stream> ConnectOverIpv4Async(
        SocketsHttpConnectionContext context, CancellationToken cancellation)
    {
        var socket = new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp) { NoDelay = true };
        try
        {
            await socket.ConnectAsync(context.DnsEndPoint, cancellation).ConfigureAwait(false);
            return new NetworkStream(socket, ownsSocket: true);
        }
        catch
        {
            socket.Dispose();
            throw;
        }
    }

    public async Task<IReadOnlyList<GameServerInfo>> GetServersAsync(CancellationToken cancellation)
    {
        using var response = await _client.GetAsync(_endpoint, cancellation).ConfigureAwait(false);
        response.EnsureSuccessStatusCode();
        var list = await ReadAsync<ListResponse>(response, cancellation).ConfigureAwait(false);
        if (list.Format != 1 || list.Servers == null) throw new InvalidDataException("Unknown kind of server list.");
        return [.. list.Servers.Where(IsUsable).Take(MostServers).DistinctBy(entry => entry.Id).Select(entry => new GameServerInfo
        {
            Id = entry.Id!,
            Name = ServerText.Clean(entry.Name),
            Map = ServerText.Clean(entry.Map),
            State = entry.State ?? "",
            Players = entry.Players,
            MaxPlayers = entry.MaxPlayers,
            Protocol = entry.Protocol,
            GameVersion = entry.GameVersion,
            EstimatedPing = entry.EstimatedPing is >= 0 and < 10_000 ? entry.EstimatedPing : null
        })];
    }

    private static bool IsUsable(Entry? entry) =>
        entry != null && IsId(entry.Id) && entry.Protocol != 0 && ServerText.Clean(entry.Name).Length > 0 &&
        entry.MaxPlayers is >= 1 and <= 64 && entry.Players >= 0 && entry.Players <= entry.MaxPlayers;

    /// <summary>An id of the public list, which goes into the path of a request.</summary>
    public static bool IsId(string? id) =>
        id is { Length: 32 } && id.All(character => character is >= '0' and <= '9' or >= 'a' and <= 'f');

    /// <summary>Asks for the address of one server. Null if the list does not have it any more.</summary>
    public async Task<IPEndPoint?> FindAddressAsync(string id, CancellationToken cancellation)
    {
        if (!IsId(id)) throw new ArgumentException("This is no id of the public list.", nameof(id));
        using var response = await _client.PostAsync(new Uri($"{_endpoint}/{id}/address"), null, cancellation)
            .ConfigureAwait(false);
        if (response.StatusCode == HttpStatusCode.NotFound) return null;
        response.EnsureSuccessStatusCode();
        var found = await ReadAsync<AddressResponse>(response, cancellation).ConfigureAwait(false);
        if (!IPAddress.TryParse(found.Address, out var address) || address.AddressFamily != AddressFamily.InterNetwork ||
            found.Port is < 1 or > 65535)
            throw new InvalidDataException("The server list returned no usable address.");
        return new IPEndPoint(address, found.Port);
    }

    private static async Task<T> ReadAsync<T>(HttpResponseMessage response, CancellationToken cancellation)
    {
        try
        {
            return await response.Content.ReadFromJsonAsync<T>(cancellation).ConfigureAwait(false) ??
                throw new InvalidDataException("The server list returned nothing.");
        }
        catch (Exception error) when (error is JsonException or NotSupportedException or InvalidOperationException)
        {
            throw new InvalidDataException("The server list returned something else than a list.", error);
        }
    }

    private sealed record ListResponse(int Format, Entry?[]? Servers);
    private sealed record AddressResponse(string? Address, int Port);
    private sealed record Entry(
        string? Id, string? Name, string? Map, string? State, int Players, uint Protocol,
        [property: JsonPropertyName("max_players")] int MaxPlayers,
        [property: JsonPropertyName("game_version")] uint GameVersion,
        [property: JsonPropertyName("ping_estimate_ms")] int? EstimatedPing);
}

/// <summary>Text from strangers' servers.</summary>
internal static class ServerText
{
    private const int LongestText = 63;

    // Without control characters, and without the invisible ones that reorder the text around them.
    public static string Clean(string? text)
    {
        var kept = (text ?? "").Where(character => !char.IsControl(character) &&
            char.GetUnicodeCategory(character) is not (System.Globalization.UnicodeCategory.Format or
                System.Globalization.UnicodeCategory.LineSeparator or
                System.Globalization.UnicodeCategory.ParagraphSeparator));
        return new string([.. kept.Take(LongestText)]).Trim();
    }
}
