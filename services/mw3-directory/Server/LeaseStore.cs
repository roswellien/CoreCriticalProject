using System.Buffers;
using System.Buffers.Binary;
using System.Net;
using System.Security.Cryptography;
using System.Text.Json;

namespace Mw3Directory.Server;

/// <summary>
/// Canonical IPv4 + UDP port key used for deterministic endpoint sorting and cursors.
/// </summary>
public readonly record struct EndpointKey(uint IpBigEndian, ushort Port) : IComparable<EndpointKey>
{
    public static EndpointKey From(IPAddress ipv4, int port)
    {
        return new EndpointKey(EndpointPolicy.ToUint32BigEndian(ipv4), checked((ushort)port));
    }

    public int CompareTo(EndpointKey other)
    {
        int ipComparison = IpBigEndian.CompareTo(other.IpBigEndian);
        return ipComparison != 0 ? ipComparison : Port.CompareTo(other.Port);
    }

    public IPAddress ToIpAddress()
    {
        Span<byte> bytes = stackalloc byte[4];
        BinaryPrimitives.WriteUInt32BigEndian(bytes, IpBigEndian);
        return new IPAddress(bytes);
    }

    public string ToEndpointString() => $"{ToIpAddress()}:{Port}";

    /// <summary>
    /// Encodes the 6-byte endpoint key (4-byte IPv4 + 2-byte port, big-endian) as unpadded base64url.
    /// </summary>
    public string EncodeCursor()
    {
        byte[] raw = new byte[6];
        BinaryPrimitives.WriteUInt32BigEndian(raw.AsSpan(0, 4), IpBigEndian);
        BinaryPrimitives.WriteUInt16BigEndian(raw.AsSpan(4, 2), Port);
        return Convert.ToBase64String(raw).Replace('+', '-').Replace('/', '_').TrimEnd('=');
    }

    public static bool TryDecodeCursor(string cursor, out EndpointKey key)
    {
        key = default;
        // Six raw bytes encode to exactly eight unpadded base64url characters.
        if (string.IsNullOrEmpty(cursor) || cursor.Length != 8)
        {
            return false;
        }

        Span<char> standard = stackalloc char[8];
        for (int i = 0; i < 8; i++)
        {
            char c = cursor[i];
            if (c is (>= 'A' and <= 'Z') or (>= 'a' and <= 'z') or (>= '0' and <= '9'))
            {
                standard[i] = c;
            }
            else if (c == '-')
            {
                standard[i] = '+';
            }
            else if (c == '_')
            {
                standard[i] = '/';
            }
            else
            {
                return false;
            }
        }

        Span<byte> decoded = stackalloc byte[6];
        if (!Convert.TryFromBase64Chars(standard, decoded, out int bytesWritten) || bytesWritten != 6)
        {
            return false;
        }

        uint ip = BinaryPrimitives.ReadUInt32BigEndian(decoded[..4]);
        ushort port = BinaryPrimitives.ReadUInt16BigEndian(decoded[4..6]);
        if (!EndpointPolicy.IsValidGamePort(port))
        {
            return false;
        }

        key = new EndpointKey(ip, port);
        return true;
    }
}

/// <summary>
/// Unverified optional host claims kept separate from directory-confirmed endpoint facts.
/// </summary>
public sealed record ServerClaims(string Map, string Mode, string Mod);

/// <summary>
/// Validated, frozen listing metadata captured at POST /v1/begin.
/// </summary>
public sealed record ServerListingDraft(
    ushort Port,
    string Name,
    string Description,
    string Region,
    string Version,
    int Protocol,
    int Pilots,
    int Capacity,
    string Capabilities,
    ServerClaims Claims);

/// <summary>
/// Read-only snapshot of an active lease for JSON serialization.
/// </summary>
public sealed record ServerLeaseView(
    EndpointKey Endpoint,
    string Ip,
    int Port,
    int RemainingMs,
    ServerListingDraft Details);

/// <summary>
/// Outcome counters with zero user-identifying or secret data.
/// </summary>
public sealed class DirectoryMetrics
{
    private long _beginAccepted;
    private long _beginRejectedInvalid;
    private long _beginRejectedPolicy;
    private long _beginRejectedQuota;
    private long _beginRejectedRateLimit;

    private long _challengeAccepted;
    private long _challengeRejectedInvalid;
    private long _challengeRejectedPolicy;
    private long _challengeRejectedAuth;
    private long _challengeRejectedState;
    private long _challengeRejectedExpired;
    private long _challengeRejectedRateLimit;
    private long _challengeUdpSendFailed;

    private long _proveAccepted;
    private long _proveRejectedInvalid;
    private long _proveRejectedPolicy;
    private long _proveRejectedAuth;
    private long _proveRejectedState;
    private long _proveRejectedExpired;
    private long _proveRejectedQuota;
    private long _proveRejectedRateLimit;

    private long _listServed;
    private long _listRejectedInvalid;
    private long _listRejectedPolicy;
    private long _listRejectedRateLimit;

    private long _leasesExpired;
    private long _pendingExpired;

    public long BeginAccepted => Interlocked.Read(ref _beginAccepted);
    public long BeginRejectedInvalid => Interlocked.Read(ref _beginRejectedInvalid);
    public long BeginRejectedPolicy => Interlocked.Read(ref _beginRejectedPolicy);
    public long BeginRejectedQuota => Interlocked.Read(ref _beginRejectedQuota);
    public long BeginRejectedRateLimit => Interlocked.Read(ref _beginRejectedRateLimit);

    public long ChallengeAccepted => Interlocked.Read(ref _challengeAccepted);
    public long ChallengeRejectedInvalid => Interlocked.Read(ref _challengeRejectedInvalid);
    public long ChallengeRejectedPolicy => Interlocked.Read(ref _challengeRejectedPolicy);
    public long ChallengeRejectedAuth => Interlocked.Read(ref _challengeRejectedAuth);
    public long ChallengeRejectedState => Interlocked.Read(ref _challengeRejectedState);
    public long ChallengeRejectedExpired => Interlocked.Read(ref _challengeRejectedExpired);
    public long ChallengeRejectedRateLimit => Interlocked.Read(ref _challengeRejectedRateLimit);
    public long ChallengeUdpSendFailed => Interlocked.Read(ref _challengeUdpSendFailed);

    public long ProveAccepted => Interlocked.Read(ref _proveAccepted);
    public long ProveRejectedInvalid => Interlocked.Read(ref _proveRejectedInvalid);
    public long ProveRejectedPolicy => Interlocked.Read(ref _proveRejectedPolicy);
    public long ProveRejectedAuth => Interlocked.Read(ref _proveRejectedAuth);
    public long ProveRejectedState => Interlocked.Read(ref _proveRejectedState);
    public long ProveRejectedExpired => Interlocked.Read(ref _proveRejectedExpired);
    public long ProveRejectedQuota => Interlocked.Read(ref _proveRejectedQuota);
    public long ProveRejectedRateLimit => Interlocked.Read(ref _proveRejectedRateLimit);

    public long ListServed => Interlocked.Read(ref _listServed);
    public long ListRejectedInvalid => Interlocked.Read(ref _listRejectedInvalid);
    public long ListRejectedPolicy => Interlocked.Read(ref _listRejectedPolicy);
    public long ListRejectedRateLimit => Interlocked.Read(ref _listRejectedRateLimit);

    public long LeasesExpired => Interlocked.Read(ref _leasesExpired);
    public long PendingExpired => Interlocked.Read(ref _pendingExpired);

    public void RecordBeginAccepted() => Interlocked.Increment(ref _beginAccepted);
    public void RecordBeginRejectedInvalid() => Interlocked.Increment(ref _beginRejectedInvalid);
    public void RecordBeginRejectedPolicy() => Interlocked.Increment(ref _beginRejectedPolicy);
    public void RecordBeginRejectedQuota() => Interlocked.Increment(ref _beginRejectedQuota);
    public void RecordBeginRejectedRateLimit() => Interlocked.Increment(ref _beginRejectedRateLimit);

    public void RecordChallengeAccepted() => Interlocked.Increment(ref _challengeAccepted);
    public void RecordChallengeRejectedInvalid() => Interlocked.Increment(ref _challengeRejectedInvalid);
    public void RecordChallengeRejectedPolicy() => Interlocked.Increment(ref _challengeRejectedPolicy);
    public void RecordChallengeRejectedAuth() => Interlocked.Increment(ref _challengeRejectedAuth);
    public void RecordChallengeRejectedState() => Interlocked.Increment(ref _challengeRejectedState);
    public void RecordChallengeRejectedExpired() => Interlocked.Increment(ref _challengeRejectedExpired);
    public void RecordChallengeRejectedRateLimit() => Interlocked.Increment(ref _challengeRejectedRateLimit);
    public void RecordChallengeUdpSendFailed() => Interlocked.Increment(ref _challengeUdpSendFailed);

    public void RecordProveAccepted() => Interlocked.Increment(ref _proveAccepted);
    public void RecordProveRejectedInvalid() => Interlocked.Increment(ref _proveRejectedInvalid);
    public void RecordProveRejectedPolicy() => Interlocked.Increment(ref _proveRejectedPolicy);
    public void RecordProveRejectedAuth() => Interlocked.Increment(ref _proveRejectedAuth);
    public void RecordProveRejectedState() => Interlocked.Increment(ref _proveRejectedState);
    public void RecordProveRejectedExpired() => Interlocked.Increment(ref _proveRejectedExpired);
    public void RecordProveRejectedQuota() => Interlocked.Increment(ref _proveRejectedQuota);
    public void RecordProveRejectedRateLimit() => Interlocked.Increment(ref _proveRejectedRateLimit);

    public void RecordListServed() => Interlocked.Increment(ref _listServed);
    public void RecordListRejectedInvalid() => Interlocked.Increment(ref _listRejectedInvalid);
    public void RecordListRejectedPolicy() => Interlocked.Increment(ref _listRejectedPolicy);
    public void RecordListRejectedRateLimit() => Interlocked.Increment(ref _listRejectedRateLimit);

    public void AddLeasesExpired(long count)
    {
        if (count > 0)
        {
            Interlocked.Add(ref _leasesExpired, count);
        }
    }

    public void AddPendingExpired(long count)
    {
        if (count > 0)
        {
            Interlocked.Add(ref _pendingExpired, count);
        }
    }
}

public enum StoreOutcome
{
    Ok,
    NotFound,
    Expired,
    WrongPeer,
    InvalidSecret,
    InvalidProof,
    InvalidState,
    StaleGeneration,
    QuotaExceeded,
}

public readonly record struct BeginResult(
    StoreOutcome Outcome,
    string? TransactionId,
    string? Secret,
    int RetryAfterSeconds);

public readonly record struct ChallengeResult(
    StoreOutcome Outcome,
    IPEndPoint? TargetEndPoint,
    byte[]? ProofDatagram);

public readonly record struct ProveResult(
    StoreOutcome Outcome,
    int RetryAfterSeconds);

/// <summary>
/// Bounded per-second rate limiter using monotonic TimeProvider timestamps.
/// </summary>
public sealed class BoundedRateLimiter
{
    private const int MaxTrackedIps = 4_096;
    private static readonly TimeSpan WindowDuration = TimeSpan.FromSeconds(1);

    private readonly Lock _gate = new();
    private readonly TimeProvider _timeProvider;
    private readonly int _perIpPerSecond;
    private readonly int _globalPerSecond;
    private readonly Dictionary<uint, IpBucket> _ipBuckets = new();

    private long _globalWindowStart;
    private int _globalCount;

    public BoundedRateLimiter(TimeProvider timeProvider, int perIpPerSecond, int globalPerSecond)
    {
        _timeProvider = timeProvider;
        _perIpPerSecond = perIpPerSecond;
        _globalPerSecond = globalPerSecond;
        _globalWindowStart = timeProvider.GetTimestamp();
    }

    public bool TryAcquire(IPAddress peerIpv4, out int retryAfterSeconds)
    {
        uint ipKey = EndpointPolicy.ToUint32BigEndian(peerIpv4);
        lock (_gate)
        {
            long now = _timeProvider.GetTimestamp();
            if (_timeProvider.GetElapsedTime(_globalWindowStart, now) >= WindowDuration)
            {
                _globalWindowStart = now;
                _globalCount = 0;
            }

            if (_globalCount >= _globalPerSecond)
            {
                retryAfterSeconds = 1;
                return false;
            }

            if (!_ipBuckets.TryGetValue(ipKey, out IpBucket bucket))
            {
                if (_ipBuckets.Count >= MaxTrackedIps)
                {
                    SweepExpiredLocked(now);
                    if (_ipBuckets.Count >= MaxTrackedIps)
                    {
                        retryAfterSeconds = 1;
                        return false;
                    }
                }

                bucket = new IpBucket(now, 0);
            }
            else if (_timeProvider.GetElapsedTime(bucket.WindowStart, now) >= WindowDuration)
            {
                bucket = new IpBucket(now, 0);
            }

            if (bucket.Count >= _perIpPerSecond)
            {
                retryAfterSeconds = 1;
                return false;
            }

            _ipBuckets[ipKey] = new IpBucket(bucket.WindowStart, bucket.Count + 1);
            _globalCount++;
            retryAfterSeconds = 0;
            return true;
        }
    }

    private void SweepExpiredLocked(long now)
    {
        List<uint>? expiredKeys = null;
        foreach (var pair in _ipBuckets)
        {
            if (_timeProvider.GetElapsedTime(pair.Value.WindowStart, now) >= WindowDuration)
            {
                expiredKeys ??= new List<uint>();
                expiredKeys.Add(pair.Key);
            }
        }

        if (expiredKeys is null)
        {
            return;
        }

        foreach (uint key in expiredKeys)
        {
            _ipBuckets.Remove(key);
        }
    }

    private readonly record struct IpBucket(long WindowStart, int Count);
}

/// <summary>
/// In-memory store for pending challenge transactions and verified server leases.
/// </summary>
public sealed class LeaseStore
{
    public const int MaxTotalLeases = 1_024;
    public const int MaxTotalPending = 256;
    public const int MaxLeasesPerIp = 16;
    public const int MaxPendingPerIp = 8;

    public const int MaxPageRows = 64;
    public const int MaxPageBytes = 256 * 1024;

    public const int ReadPerIpPerSecond = 16;
    public const int ReadGlobalPerSecond = 256;
    public const int ProofPerIpPerSecond = 32;
    public const int ProofGlobalPerSecond = 512;

    public const int TransactionIdBytes = 16;
    public const int SecretBytesLength = 32;
    public const int NonceBytesLength = 16;
    public const int UdpProofDatagramLength = 38;

    public const int MaxLeaseRemainingMs = 90_000;

    public static readonly TimeSpan TransactionLifetime = TimeSpan.FromSeconds(10);
    public static readonly TimeSpan LeaseLifetime = TimeSpan.FromSeconds(90);

    private static ReadOnlySpan<byte> UdpMagicHeader => "MW3D"u8;
    private const byte UdpProtocolVersion = 1;
    private const byte UdpChallengeMessageType = 1;

    private readonly Lock _gate = new();
    private readonly TimeProvider _timeProvider;
    private readonly Dictionary<string, PendingTransaction> _pendingById =
        new(StringComparer.Ordinal);
    private readonly Dictionary<EndpointKey, LiveLease> _leasesByEndpoint = new();
    private readonly Dictionary<uint, int> _pendingCountByIp = new();
    private readonly Dictionary<uint, int> _leaseCountByIp = new();
    private long _nextGeneration;

    public LeaseStore(TimeProvider timeProvider)
    {
        _timeProvider = timeProvider;
        Metrics = new DirectoryMetrics();
        ReadLimiter = new BoundedRateLimiter(timeProvider, ReadPerIpPerSecond, ReadGlobalPerSecond);
        ProofLimiter = new BoundedRateLimiter(
            timeProvider,
            ProofPerIpPerSecond,
            ProofGlobalPerSecond);
    }

    public DirectoryMetrics Metrics { get; }
    public BoundedRateLimiter ReadLimiter { get; }
    public BoundedRateLimiter ProofLimiter { get; }

    public BeginResult BeginTransaction(IPAddress peerIpv4, ServerListingDraft draft)
    {
        uint ipKey = EndpointPolicy.ToUint32BigEndian(peerIpv4);
        var endpoint = new EndpointKey(ipKey, draft.Port);
        lock (_gate)
        {
            long now = _timeProvider.GetTimestamp();
            SweepExpiredLocked(now);

            int pendingForIp = _pendingCountByIp.GetValueOrDefault(ipKey);
            if (_pendingById.Count >= MaxTotalPending || pendingForIp >= MaxPendingPerIp)
            {
                return new BeginResult(StoreOutcome.QuotaExceeded, null, null, RetryAfterSeconds: 2);
            }

            bool isRenewal = _leasesByEndpoint.ContainsKey(endpoint);
            int leasesForIp = _leaseCountByIp.GetValueOrDefault(ipKey);
            if (!isRenewal
                && (_leasesByEndpoint.Count >= MaxTotalLeases || leasesForIp >= MaxLeasesPerIp))
            {
                return new BeginResult(StoreOutcome.QuotaExceeded, null, null, RetryAfterSeconds: 5);
            }

            byte[] idBytes = RandomNumberGenerator.GetBytes(TransactionIdBytes);
            string idHex = Convert.ToHexStringLower(idBytes);
            byte[] secretBytes = RandomNumberGenerator.GetBytes(SecretBytesLength);
            string secretHex = Convert.ToHexStringLower(secretBytes);

            long generation = ++_nextGeneration;
            var transaction = new PendingTransaction(
                idHex,
                idBytes,
                secretBytes,
                endpoint,
                draft,
                generation,
                now);

            _pendingById.Add(idHex, transaction);
            _pendingCountByIp[ipKey] = pendingForIp + 1;

            return new BeginResult(StoreOutcome.Ok, idHex, secretHex, RetryAfterSeconds: 0);
        }
    }

    public ChallengeResult PrepareChallenge(
        IPAddress peerIpv4,
        string transactionId,
        ReadOnlySpan<byte> secretBytes)
    {
        uint ipKey = EndpointPolicy.ToUint32BigEndian(peerIpv4);
        lock (_gate)
        {
            long now = _timeProvider.GetTimestamp();
            if (!_pendingById.TryGetValue(transactionId, out PendingTransaction? tx))
            {
                SweepExpiredLocked(now);
                return new ChallengeResult(StoreOutcome.NotFound, null, null);
            }

            if (_timeProvider.GetElapsedTime(tx.CreatedTimestamp, now) >= TransactionLifetime)
            {
                RemovePendingLocked(tx);
                Metrics.AddPendingExpired(1);
                SweepExpiredLocked(now);
                return new ChallengeResult(StoreOutcome.Expired, null, null);
            }

            SweepExpiredLocked(now);

            if (tx.Endpoint.IpBigEndian != ipKey)
            {
                return new ChallengeResult(StoreOutcome.WrongPeer, null, null);
            }

            if (!CryptographicOperations.FixedTimeEquals(secretBytes, tx.SecretBytes))
            {
                return new ChallengeResult(StoreOutcome.InvalidSecret, null, null);
            }

            if (tx.State != PendingState.Begun)
            {
                return new ChallengeResult(StoreOutcome.InvalidState, null, null);
            }

            if (_leasesByEndpoint.TryGetValue(tx.Endpoint, out LiveLease? live)
                && live.Generation > tx.Generation)
            {
                RemovePendingLocked(tx);
                return new ChallengeResult(StoreOutcome.StaleGeneration, null, null);
            }

            byte[] nonceBytes = RandomNumberGenerator.GetBytes(NonceBytesLength);
            tx.MarkChallenged(nonceBytes);

            byte[] datagram = BuildUdpProofDatagram(tx.IdBytes, nonceBytes);
            var target = new IPEndPoint(peerIpv4, tx.Endpoint.Port);
            return new ChallengeResult(StoreOutcome.Ok, target, datagram);
        }
    }

    public ProveResult CompleteProof(
        IPAddress peerIpv4,
        string transactionId,
        ReadOnlySpan<byte> secretBytes,
        ReadOnlySpan<byte> nonceBytes)
    {
        uint ipKey = EndpointPolicy.ToUint32BigEndian(peerIpv4);
        lock (_gate)
        {
            long now = _timeProvider.GetTimestamp();
            if (!_pendingById.TryGetValue(transactionId, out PendingTransaction? tx))
            {
                SweepExpiredLocked(now);
                return new ProveResult(StoreOutcome.NotFound, RetryAfterSeconds: 0);
            }

            if (_timeProvider.GetElapsedTime(tx.CreatedTimestamp, now) >= TransactionLifetime)
            {
                RemovePendingLocked(tx);
                Metrics.AddPendingExpired(1);
                SweepExpiredLocked(now);
                return new ProveResult(StoreOutcome.Expired, RetryAfterSeconds: 0);
            }

            SweepExpiredLocked(now);

            if (tx.Endpoint.IpBigEndian != ipKey)
            {
                return new ProveResult(StoreOutcome.WrongPeer, RetryAfterSeconds: 0);
            }

            if (tx.State != PendingState.Challenged || tx.NonceBytes is null)
            {
                return new ProveResult(StoreOutcome.InvalidState, RetryAfterSeconds: 0);
            }

            bool secretMatches = CryptographicOperations.FixedTimeEquals(
                secretBytes,
                tx.SecretBytes);
            bool nonceMatches = CryptographicOperations.FixedTimeEquals(nonceBytes, tx.NonceBytes);
            if (!(secretMatches && nonceMatches))
            {
                // Consume the failed transaction to prevent retries without disturbing any live lease.
                RemovePendingLocked(tx);
                return new ProveResult(StoreOutcome.InvalidProof, RetryAfterSeconds: 0);
            }

            bool hasExistingLease = _leasesByEndpoint.TryGetValue(
                tx.Endpoint,
                out LiveLease? existingLease);
            if (hasExistingLease && existingLease!.Generation > tx.Generation)
            {
                RemovePendingLocked(tx);
                return new ProveResult(StoreOutcome.StaleGeneration, RetryAfterSeconds: 0);
            }

            if (!hasExistingLease)
            {
                int leasesForIp = _leaseCountByIp.GetValueOrDefault(ipKey);
                if (_leasesByEndpoint.Count >= MaxTotalLeases || leasesForIp >= MaxLeasesPerIp)
                {
                    RemovePendingLocked(tx);
                    return new ProveResult(StoreOutcome.QuotaExceeded, RetryAfterSeconds: 5);
                }

                _leaseCountByIp[ipKey] = leasesForIp + 1;
            }

            // Atomically consume the transaction, replace the endpoint lease, and invalidate older pending generations.
            RemovePendingLocked(tx);
            _leasesByEndpoint[tx.Endpoint] = new LiveLease(
                tx.Endpoint,
                tx.Draft,
                tx.Generation,
                now);
            InvalidateOlderPendingLocked(tx.Endpoint, tx.Generation);

            return new ProveResult(StoreOutcome.Ok, RetryAfterSeconds: 0);
        }
    }

    public List<ServerLeaseView> ListServers(EndpointKey? exclusiveCursor, int maxRows)
    {
        int clampedLimit = Math.Clamp(maxRows, 1, MaxPageRows);
        lock (_gate)
        {
            long now = _timeProvider.GetTimestamp();
            SweepExpiredLocked(now);

            var matching = new List<LiveLease>(_leasesByEndpoint.Count);
            foreach (LiveLease lease in _leasesByEndpoint.Values)
            {
                if (exclusiveCursor.HasValue && lease.Endpoint.CompareTo(exclusiveCursor.Value) <= 0)
                {
                    continue;
                }

                matching.Add(lease);
            }

            matching.Sort(static (left, right) => left.Endpoint.CompareTo(right.Endpoint));

            // Return up to clampedLimit + 1 rows so the JSON writer knows whether a next cursor exists.
            int takeCount = Math.Min(matching.Count, clampedLimit + 1);
            var views = new List<ServerLeaseView>(takeCount);
            for (int i = 0; i < takeCount; i++)
            {
                LiveLease lease = matching[i];
                TimeSpan elapsed = _timeProvider.GetElapsedTime(lease.VerifiedTimestamp, now);
                TimeSpan remaining = LeaseLifetime - elapsed;
                long wholeMs = remaining.Ticks <= 0
                    ? 0
                    : remaining.Ticks / TimeSpan.TicksPerMillisecond;
                int remainingMs = (int)Math.Clamp(wholeMs, 0, MaxLeaseRemainingMs);
                views.Add(new ServerLeaseView(
                    lease.Endpoint,
                    lease.Endpoint.ToIpAddress().ToString(),
                    lease.Endpoint.Port,
                    remainingMs,
                    lease.Draft));
            }

            return views;
        }
    }

    public void SweepExpired()
    {
        lock (_gate)
        {
            long now = _timeProvider.GetTimestamp();
            SweepExpiredLocked(now);
        }
    }

    public (int LiveLeases, int PendingTransactions) GetCounts()
    {
        lock (_gate)
        {
            long now = _timeProvider.GetTimestamp();
            SweepExpiredLocked(now);
            return (_leasesByEndpoint.Count, _pendingById.Count);
        }
    }

    /// <summary>
    /// Serializes a sorted page of servers into UTF-8 JSON bounded by both row count and 256 KiB.
    /// </summary>
    public static byte[] SerializeBoundedPageJson(
        IReadOnlyList<ServerLeaseView> candidates,
        int maxRows,
        int maxBytes = MaxPageBytes)
    {
        // Reserve room for closing array bracket and optional next_cursor footer.
        const int FooterReserveBytes = 48;
        int rowBudget = Math.Min(maxRows, MaxPageRows);

        var buffer = new ArrayBufferWriter<byte>();
        using var writer = new Utf8JsonWriter(buffer);

        writer.WriteStartObject();
        writer.WriteStartArray("servers");
        writer.Flush();

        int writtenRows = 0;
        EndpointKey? lastIncludedEndpoint = null;
        var rowScratch = new ArrayBufferWriter<byte>(512);

        for (int i = 0; i < candidates.Count && writtenRows < rowBudget; i++)
        {
            ServerLeaseView item = candidates[i];
            rowScratch.Clear();
            using (var itemWriter = new Utf8JsonWriter(rowScratch))
            {
                WriteServerObject(itemWriter, item);
            }

            int projectedSize = buffer.WrittenCount
                + (writtenRows > 0 ? 1 : 0)
                + rowScratch.WrittenCount
                + FooterReserveBytes;
            if (projectedSize > maxBytes)
            {
                break;
            }

            WriteServerObject(writer, item);
            writer.Flush();
            writtenRows++;
            lastIncludedEndpoint = item.Endpoint;
        }

        writer.WriteEndArray();

        bool hasMore = writtenRows < candidates.Count;
        if (hasMore && lastIncludedEndpoint.HasValue)
        {
            writer.WriteString("next_cursor", lastIncludedEndpoint.Value.EncodeCursor());
        }
        else
        {
            writer.WriteNull("next_cursor");
        }

        writer.WriteEndObject();
        writer.Flush();
        return buffer.WrittenSpan.ToArray();
    }

    private static void WriteServerObject(Utf8JsonWriter writer, ServerLeaseView item)
    {
        writer.WriteStartObject();
        // Confirmed directory facts.
        writer.WriteString("endpoint", item.Endpoint.ToEndpointString());
        writer.WriteString("ip", item.Ip);
        writer.WriteNumber("port", item.Port);
        writer.WriteNumber("remaining_ms", item.RemainingMs);

        // Host-advertised listing fields.
        writer.WriteString("name", item.Details.Name);
        writer.WriteString("description", item.Details.Description);
        writer.WriteString("region", item.Details.Region);
        writer.WriteString("version", item.Details.Version);
        writer.WriteNumber("protocol", item.Details.Protocol);
        writer.WriteNumber("pilots", item.Details.Pilots);
        writer.WriteNumber("capacity", item.Details.Capacity);
        writer.WriteString("capabilities", item.Details.Capabilities);

        // Optional host claims kept explicitly separate from confirmed endpoint facts.
        writer.WriteStartObject("claims");
        writer.WriteString("map", item.Details.Claims.Map);
        writer.WriteString("mode", item.Details.Claims.Mode);
        writer.WriteString("mod", item.Details.Claims.Mod);
        writer.WriteEndObject();

        writer.WriteEndObject();
    }

    /// <summary>
    /// Wire layout: ASCII "MW3D" (4) + version 1 (1) + type 1 (1) + txId (16) + nonce (16) = 38 bytes.
    /// </summary>
    public static byte[] BuildUdpProofDatagram(
        ReadOnlySpan<byte> transactionIdBytes,
        ReadOnlySpan<byte> nonceBytes)
    {
        byte[] datagram = new byte[UdpProofDatagramLength];
        UdpMagicHeader.CopyTo(datagram.AsSpan(0, 4));
        datagram[4] = UdpProtocolVersion;
        datagram[5] = UdpChallengeMessageType;
        transactionIdBytes.CopyTo(datagram.AsSpan(6, TransactionIdBytes));
        nonceBytes.CopyTo(datagram.AsSpan(22, NonceBytesLength));
        return datagram;
    }

    private void SweepExpiredLocked(long now)
    {
        List<PendingTransaction>? expiredPending = null;
        foreach (PendingTransaction tx in _pendingById.Values)
        {
            if (_timeProvider.GetElapsedTime(tx.CreatedTimestamp, now) >= TransactionLifetime)
            {
                expiredPending ??= new List<PendingTransaction>();
                expiredPending.Add(tx);
            }
        }

        if (expiredPending is not null)
        {
            foreach (PendingTransaction tx in expiredPending)
            {
                RemovePendingLocked(tx);
            }

            Metrics.AddPendingExpired(expiredPending.Count);
        }

        List<LiveLease>? expiredLeases = null;
        foreach (LiveLease lease in _leasesByEndpoint.Values)
        {
            if (_timeProvider.GetElapsedTime(lease.VerifiedTimestamp, now) >= LeaseLifetime)
            {
                expiredLeases ??= new List<LiveLease>();
                expiredLeases.Add(lease);
            }
        }

        if (expiredLeases is not null)
        {
            foreach (LiveLease lease in expiredLeases)
            {
                RemoveLeaseLocked(lease);
            }

            Metrics.AddLeasesExpired(expiredLeases.Count);
        }
    }

    private void InvalidateOlderPendingLocked(EndpointKey endpoint, long winningGeneration)
    {
        List<PendingTransaction>? stale = null;
        foreach (PendingTransaction tx in _pendingById.Values)
        {
            if (tx.Endpoint == endpoint && tx.Generation < winningGeneration)
            {
                stale ??= new List<PendingTransaction>();
                stale.Add(tx);
            }
        }

        if (stale is null)
        {
            return;
        }

        foreach (PendingTransaction tx in stale)
        {
            RemovePendingLocked(tx);
        }
    }

    private void RemovePendingLocked(PendingTransaction tx)
    {
        if (!_pendingById.Remove(tx.IdHex))
        {
            return;
        }

        uint ipKey = tx.Endpoint.IpBigEndian;
        if (_pendingCountByIp.TryGetValue(ipKey, out int count))
        {
            if (count <= 1)
            {
                _pendingCountByIp.Remove(ipKey);
            }
            else
            {
                _pendingCountByIp[ipKey] = count - 1;
            }
        }

        tx.ZeroSecrets();
    }

    private void RemoveLeaseLocked(LiveLease lease)
    {
        if (!_leasesByEndpoint.Remove(lease.Endpoint))
        {
            return;
        }

        uint ipKey = lease.Endpoint.IpBigEndian;
        if (_leaseCountByIp.TryGetValue(ipKey, out int count))
        {
            if (count <= 1)
            {
                _leaseCountByIp.Remove(ipKey);
            }
            else
            {
                _leaseCountByIp[ipKey] = count - 1;
            }
        }
    }

    private enum PendingState
    {
        Begun,
        Challenged,
    }

    private sealed class PendingTransaction
    {
        public PendingTransaction(
            string idHex,
            byte[] idBytes,
            byte[] secretBytes,
            EndpointKey endpoint,
            ServerListingDraft draft,
            long generation,
            long createdTimestamp)
        {
            IdHex = idHex;
            IdBytes = idBytes;
            SecretBytes = secretBytes;
            Endpoint = endpoint;
            Draft = draft;
            Generation = generation;
            CreatedTimestamp = createdTimestamp;
            State = PendingState.Begun;
        }

        public string IdHex { get; }
        public byte[] IdBytes { get; }
        public byte[] SecretBytes { get; }
        public byte[]? NonceBytes { get; private set; }
        public EndpointKey Endpoint { get; }
        public ServerListingDraft Draft { get; }
        public long Generation { get; }
        public long CreatedTimestamp { get; }
        public PendingState State { get; private set; }

        public void MarkChallenged(byte[] nonceBytes)
        {
            NonceBytes = nonceBytes;
            State = PendingState.Challenged;
        }

        public void ZeroSecrets()
        {
            CryptographicOperations.ZeroMemory(SecretBytes);
            if (NonceBytes is not null)
            {
                CryptographicOperations.ZeroMemory(NonceBytes);
            }
        }
    }

    private sealed record LiveLease(
        EndpointKey Endpoint,
        ServerListingDraft Draft,
        long Generation,
        long VerifiedTimestamp);
}
