using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using Microsoft.AspNetCore.Http;

namespace Mw3Directory.Server;

/// <summary>
/// Enforces peer IPv4, destination port, proxy-header, and cross-origin write rules.
/// </summary>
public sealed class EndpointPolicy
{
    public const int MinGamePort = 1024;
    public const int MaxGamePort = 65535;

    private static readonly string[] ForbiddenForwardingHeaders =
    [
        "Forwarded",
        "X-Real-IP",
        "CF-Connecting-IP",
        "True-Client-IP",
        "X-Client-IP",
        "Via",
    ];

    private readonly HashSet<uint>? _allowedTestPeers;

    private EndpointPolicy(HashSet<uint>? allowedTestPeers)
    {
        _allowedTestPeers = allowedTestPeers;
    }

    /// <summary>
    /// Production policy: allows only globally routable public IPv4 peers and destinations.
    /// </summary>
    public static EndpointPolicy CreatePublicOnly() => new(allowedTestPeers: null);

    /// <summary>
    /// Test-only policy: allows only the explicitly configured IPv4 peer addresses.
    /// </summary>
    public static EndpointPolicy CreateTestAllowList(IEnumerable<IPAddress> allowedAddresses)
    {
        var allowed = new HashSet<uint>();
        foreach (IPAddress address in allowedAddresses)
        {
            if (!TryNormalizeIpv4(address, out IPAddress ipv4))
            {
                throw new ArgumentException(
                    $"Allowed peer '{address}' must be an IPv4 address.",
                    nameof(allowedAddresses));
            }

            allowed.Add(ToUint32BigEndian(ipv4));
        }

        if (allowed.Count == 0)
        {
            throw new ArgumentException(
                "Test allowlist requires at least one IPv4 address.",
                nameof(allowedAddresses));
        }

        return new EndpointPolicy(allowed);
    }

    public bool IsTestMode => _allowedTestPeers is not null;

    public bool IsAllowedPeer(IPAddress ipv4)
    {
        if (!TryNormalizeIpv4(ipv4, out IPAddress normalized))
        {
            return false;
        }

        if (_allowedTestPeers is not null)
        {
            return _allowedTestPeers.Contains(ToUint32BigEndian(normalized));
        }

        return IsPublicIpv4(normalized);
    }

    public bool IsAllowedDestination(IPAddress ipv4, int port)
    {
        return IsValidGamePort(port) && IsAllowedPeer(ipv4);
    }

    public static bool IsValidGamePort(int port)
    {
        return port is >= MinGamePort and <= MaxGamePort;
    }

    public static bool TryNormalizeIpv4(IPAddress? address, out IPAddress ipv4)
    {
        if (address is null)
        {
            ipv4 = IPAddress.None;
            return false;
        }

        if (address.IsIPv4MappedToIPv6)
        {
            address = address.MapToIPv4();
        }

        if (address.AddressFamily != AddressFamily.InterNetwork)
        {
            ipv4 = IPAddress.None;
            return false;
        }

        ipv4 = address;
        return true;
    }

    public static uint ToUint32BigEndian(IPAddress ipv4)
    {
        Span<byte> bytes = stackalloc byte[4];
        if (!ipv4.TryWriteBytes(bytes, out int written) || written != 4)
        {
            throw new ArgumentException("Expected an IPv4 address.", nameof(ipv4));
        }

        return BinaryPrimitives.ReadUInt32BigEndian(bytes);
    }

    /// <summary>
    /// Returns true only for globally routable unicast IPv4 addresses (excludes IANA special ranges).
    /// </summary>
    public static bool IsPublicIpv4(IPAddress address)
    {
        if (!TryNormalizeIpv4(address, out IPAddress ipv4))
        {
            return false;
        }

        Span<byte> b = stackalloc byte[4];
        if (!ipv4.TryWriteBytes(b, out int written) || written != 4)
        {
            return false;
        }

        byte first = b[0];
        byte second = b[1];
        byte third = b[2];

        bool isThisNetwork = first == 0;
        bool isPrivate10 = first == 10;
        bool isCgnat = first == 100 && (second & 0xC0) == 64;
        bool isLoopback = first == 127;
        bool isLinkLocal = first == 169 && second == 254;
        bool isPrivate172 = first == 172 && second is >= 16 and <= 31;
        bool isIetfProtocol = first == 192 && second == 0 && third == 0;
        bool isTestNet1 = first == 192 && second == 0 && third == 2;
        bool isSixToFourRelay = first == 192 && second == 88 && third == 99;
        bool isPrivate192 = first == 192 && second == 168;
        bool isBenchmarking = first == 198 && second is 18 or 19;
        bool isTestNet2 = first == 198 && second == 51 && third == 100;
        bool isTestNet3 = first == 203 && second == 0 && third == 113;
        bool isMulticastOrReserved = first >= 224;

        return !(isThisNetwork
            || isPrivate10
            || isCgnat
            || isLoopback
            || isLinkLocal
            || isPrivate172
            || isIetfProtocol
            || isTestNet1
            || isSixToFourRelay
            || isPrivate192
            || isBenchmarking
            || isTestNet2
            || isTestNet3
            || isMulticastOrReserved);
    }

    /// <summary>
    /// Returns true for local unicast IPv4 interfaces allowed in --serve-local mode.
    /// Rejects 0.0.0.0, broadcast, multicast, and public internet addresses.
    /// </summary>
    public static bool IsLocalBindIpv4(IPAddress address)
    {
        if (!TryNormalizeIpv4(address, out IPAddress ipv4))
        {
            return false;
        }

        Span<byte> b = stackalloc byte[4];
        if (!ipv4.TryWriteBytes(b, out int written) || written != 4)
        {
            return false;
        }

        byte first = b[0];
        byte second = b[1];

        bool isLoopback = first == 127;
        bool isPrivate10 = first == 10;
        bool isPrivate172 = first == 172 && second is >= 16 and <= 31;
        bool isPrivate192 = first == 192 && second == 168;
        bool isLinkLocal = first == 169 && second == 254;

        return isLoopback || isPrivate10 || isPrivate172 || isPrivate192 || isLinkLocal;
    }

    public static bool HasForbiddenForwardingHeaders(IHeaderDictionary headers)
    {
        foreach (string key in headers.Keys)
        {
            if (key.StartsWith("X-Forwarded-", StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }

            foreach (string forbidden in ForbiddenForwardingHeaders)
            {
                if (string.Equals(key, forbidden, StringComparison.OrdinalIgnoreCase))
                {
                    return true;
                }
            }
        }

        return false;
    }

    public static bool IsCrossOriginWrite(HttpRequest request)
    {
        if (!HttpMethods.IsPost(request.Method))
        {
            return false;
        }

        if (request.Headers.ContainsKey("Origin"))
        {
            return true;
        }

        if (request.Headers.TryGetValue("Sec-Fetch-Site", out var fetchSite))
        {
            string value = fetchSite.ToString();
            if (!string.Equals(value, "none", StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
        }

        return false;
    }
}
