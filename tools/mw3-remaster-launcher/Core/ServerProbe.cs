using System.Buffers.Binary;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Text;

namespace MW3RemasterLauncher.Core;

/// <summary>What a server itself says, and how long its answer took.</summary>
public sealed record ServerAnswer(string Name, int Players, int MaxPlayers, uint Protocol, uint GameVersion, int Ping);

/// <summary>
/// Asks a game server directly, as the game's own search for servers does (net_enet.cpp). It
/// takes no player's place on the server.
/// </summary>
public static class ServerProbe
{
    // The server gives each address at most four answers in a second. The game itself and other
    // players behind the same router need some of them.
    private const int Tries = 3;
    private static readonly TimeSpan TryTimeout = TimeSpan.FromMilliseconds(1000);
    private static readonly TimeSpan Pause = TimeSpan.FromMilliseconds(300);
    private static readonly byte[] AnswerStart = "MW3R!"u8.ToArray();

    /// <summary>The best of a few tries. Null if the server does not answer.</summary>
    public static async Task<ServerAnswer?> AskAsync(IPEndPoint server, CancellationToken cancellation)
    {
        ServerAnswer? best = null;
        for (var attempt = 0; attempt < Tries; attempt++)
        {
            if (attempt > 0) await Task.Delay(Pause, cancellation).ConfigureAwait(false);
            var answer = await AskOnceAsync(server, cancellation).ConfigureAwait(false);
            if (answer != null && (best == null || answer.Ping < best.Ping)) best = answer;
        }
        return best;
    }

    private static async Task<ServerAnswer?> AskOnceAsync(IPEndPoint server, CancellationToken cancellation)
    {
        // A socket for each try, so that a late answer is never taken for that of the next try.
        using var socket = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancellation);
        timeout.CancelAfter(TryTimeout);
        // The server ignores shorter questions, so that nobody can use it to multiply traffic.
        var question = new byte[128];
        "MW3R?"u8.CopyTo(question);
        var buffer = new byte[2048];
        try
        {
            // Connected: packets from anybody else do not arrive here.
            await socket.ConnectAsync(server, timeout.Token).ConfigureAwait(false);
            var clock = Stopwatch.StartNew();
            await socket.SendAsync(question, timeout.Token).ConfigureAwait(false);
            var size = await socket.ReceiveAsync(buffer, timeout.Token).ConfigureAwait(false);
            return Read(buffer.AsSpan(0, size), (int)Math.Ceiling(clock.Elapsed.TotalMilliseconds));
        }
        catch (SocketException)
        {
            return null;
        }
        catch (OperationCanceledException) when (!cancellation.IsCancellationRequested)
        {
            return null;
        }
    }

    /// <summary>Null if this is not the answer of a game server.</summary>
    public static ServerAnswer? Read(ReadOnlySpan<byte> data, int ping)
    {
        // "MW3R!", protocol (4 bytes), port (2), length of the name (4), the name, and then
        // numbers of 4 bytes: players, most players and four words, of which the second is the
        // game's version.
        const int NameAt = 15;
        if (data.Length < NameAt || !data.StartsWith(AnswerStart)) return null;
        var nameLength = BinaryPrimitives.ReadUInt32LittleEndian(data[11..]);
        if (nameLength > data.Length - NameAt) return null;
        var numbers = data[(NameAt + (int)nameLength)..];
        if (numbers.Length < 6 * 4) return null;
        var players = BinaryPrimitives.ReadUInt32LittleEndian(numbers);
        var maxPlayers = BinaryPrimitives.ReadUInt32LittleEndian(numbers[4..]);
        if (maxPlayers is 0 or > 64 || players > maxPlayers) return null;
        var protocol = BinaryPrimitives.ReadUInt32LittleEndian(data[5..]);
        if (protocol == 0) return null;
        var name = ServerText.Clean(Encoding.UTF8.GetString(data.Slice(NameAt, (int)nameLength)));
        return new ServerAnswer(name, (int)players, (int)maxPlayers,
            protocol,
            BinaryPrimitives.ReadUInt32LittleEndian(numbers[12..]), ping);
    }
}
