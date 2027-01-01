using System.Diagnostics.CodeAnalysis;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Hosting.Server;
using Microsoft.AspNetCore.Hosting.Server.Features;
using Microsoft.AspNetCore.Http;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Logging;

namespace Mw3Directory.Server;

public sealed record DirectoryHostOptions(
    IPAddress BindAddress,
    X509Certificate2 ServerCertificate,
    EndpointPolicy EndpointPolicy,
    TimeProvider TimeProvider,
    int HttpsPort = DirectoryServerInstance.DefaultHttpsPort,
    int UdpPort = DirectoryServerInstance.DefaultUdpPort,
    TimeSpan? SweepInterval = null);

/// <summary>
/// Hosts one in-memory MW3 directory instance over HTTPS and a co-located UDP challenge socket.
/// </summary>
public sealed class DirectoryServerInstance : IAsyncDisposable
{
    public const int DefaultHttpsPort = 7443;
    public const int DefaultUdpPort = 27931;
    public const int MaxRequestBodyBytes = 4096;

    public const int MaxNameBytes = 64;
    public const int MaxDescriptionBytes = 256;
    public const int MaxRegionBytes = 32;
    public const int MaxVersionBytes = 32;
    public const int MaxCapabilitiesBytes = 128;
    public const int MaxMapBytes = 64;
    public const int MaxModeBytes = 32;
    public const int MaxModBytes = 64;

    private static readonly HashSet<string> BeginAllowedKeys = new(StringComparer.Ordinal)
    {
        "port",
        "name",
        "description",
        "region",
        "version",
        "protocol",
        "pilots",
        "capacity",
        "capabilities",
        "map",
        "mode",
        "mod",
    };

    private static readonly HashSet<string> ChallengeAllowedKeys = new(StringComparer.Ordinal)
    {
        "id",
        "secret",
    };

    private static readonly HashSet<string> ProveAllowedKeys = new(StringComparer.Ordinal)
    {
        "id",
        "secret",
        "nonce",
    };

    private static readonly HashSet<string> ListAllowedQueryKeys = new(StringComparer.Ordinal)
    {
        "cursor",
        "limit",
    };

    private readonly WebApplication _app;
    private readonly UdpClient _udpClient;
    private readonly CancellationTokenSource _sweepCts;
    private readonly Task _sweepTask;

    private DirectoryServerInstance(
        WebApplication app,
        LeaseStore store,
        UdpClient udpClient,
        IPAddress bindAddress,
        int boundHttpsPort,
        int boundUdpPort,
        CancellationTokenSource sweepCts,
        Task sweepTask)
    {
        _app = app;
        Store = store;
        _udpClient = udpClient;
        BindAddress = bindAddress;
        BoundHttpsPort = boundHttpsPort;
        BoundUdpPort = boundUdpPort;
        _sweepCts = sweepCts;
        _sweepTask = sweepTask;
        BaseAddress = new Uri($"https://{bindAddress}:{boundHttpsPort}");
    }

    public LeaseStore Store { get; }
    public IPAddress BindAddress { get; }
    public int BoundHttpsPort { get; }
    public int BoundUdpPort { get; }
    public Uri BaseAddress { get; }

    public static async Task<DirectoryServerInstance> StartAsync(
        DirectoryHostOptions options,
        CancellationToken cancellationToken = default)
    {
        if (!EndpointPolicy.TryNormalizeIpv4(options.BindAddress, out IPAddress bindIpv4))
        {
            throw new ArgumentException(
                "BindAddress must be an IPv4 address.",
                nameof(options));
        }

        var store = new LeaseStore(options.TimeProvider);
        var udpClient = new UdpClient(new IPEndPoint(bindIpv4, options.UdpPort));
        int boundUdpPort = ((IPEndPoint)udpClient.Client.LocalEndPoint!).Port;

        // Only the explicit listener and socket peer are trusted, even on a proxy-configured host.
        WebApplicationBuilder builder = WebApplication.CreateEmptyBuilder(new WebApplicationOptions());
        builder.WebHost.UseKestrel();
        builder.Services.AddRouting();
        builder.Logging.ClearProviders();

        builder.WebHost.ConfigureKestrel(kestrel =>
        {
            kestrel.AddServerHeader = false;
            // Allow our handler to read one extra byte and emit a deterministic 413 response.
            kestrel.Limits.MaxRequestBodySize = MaxRequestBodyBytes + 1024;
            kestrel.Listen(bindIpv4, options.HttpsPort, listen =>
            {
                listen.UseHttps(options.ServerCertificate);
            });
        });

        WebApplication app = builder.Build();
        MapDirectoryRoutes(app, store, options.EndpointPolicy, udpClient);

        try
        {
            await app.StartAsync(cancellationToken);
        }
        catch
        {
            udpClient.Dispose();
            await app.DisposeAsync();
            throw;
        }

        IServer server = app.Services.GetRequiredService<IServer>();
        IServerAddressesFeature? addresses = server.Features.Get<IServerAddressesFeature>();
        int boundHttpsPort = options.HttpsPort;
        if (addresses is not null)
        {
            foreach (string rawAddress in addresses.Addresses)
            {
                if (Uri.TryCreate(rawAddress, UriKind.Absolute, out Uri? uri))
                {
                    boundHttpsPort = uri.Port;
                    break;
                }
            }
        }

        var sweepCts = new CancellationTokenSource();
        TimeSpan sweepInterval = options.SweepInterval ?? TimeSpan.FromSeconds(15);
        Task sweepTask = RunPeriodicSweepAsync(store, sweepInterval, sweepCts.Token);

        return new DirectoryServerInstance(
            app,
            store,
            udpClient,
            bindIpv4,
            boundHttpsPort,
            boundUdpPort,
            sweepCts,
            sweepTask);
    }

    public async ValueTask DisposeAsync()
    {
        await _sweepCts.CancelAsync();
        try
        {
            await _sweepTask;
        }
        catch (OperationCanceledException)
        {
        }

        _sweepCts.Dispose();
        _udpClient.Dispose();
        await _app.StopAsync();
        await _app.DisposeAsync();
    }

    private static async Task RunPeriodicSweepAsync(
        LeaseStore store,
        TimeSpan interval,
        CancellationToken cancellationToken)
    {
        using var timer = new PeriodicTimer(interval);
        while (await timer.WaitForNextTickAsync(cancellationToken))
        {
            store.SweepExpired();
        }
    }

    private static void MapDirectoryRoutes(
        WebApplication app,
        LeaseStore store,
        EndpointPolicy policy,
        UdpClient udpClient)
    {
        app.Use(async (context, next) =>
        {
            ApplySecurityHeaders(context.Response);
            await next();
        });

        app.MapPost("/v1/begin", context => HandleBeginAsync(context, store, policy));
        app.MapPost(
            "/v1/challenge",
            context => HandleChallengeAsync(context, store, policy, udpClient));
        app.MapPost("/v1/prove", context => HandleProveAsync(context, store, policy));
        app.MapGet("/v1/servers", context => HandleListServersAsync(context, store, policy));
    }

    private static void ApplySecurityHeaders(HttpResponse response)
    {
        response.Headers["Cache-Control"] = "no-store";
        response.Headers["Pragma"] = "no-cache";
        response.Headers["X-Content-Type-Options"] = "nosniff";
        response.Headers["Referrer-Policy"] = "no-referrer";
    }

    private static bool TryValidateRequestPolicy(
        HttpContext context,
        EndpointPolicy policy,
        bool isWrite,
        out IPAddress peerIpv4,
        out int failureStatus)
    {
        peerIpv4 = IPAddress.None;

        if (EndpointPolicy.HasForbiddenForwardingHeaders(context.Request.Headers))
        {
            failureStatus = StatusCodes.Status400BadRequest;
            return false;
        }

        if (isWrite && EndpointPolicy.IsCrossOriginWrite(context.Request))
        {
            failureStatus = StatusCodes.Status403Forbidden;
            return false;
        }

        if (!EndpointPolicy.TryNormalizeIpv4(context.Connection.RemoteIpAddress, out peerIpv4)
            || !policy.IsAllowedPeer(peerIpv4))
        {
            failureStatus = StatusCodes.Status403Forbidden;
            return false;
        }

        failureStatus = StatusCodes.Status200OK;
        return true;
    }

    private readonly record struct ValidatedPostRequest(
        bool IsValid,
        IPAddress PeerIpv4,
        Dictionary<string, string> Fields);

    private static async Task<ValidatedPostRequest> ValidatePostFormAsync(
        HttpContext context,
        LeaseStore store,
        EndpointPolicy policy,
        IReadOnlySet<string> allowedKeys,
        Action recordPolicyRejected,
        Action recordRateLimited,
        Action recordInvalid)
    {
        if (!TryValidateRequestPolicy(
            context,
            policy,
            isWrite: true,
            out IPAddress peerIpv4,
            out int policyStatus))
        {
            recordPolicyRejected();
            context.Response.StatusCode = policyStatus;
            return default;
        }

        if (!store.ProofLimiter.TryAcquire(peerIpv4, out int rateRetryAfter))
        {
            recordRateLimited();
            WriteTooManyRequests(context.Response, rateRetryAfter);
            return default;
        }

        if (context.Request.QueryString.HasValue)
        {
            recordInvalid();
            context.Response.StatusCode = StatusCodes.Status400BadRequest;
            return default;
        }

        if (!IsFormUrlEncodedContentType(context.Request.ContentType))
        {
            recordInvalid();
            context.Response.StatusCode = StatusCodes.Status415UnsupportedMediaType;
            return default;
        }

        (BodyReadStatus bodyStatus, byte[] bodyBytes) =
            await ReadBoundedBodyAsync(context.Request, context.RequestAborted);
        if (bodyStatus == BodyReadStatus.TooLarge)
        {
            recordInvalid();
            context.Response.StatusCode = StatusCodes.Status413PayloadTooLarge;
            return default;
        }

        if (!StrictFormParser.TryParse(bodyBytes, allowedKeys, out Dictionary<string, string> fields))
        {
            recordInvalid();
            context.Response.StatusCode = StatusCodes.Status400BadRequest;
            return default;
        }

        return new ValidatedPostRequest(true, peerIpv4, fields);
    }

    private static async Task HandleBeginAsync(
        HttpContext context,
        LeaseStore store,
        EndpointPolicy policy)
    {
        ValidatedPostRequest validated = await ValidatePostFormAsync(
            context,
            store,
            policy,
            BeginAllowedKeys,
            store.Metrics.RecordBeginRejectedPolicy,
            store.Metrics.RecordBeginRejectedRateLimit,
            store.Metrics.RecordBeginRejectedInvalid);
        if (!validated.IsValid)
        {
            return;
        }

        if (!TryBuildListingDraft(validated.Fields, validated.PeerIpv4, policy, out ServerListingDraft? draft))
        {
            store.Metrics.RecordBeginRejectedInvalid();
            context.Response.StatusCode = StatusCodes.Status400BadRequest;
            return;
        }

        BeginResult result = store.BeginTransaction(validated.PeerIpv4, draft);
        if (result.Outcome == StoreOutcome.QuotaExceeded)
        {
            store.Metrics.RecordBeginRejectedQuota();
            WriteTooManyRequests(context.Response, result.RetryAfterSeconds);
            return;
        }

        store.Metrics.RecordBeginAccepted();
        context.Response.StatusCode = StatusCodes.Status200OK;
        context.Response.ContentType = "text/plain; charset=utf-8";
        string fixedResponse = $"{result.TransactionId}:{result.Secret}";
        await context.Response.WriteAsync(fixedResponse, context.RequestAborted);
    }

    private static async Task HandleChallengeAsync(
        HttpContext context,
        LeaseStore store,
        EndpointPolicy policy,
        UdpClient udpClient)
    {
        ValidatedPostRequest validated = await ValidatePostFormAsync(
            context,
            store,
            policy,
            ChallengeAllowedKeys,
            store.Metrics.RecordChallengeRejectedPolicy,
            store.Metrics.RecordChallengeRejectedRateLimit,
            store.Metrics.RecordChallengeRejectedInvalid);
        if (!validated.IsValid)
        {
            return;
        }

        if (!validated.Fields.TryGetValue("id", out string? idHex)
            || !validated.Fields.TryGetValue("secret", out string? secretHex)
            || !StrictFormParser.TryDecodeLowerHex(
                idHex,
                LeaseStore.TransactionIdBytes,
                out _)
            || !StrictFormParser.TryDecodeLowerHex(
                secretHex,
                LeaseStore.SecretBytesLength,
                out byte[] secretBytes))
        {
            store.Metrics.RecordChallengeRejectedInvalid();
            context.Response.StatusCode = StatusCodes.Status400BadRequest;
            return;
        }

        ChallengeResult result;
        try
        {
            result = store.PrepareChallenge(validated.PeerIpv4, idHex, secretBytes);
        }
        finally
        {
            CryptographicOperations.ZeroMemory(secretBytes);
        }

        switch (result.Outcome)
        {
            case StoreOutcome.Ok:
                break;
            case StoreOutcome.NotFound:
                store.Metrics.RecordChallengeRejectedState();
                context.Response.StatusCode = StatusCodes.Status404NotFound;
                return;
            case StoreOutcome.Expired:
                store.Metrics.RecordChallengeRejectedExpired();
                context.Response.StatusCode = StatusCodes.Status410Gone;
                return;
            case StoreOutcome.WrongPeer:
            case StoreOutcome.InvalidSecret:
                store.Metrics.RecordChallengeRejectedAuth();
                context.Response.StatusCode = StatusCodes.Status403Forbidden;
                return;
            case StoreOutcome.InvalidState:
            case StoreOutcome.StaleGeneration:
                store.Metrics.RecordChallengeRejectedState();
                context.Response.StatusCode = StatusCodes.Status409Conflict;
                return;
            default:
                context.Response.StatusCode = StatusCodes.Status400BadRequest;
                return;
        }

        try
        {
            await udpClient.SendAsync(
                result.ProofDatagram!,
                result.TargetEndPoint!,
                context.RequestAborted);
        }
        catch (SocketException)
        {
            store.Metrics.RecordChallengeUdpSendFailed();
            context.Response.StatusCode = StatusCodes.Status502BadGateway;
            return;
        }

        store.Metrics.RecordChallengeAccepted();
        // Never return the UDP nonce over HTTPS.
        context.Response.StatusCode = StatusCodes.Status204NoContent;
    }

    private static async Task HandleProveAsync(
        HttpContext context,
        LeaseStore store,
        EndpointPolicy policy)
    {
        ValidatedPostRequest validated = await ValidatePostFormAsync(
            context,
            store,
            policy,
            ProveAllowedKeys,
            store.Metrics.RecordProveRejectedPolicy,
            store.Metrics.RecordProveRejectedRateLimit,
            store.Metrics.RecordProveRejectedInvalid);
        if (!validated.IsValid)
        {
            return;
        }

        if (!validated.Fields.TryGetValue("id", out string? idHex)
            || !validated.Fields.TryGetValue("secret", out string? secretHex)
            || !validated.Fields.TryGetValue("nonce", out string? nonceHex)
            || !StrictFormParser.TryDecodeLowerHex(
                idHex,
                LeaseStore.TransactionIdBytes,
                out _)
            || !StrictFormParser.TryDecodeLowerHex(
                secretHex,
                LeaseStore.SecretBytesLength,
                out byte[] secretBytes)
            || !StrictFormParser.TryDecodeLowerHex(
                nonceHex,
                LeaseStore.NonceBytesLength,
                out byte[] nonceBytes))
        {
            store.Metrics.RecordProveRejectedInvalid();
            context.Response.StatusCode = StatusCodes.Status400BadRequest;
            return;
        }

        ProveResult result;
        try
        {
            result = store.CompleteProof(validated.PeerIpv4, idHex, secretBytes, nonceBytes);
        }
        finally
        {
            CryptographicOperations.ZeroMemory(secretBytes);
            CryptographicOperations.ZeroMemory(nonceBytes);
        }

        switch (result.Outcome)
        {
            case StoreOutcome.Ok:
                store.Metrics.RecordProveAccepted();
                context.Response.StatusCode = StatusCodes.Status204NoContent;
                return;
            case StoreOutcome.NotFound:
                store.Metrics.RecordProveRejectedState();
                context.Response.StatusCode = StatusCodes.Status404NotFound;
                return;
            case StoreOutcome.Expired:
                store.Metrics.RecordProveRejectedExpired();
                context.Response.StatusCode = StatusCodes.Status410Gone;
                return;
            case StoreOutcome.WrongPeer:
            case StoreOutcome.InvalidProof:
                store.Metrics.RecordProveRejectedAuth();
                context.Response.StatusCode = StatusCodes.Status403Forbidden;
                return;
            case StoreOutcome.InvalidState:
            case StoreOutcome.StaleGeneration:
                store.Metrics.RecordProveRejectedState();
                context.Response.StatusCode = StatusCodes.Status409Conflict;
                return;
            case StoreOutcome.QuotaExceeded:
                store.Metrics.RecordProveRejectedQuota();
                WriteTooManyRequests(context.Response, result.RetryAfterSeconds);
                return;
            default:
                context.Response.StatusCode = StatusCodes.Status400BadRequest;
                return;
        }
    }

    private static async Task HandleListServersAsync(
        HttpContext context,
        LeaseStore store,
        EndpointPolicy policy)
    {
        if (!TryValidateRequestPolicy(
            context,
            policy,
            isWrite: false,
            out IPAddress peerIpv4,
            out int policyStatus))
        {
            store.Metrics.RecordListRejectedPolicy();
            context.Response.StatusCode = policyStatus;
            return;
        }

        if (!store.ReadLimiter.TryAcquire(peerIpv4, out int rateRetryAfter))
        {
            store.Metrics.RecordListRejectedRateLimit();
            WriteTooManyRequests(context.Response, rateRetryAfter);
            return;
        }

        EndpointKey? exclusiveCursor = null;
        int limit = LeaseStore.MaxPageRows;

        string rawQuery = context.Request.QueryString.Value ?? string.Empty;
        if (rawQuery.Length > 0)
        {
            if (rawQuery[0] != '?' || rawQuery.Length > MaxRequestBodyBytes)
            {
                store.Metrics.RecordListRejectedInvalid();
                context.Response.StatusCode = StatusCodes.Status400BadRequest;
                return;
            }

            byte[] queryBytes = Encoding.UTF8.GetBytes(rawQuery.AsSpan(1).ToString());
            if (!StrictFormParser.TryParse(
                queryBytes,
                ListAllowedQueryKeys,
                out Dictionary<string, string> queryFields))
            {
                store.Metrics.RecordListRejectedInvalid();
                context.Response.StatusCode = StatusCodes.Status400BadRequest;
                return;
            }

            if (queryFields.TryGetValue("cursor", out string? cursorValue))
            {
                if (!EndpointKey.TryDecodeCursor(cursorValue, out EndpointKey decodedCursor))
                {
                    store.Metrics.RecordListRejectedInvalid();
                    context.Response.StatusCode = StatusCodes.Status400BadRequest;
                    return;
                }

                exclusiveCursor = decodedCursor;
            }

            if (queryFields.TryGetValue("limit", out string? limitValue))
            {
                if (!StrictFormParser.TryParseCanonicalInt(
                    limitValue,
                    1,
                    LeaseStore.MaxPageRows,
                    out limit))
                {
                    store.Metrics.RecordListRejectedInvalid();
                    context.Response.StatusCode = StatusCodes.Status400BadRequest;
                    return;
                }
            }
        }

        List<ServerLeaseView> candidates = store.ListServers(exclusiveCursor, limit);
        byte[] jsonBytes = LeaseStore.SerializeBoundedPageJson(candidates, limit);

        store.Metrics.RecordListServed();
        context.Response.StatusCode = StatusCodes.Status200OK;
        context.Response.ContentType = "application/json; charset=utf-8";
        context.Response.ContentLength = jsonBytes.Length;
        await context.Response.Body.WriteAsync(jsonBytes, context.RequestAborted);
    }

    private static bool TryBuildListingDraft(
        Dictionary<string, string> fields,
        IPAddress peerIpv4,
        EndpointPolicy policy,
        [NotNullWhen(true)] out ServerListingDraft? draft)
    {
        draft = null;

        if (!fields.TryGetValue("port", out string? portRaw)
            || !StrictFormParser.TryParseCanonicalInt(
                portRaw,
                EndpointPolicy.MinGamePort,
                EndpointPolicy.MaxGamePort,
                out int port)
            || !policy.IsAllowedDestination(peerIpv4, port))
        {
            return false;
        }

        if (!fields.TryGetValue("name", out string? name)
            || !IsValidText(name, minBytes: 1, maxBytes: MaxNameBytes, requireNonWhitespace: true))
        {
            return false;
        }

        string description = fields.GetValueOrDefault("description", string.Empty);
        if (!IsValidText(description, minBytes: 0, maxBytes: MaxDescriptionBytes))
        {
            return false;
        }

        if (!fields.TryGetValue("region", out string? region)
            || !IsValidText(region, minBytes: 1, maxBytes: MaxRegionBytes, requireNonWhitespace: true))
        {
            return false;
        }

        if (!fields.TryGetValue("version", out string? version)
            || !IsValidText(version, minBytes: 1, maxBytes: MaxVersionBytes, requireNonWhitespace: true))
        {
            return false;
        }

        if (!fields.TryGetValue("protocol", out string? protocolRaw)
            || !StrictFormParser.TryParseCanonicalInt(protocolRaw, 1, 65535, out int protocol))
        {
            return false;
        }

        if (!fields.TryGetValue("pilots", out string? pilotsRaw)
            || !StrictFormParser.TryParseCanonicalInt(pilotsRaw, 0, 8, out int pilots))
        {
            return false;
        }

        if (!fields.TryGetValue("capacity", out string? capacityRaw)
            || !StrictFormParser.TryParseCanonicalInt(capacityRaw, 2, 8, out int capacity)
            || pilots > capacity)
        {
            return false;
        }

        string capabilities = fields.GetValueOrDefault("capabilities", string.Empty);
        if (!IsValidText(capabilities, minBytes: 0, maxBytes: MaxCapabilitiesBytes))
        {
            return false;
        }

        string map = fields.GetValueOrDefault("map", string.Empty);
        string mode = fields.GetValueOrDefault("mode", string.Empty);
        string mod = fields.GetValueOrDefault("mod", string.Empty);
        if (!IsValidText(map, minBytes: 0, maxBytes: MaxMapBytes)
            || !IsValidText(mode, minBytes: 0, maxBytes: MaxModeBytes)
            || !IsValidText(mod, minBytes: 0, maxBytes: MaxModBytes))
        {
            return false;
        }

        draft = new ServerListingDraft(
            checked((ushort)port),
            name,
            description,
            region,
            version,
            protocol,
            pilots,
            capacity,
            capabilities,
            new ServerClaims(map, mode, mod));
        return true;
    }

    private static bool IsValidText(
        string value,
        int minBytes,
        int maxBytes,
        bool requireNonWhitespace = false)
    {
        int byteCount = Encoding.UTF8.GetByteCount(value);
        if (byteCount < minBytes || byteCount > maxBytes)
        {
            return false;
        }

        if (requireNonWhitespace && string.IsNullOrWhiteSpace(value))
        {
            return false;
        }

        foreach (Rune rune in value.EnumerateRunes())
        {
            if (Rune.IsControl(rune))
            {
                return false;
            }
        }

        return true;
    }

    private static bool IsFormUrlEncodedContentType(string? contentType)
    {
        if (string.IsNullOrWhiteSpace(contentType))
        {
            return false;
        }

        string[] parts = contentType.Split(';');
        if (!string.Equals(
            parts[0].Trim(),
            "application/x-www-form-urlencoded",
            StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        for (int i = 1; i < parts.Length; i++)
        {
            string parameter = parts[i].Trim();
            if (parameter.Length == 0)
            {
                continue;
            }

            if (!string.Equals(parameter, "charset=utf-8", StringComparison.OrdinalIgnoreCase))
            {
                return false;
            }
        }

        return true;
    }

    private static async Task<(BodyReadStatus Status, byte[] Bytes)> ReadBoundedBodyAsync(
        HttpRequest request,
        CancellationToken cancellationToken)
    {
        if (request.ContentLength.HasValue && request.ContentLength.Value > MaxRequestBodyBytes)
        {
            return (BodyReadStatus.TooLarge, Array.Empty<byte>());
        }

        byte[] buffer = new byte[MaxRequestBodyBytes + 1];
        int totalRead = 0;
        while (totalRead < buffer.Length)
        {
            int bytesRead = await request.Body.ReadAsync(
                buffer.AsMemory(totalRead, buffer.Length - totalRead),
                cancellationToken);
            if (bytesRead == 0)
            {
                break;
            }

            totalRead += bytesRead;
            if (totalRead > MaxRequestBodyBytes)
            {
                return (BodyReadStatus.TooLarge, Array.Empty<byte>());
            }
        }

        byte[] exact = new byte[totalRead];
        Buffer.BlockCopy(buffer, 0, exact, 0, totalRead);
        return (BodyReadStatus.Ok, exact);
    }

    private static void WriteTooManyRequests(HttpResponse response, int retryAfterSeconds)
    {
        int boundedRetry = Math.Clamp(retryAfterSeconds, 1, 10);
        response.StatusCode = StatusCodes.Status429TooManyRequests;
        response.Headers["Retry-After"] = boundedRetry.ToString(CultureInfo.InvariantCulture);
    }

    private enum BodyReadStatus
    {
        Ok,
        TooLarge,
    }
}

public static class Program
{
    public static async Task<int> Main(string[] args)
    {
        // Never bind a production interface or generate insecure certificates by default.
        if (!TryParseArgs(
            args,
            out IPAddress? bindAddress,
            out int httpsPort,
            out int udpPort,
            out string? certPemPath,
            out string? keyPemPath))
        {
            Console.Error.WriteLine(
                "Usage: DirectoryServer --bind <ipv4> --cert-pem <file> --key-pem <file> "
                + "[--https-port 7443] [--udp-port 27931]");
            Console.Error.WriteLine(
                "No production interface is bound by default. For local testing, run DirectoryChecks --serve-local.");
            return 2;
        }

        using X509Certificate2 pemCert = X509Certificate2.CreateFromPemFile(
            certPemPath!,
            keyPemPath!);
        byte[] pfxBytes = pemCert.Export(X509ContentType.Pfx);
        using X509Certificate2 cert = X509CertificateLoader.LoadPkcs12(pfxBytes, password: null);
        CryptographicOperations.ZeroMemory(pfxBytes);
        var options = new DirectoryHostOptions(
            bindAddress!,
            cert,
            EndpointPolicy.CreatePublicOnly(),
            TimeProvider.System,
            HttpsPort: httpsPort,
            UdpPort: udpPort);

        using var stopCts = new CancellationTokenSource();
        Console.CancelKeyPress += (_, eventArgs) =>
        {
            eventArgs.Cancel = true;
            stopCts.Cancel();
        };

        await using DirectoryServerInstance server =
            await DirectoryServerInstance.StartAsync(options, stopCts.Token);
        Console.WriteLine(
            $"MW3 directory listening on https://{server.BindAddress}:{server.BoundHttpsPort} "
            + $"and udp://{server.BindAddress}:{server.BoundUdpPort}");

        try
        {
            await Task.Delay(Timeout.InfiniteTimeSpan, stopCts.Token);
        }
        catch (OperationCanceledException)
        {
        }

        return 0;
    }

    private static bool TryParseArgs(
        string[] args,
        out IPAddress? bindAddress,
        out int httpsPort,
        out int udpPort,
        out string? certPemPath,
        out string? keyPemPath)
    {
        bindAddress = null;
        httpsPort = DirectoryServerInstance.DefaultHttpsPort;
        udpPort = DirectoryServerInstance.DefaultUdpPort;
        certPemPath = null;
        keyPemPath = null;

        for (int i = 0; i < args.Length; i++)
        {
            if (i + 1 >= args.Length)
            {
                return false;
            }

            string flag = args[i];
            string value = args[++i];
            switch (flag)
            {
                case "--bind":
                    if (!IPAddress.TryParse(value, out IPAddress? parsedIp)
                        || !EndpointPolicy.TryNormalizeIpv4(parsedIp, out IPAddress ipv4))
                    {
                        return false;
                    }

                    bindAddress = ipv4;
                    break;
                case "--https-port":
                    if (!StrictFormParser.TryParseCanonicalInt(value, 1, 65535, out httpsPort))
                    {
                        return false;
                    }

                    break;
                case "--udp-port":
                    if (!StrictFormParser.TryParseCanonicalInt(value, 1, 65535, out udpPort))
                    {
                        return false;
                    }

                    break;
                case "--cert-pem":
                    certPemPath = value;
                    break;
                case "--key-pem":
                    keyPemPath = value;
                    break;
                default:
                    return false;
            }
        }

        return bindAddress is not null
            && !string.IsNullOrWhiteSpace(certPemPath)
            && !string.IsNullOrWhiteSpace(keyPemPath)
            && File.Exists(certPemPath)
            && File.Exists(keyPemPath);
    }
}
