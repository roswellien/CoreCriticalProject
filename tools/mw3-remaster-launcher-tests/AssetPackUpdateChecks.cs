using System.IO;
using System.IO.Compression;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using MW3RemasterLauncher.Core;

static class AssetPackUpdateChecks
{
    private static readonly JsonSerializerOptions Json = new() { PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower };

    private const string ArchiveUrl = "https://private.example.test/1.1.0.mw3pack";

    /// <summary>Serves the signed catalog and, when given, the pack archive it points to.</summary>
    private sealed class Feed(byte[] body, Func<HttpRequestMessage, HttpResponseMessage>? archive = null) : HttpMessageHandler
    {
        public int ArchiveRequests;

        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
        {
            if (request.Method == HttpMethod.Get && archive != null && request.RequestUri?.AbsoluteUri == ArchiveUrl)
            {
                ArchiveRequests++;
                return Task.FromResult(archive(request));
            }
            if (request.Method != HttpMethod.Get || request.RequestUri?.AbsoluteUri != "https://updates.example.test/assets.json")
                throw new Exception("Asset check sent an unexpected request.");
            return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(body) });
        }
    }

    public static async Task Run()
    {
        var root = Path.Combine(Path.GetTempPath(), "Asset update fixture " + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            using var key = RSA.Create(3072);
            var config = new OnlineUpdateConfiguration(1, "https://updates.example.test/assets.json", "playtest",
                "public-readonly-v1", new[] { "updates.example.test", "private.example.test" });
            var trust = new RuntimeUpdateTrust("", new() { ["fixture"] = key.ExportSubjectPublicKeyInfoPem() });
            var app = Path.Combine(root, "application");
            var runtime = Path.Combine(app, "Runtime");
            Directory.CreateDirectory(runtime);
            File.WriteAllText(Path.Combine(runtime, "runtime.json"), """{"version":"1.2.0"}""");
            var profile = Path.Combine(runtime, "profile.json");
            const string supportedProfile =
                """{"native":{"mesh_payload_versions":[2],"content_capabilities":{"prepared-mechs":[1]}}}""";
            File.WriteAllText(profile, supportedProfile);
            File.WriteAllBytes(Path.Combine(app, "update-trust.json"), JsonSerializer.SerializeToUtf8Bytes(trust, Json));
            File.WriteAllBytes(Path.Combine(app, AssetPackUpdateService.ConfigurationFile), JsonSerializer.SerializeToUtf8Bytes(config, Json));
            var manager = new PackManager(Path.Combine(root, "player"));
            var now = DateTimeOffset.UtcNow;
            const string id = "fixture.asset-models";

            string WriteArchive(string version)
            {
                var path = Path.Combine(root, $"{version}.mw3pack");
                var mesh = Encoding.UTF8.GetBytes($"authored release {version}");
                var models = Encoding.UTF8.GetBytes("""{"schema_version":2,"payload_profile":"prepared-native-v1","models":[{"environment":{"MW34_ORION_MESH":"payload/mesh.bin"}}]}""");
                var resources = new Dictionary<string, byte[]> { ["payload/mesh.bin"] = mesh, ["models/models.json"] = models };
                var metadata = JsonSerializer.SerializeToUtf8Bytes(new
                {
                    schema_version = 2, id, version, name = "Authored asset fixture",
                    native_payload = new { profile = "prepared-native-v1", registry = "models/models.json",
                        path_base = "pack-root", required_formats = new[] { "BWMESH2" } },
                    files = resources.ToDictionary(pair => pair.Key, pair => new { bytes = pair.Value.Length, sha256 = Sha(pair.Value) })
                });
                using var zip = ZipFile.Open(path, ZipArchiveMode.Create);
                void Write(string name, byte[] bytes)
                {
                    using var stream = zip.CreateEntry(name).Open();
                    stream.Write(bytes);
                }
                Write("pack.json", metadata);
                foreach (var item in resources) Write(item.Key, item.Value);
                return path;
            }

            byte[] Sign(AssetPackCatalogDocument document)
            {
                var payload = JsonSerializer.SerializeToUtf8Bytes(document, Json);
                return JsonSerializer.SerializeToUtf8Bytes(new
                {
                    key_id = "fixture",
                    payload = Convert.ToBase64String(payload),
                    signature = Convert.ToBase64String(key.SignData(payload, HashAlgorithmName.SHA256, RSASignaturePadding.Pss))
                });
            }

            var oldPath = WriteArchive("1.0.0");
            var newPath = WriteArchive("1.1.0");
            var first = manager.InstallPack(oldPath);
            var manifestPath = Path.Combine(first.DirectoryPath, "pack.json");
            var predecessor = File.ReadAllBytes(manifestPath);
            var installed = new InstalledAssetPack(id, GameCatalog.Mw3, "1.0.0", Sha(predecessor));
            var release = new AssetPackRelease(id, GameCatalog.Mw3, "1.1.0", "1.2.0",
                new(ArchiveUrl, "1.1.0.mw3pack",
                    new FileInfo(newPath).Length, Sha(File.ReadAllBytes(newPath))), new[] { installed.ManifestSha256 });
            var document = new AssetPackCatalogDocument(1, "corecritical-asset-pack-catalog-v1", "playtest", 10,
                now.AddMinutes(-1), now.AddDays(1), new[] { release });
            var verified = AssetPackUpdateCatalog.Verify(Sign(document), trust, config, now);
            bool Eligible(InstalledAssetPack pack, Version version) => AssetPackUpdateCatalog.Plan(verified,
                new[] { pack }, GameCatalog.Mw3, version).Count == 1;
            if (!Eligible(installed, new Version(1, 2, 0)) ||
                Eligible(installed, new Version(1, 1, 9)) ||
                Eligible(installed with { Version = "1.1.0.0" }, new Version(1, 2, 0)) ||
                Eligible(installed with { Version = "1.2.0" }, new Version(1, 2, 0)) ||
                Eligible(installed with { Version = "unknown" }, new Version(1, 2, 0)) ||
                Eligible(installed with { ManifestSha256 = new string('f', 64) }, new Version(1, 2, 0)) ||
                Eligible(installed with { GameId = "mw3pm" }, new Version(1, 2, 0)) ||
                Eligible(installed with { Id = "another.pack" }, new Version(1, 2, 0)))
                throw new Exception("Pack identity, lineage, or version selection was incorrect.");

            var bundledRelease = release with
            {
                MinimumRuntimeVersion = "99.0.0",
                BundledRuntimeCapabilities = new() { ["prepared-mechs"] = 1, ["mesh-payload"] = 7 }
            };
            var bundledCatalog = AssetPackUpdateCatalog.Verify(
                Sign(document with { Packs = new[] { bundledRelease } }), trust, config, now);
            var bundledCapabilities = new Dictionary<string, IReadOnlyList<int>>
            {
                ["prepared-mechs"] = new[] { 1 }, ["mesh-payload"] = new[] { 6, 7 }
            };
            bool BundledEligible(VerifiedAssetPackCatalog catalog) => AssetPackUpdateCatalog.Plan(
                catalog, new[] { installed }, GameCatalog.Mw3, null, bundledCapabilities).Count == 1;
            if (!BundledEligible(bundledCatalog) || BundledEligible(verified))
                throw new Exception("Bundled runtime ignored its engine-specific catalog requirements.");
            bundledCapabilities["mesh-payload"] = new[] { 6 };
            if (BundledEligible(bundledCatalog))
                throw new Exception("A bundled runtime without BWMESH7 was offered the update.");
            Reject(() => AssetPackUpdateCatalog.Verify(Sign(document with
            {
                Packs = new[] { bundledRelease with { BundledRuntimeCapabilities = new() { ["mesh-payload"] = 0 } } }
            }), trust, config, now));

            if (AssetPackUpdateCatalog.StoreContainerCapability != "pack-store-container" ||
                AssetPackUpdateCatalog.StoreContainerCapabilityVersion != 1)
                throw new Exception("The store-container capability no longer matches the published catalog contract.");
            const string storeCapability = AssetPackUpdateCatalog.StoreContainerCapability;
            var storeRelease = release with
            {
                MinimumRuntimeVersion = "99.0.0",
                BundledRuntimeCapabilities = new()
                {
                    ["prepared-mechs"] = 1,
                    ["pack-store-container"] = 1
                }
            };
            var storeCatalog = AssetPackUpdateCatalog.Verify(
                Sign(document with { Packs = new[] { storeRelease } }), trust, config, now);
            var storeInstalled = new[] { installed };
            int StorePlanCount(IReadOnlyDictionary<string, IReadOnlyList<int>> capabilities) =>
                AssetPackUpdateCatalog.Plan(storeCatalog, storeInstalled, GameCatalog.Mw3, null,
                    capabilities).Count;
            var storeRuntimeCapabilities = new Dictionary<string, IReadOnlyList<int>>
            {
                ["prepared-mechs"] = new[] { 1 }
            };
            // An older launcher passes only the runtime's capabilities, so it must not be
            // offered a pack that requires the launcher's store-container capability.
            if (StorePlanCount(storeRuntimeCapabilities) != 0)
                throw new Exception("An older launcher was offered a store-container pack.");
            var storeOfferCapabilities =
                AssetPackUpdateCatalog.WithLauncherCapabilities(storeRuntimeCapabilities);
            if (StorePlanCount(storeOfferCapabilities) != 1)
                throw new Exception("A store-capable launcher was not offered the store pack.");
            if (storeRuntimeCapabilities.Count != 1)
                throw new Exception("WithLauncherCapabilities changed the runtime capabilities.");
            var claimingRuntimeCapabilities = new Dictionary<string, IReadOnlyList<int>>
            {
                [storeCapability] = new[] { AssetPackUpdateCatalog.StoreContainerCapabilityVersion + 1 }
            };
            var mergedClaimingCapabilities =
                AssetPackUpdateCatalog.WithLauncherCapabilities(claimingRuntimeCapabilities);
            if (!mergedClaimingCapabilities.TryGetValue(storeCapability, out var storeVersions) ||
                storeVersions.Count != 1 ||
                storeVersions[0] != AssetPackUpdateCatalog.StoreContainerCapabilityVersion)
                throw new Exception("The launcher's store claim did not replace the runtime's.");
            if (!claimingRuntimeCapabilities.TryGetValue("pack-store-container", out var claimedVersions) ||
                claimedVersions.Count != 1 ||
                claimedVersions[0] != AssetPackUpdateCatalog.StoreContainerCapabilityVersion + 1)
                throw new Exception("WithLauncherCapabilities changed the runtime's own claim.");
            // The capability cannot gate the legacy path, so the minimum runtime version must.
            if (AssetPackUpdateCatalog.Plan(storeCatalog, storeInstalled, GameCatalog.Mw3,
                    new Version(1, 2, 0)).Count != 0)
                throw new Exception("A legacy runtime below the minimum was offered a store-container pack.");

            var big = release with { Archive = release.Archive with { Bytes = 2403550232 } };
            AssetPackUpdateCatalog.Verify(Sign(document with { Packs = new[] { big } }), trust, config, now);
            Reject(() => AssetPackUpdateCatalog.Verify(Sign(document with { Packs = new[] { release, release } }), trust, config, now));
            Reject(() => AssetPackUpdateCatalog.Verify(Sign(document), trust, config, now, 11));
            Reject(() => AssetPackUpdateCatalog.Verify(Sign(document with { ExpiresUtc = now.AddSeconds(-1) }), trust, config, now));
            var broken = JsonSerializer.Deserialize<Dictionary<string, string>>(Sign(document))!;
            broken["signature"] = Convert.ToBase64String(new byte[384]);
            Reject(() => AssetPackUpdateCatalog.Verify(JsonSerializer.SerializeToUtf8Bytes(broken), trust, config, now));

            using var service = new AssetPackUpdateService(app, root, manager, new Feed(Sign(document)));
            if ((await service.CheckAsync()).Single().Version != "1.1.0")
                throw new Exception("Asset service did not discover the expected installed pack update.");
            Reject(() => service.InstallDownloaded(id, oldPath));
            using (GameUpdateGate.Acquire(root))
            {
                try { service.InstallDownloaded(id, newPath); throw new Exception("Install did not honor the game gate."); }
                catch (InvalidOperationException) { }
            }
            File.AppendAllText(manifestPath, "\n");
            Reject(() => service.InstallDownloaded(id, newPath));
            File.WriteAllBytes(manifestPath, predecessor);
            File.WriteAllText(profile, supportedProfile.Replace("[2]", "[1]"));
            Reject(() => service.InstallDownloaded(id, newPath));
            File.WriteAllText(profile, supportedProfile);
            // The launcher downloads the signed archive itself. A download that disagrees with the
            // signed hash must never install; the next attempt fetches it again from the start.
            var archiveBytes = File.ReadAllBytes(newPath);
            var corrupt = (byte[])archiveBytes.Clone();
            corrupt[^1] ^= 0xff;
            var served = corrupt;
            var rangedRequests = 0;
            var signedFeed = new Feed(Sign(document), request =>
            {
                if (request.Headers.Range != null) rangedRequests++;
                var reply = new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(served) };
                reply.Headers.ETag = new EntityTagHeaderValue("\"fixture-archive\"");
                return reply;
            });
            using var downloading = new AssetPackUpdateService(app, root, manager, signedFeed);
            await downloading.CheckAsync();
            try { await downloading.DownloadAndInstallAsync(id); throw new Exception("A corrupt download was installed."); }
            catch (InvalidDataException) { }
            if (PackStorage.ReadManifest(manifestPath).Version != "1.0.0")
                throw new Exception("A rejected download changed the installed pack.");
            string[] CachedArchiveFiles() => Directory.EnumerateFiles(root, "1.1.0.mw3pack*", SearchOption.AllDirectories)
                .Where(path => path.Contains("online-updates")).ToArray();
            if (CachedArchiveFiles().Length != 0)
                throw new Exception("A download that failed its hash check was left in the cache.");

            var signIn = new Feed(Sign(document), _ =>
            {
                var redirect = new HttpResponseMessage(HttpStatusCode.Found);
                redirect.Headers.Location = new Uri("https://team.cloudflareaccess.com/cdn-cgi/access/login");
                return redirect;
            });
            using (var protectedHost = new AssetPackUpdateService(app, root, manager, signIn))
            {
                await protectedHost.CheckAsync();
                try { await protectedHost.DownloadAndInstallAsync(id); throw new Exception("Access sign-in page was accepted."); }
                catch (UpdateSignInRequiredException) { }
            }

            // An interrupted download keeps its partial file. Re-signing the catalog (a new
            // sequence for the same archive) must resume it, not start the multi-GB transfer again.
            // Its first request is also the retry after the hash failure above, which must start
            // from the first byte: the corrupt file was discarded, so there is nothing to resume.
            var firstInterruptedRequestRanged = (bool?)null;
            var interrupted = new Feed(Sign(document), request =>
            {
                firstInterruptedRequestRanged ??= request.Headers.Range != null || request.Headers.IfRange != null;
                var reply = new HttpResponseMessage(HttpStatusCode.OK)
                {
                    Content = new StreamContent(new InterruptedStream(archiveBytes))
                };
                reply.Headers.ETag = new EntityTagHeaderValue("\"fixture-archive\"");
                return reply;
            });
            using (var dropped = new AssetPackUpdateService(app, root, manager, interrupted))
            {
                await dropped.CheckAsync();
                try { await dropped.DownloadAsync(id); throw new Exception("An interrupted download was accepted."); }
                catch (IOException) { }
            }
            if (firstInterruptedRequestRanged != false)
                throw new Exception("The download after a hash mismatch did not start again from the first byte.");
            var resignedDocument = document with { Sequence = 11 };
            var resumedFeed = new Feed(Sign(resignedDocument), request =>
            {
                if (request.Headers.Range?.ToString() != "bytes=4-" ||
                    request.Headers.IfRange?.ToString() != "\"fixture-archive\"")
                    throw new Exception("The download did not resume after the catalog was re-signed.");
                var reply = new HttpResponseMessage(HttpStatusCode.PartialContent)
                {
                    Content = new ByteArrayContent(archiveBytes[4..])
                };
                reply.Headers.ETag = new EntityTagHeaderValue("\"fixture-archive\"");
                reply.Content.Headers.ContentRange = new ContentRangeHeaderValue(4, archiveBytes.Length - 1, archiveBytes.Length);
                return reply;
            });
            using var resumed = new AssetPackUpdateService(app, root, manager, resumedFeed);
            await resumed.CheckAsync();
            var download = new List<UpdateTransferProgress>();
            var result = await resumed.DownloadAndInstallAsync(id, new InlineProgress(download));
            if (download.Last().Phase != "Ready" || resumedFeed.ArchiveRequests != 1 ||
                signedFeed.ArchiveRequests != 1 || rangedRequests != 0)
                throw new Exception("The resumed download did not finish with one ranged request.");
            var cached = CachedArchiveFiles();
            if (cached.Length != 0)
                throw new Exception("The installed archive was left in the download cache: " + cached[0]);
            manager.RefreshPacks(new() { id });
            if (result.Version != "1.1.0" || manager.Packs.Single().Version != "1.1.0" ||
                manager.GetActivePackIds().Single() != id ||
                PackStorage.ReadManifest(Path.Combine(manager.ModsRoot, ".rollback-" + id, "pack.json")).Version != "1.0.0")
                throw new Exception("Verified pack update did not preserve the installed ID, selection, and rollback.");
            using (var afterUpdate = new AssetPackUpdateService(app, root, manager, new Feed(Sign(resignedDocument))))
            {
                if ((await afterUpdate.CheckAsync()).Count != 0)
                    throw new Exception("Already installed release was offered again.");
            }
            using var replay = new AssetPackUpdateService(app, root, manager, new Feed(Sign(document with { Sequence = 9 })));
            try { await replay.CheckAsync(); throw new Exception("Saved catalog sequence was not enforced."); }
            catch (InvalidDataException) { }
            if (new LauncherSettings().AutomaticAssetPackChecks)
                throw new Exception("Asset update notifications should be opt-in.");
            Console.WriteLine("Asset pack updates passed signature, freshness, compatibility, lineage, game exclusion, download verification, and in-place upgrade checks.");
        }
        finally { PackStorage.DeleteOwnedTree(root); }
    }

    /// <summary>Delivers four bytes, then fails like a dropped connection.</summary>
    private sealed class InterruptedStream(byte[] bytes) : MemoryStream(bytes)
    {
        public override ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken cancellation = default)
        {
            if (Position >= 4) throw new IOException("Authored interrupted connection");
            return base.ReadAsync(buffer[..Math.Min(4, buffer.Length)], cancellation);
        }
    }

    private sealed class InlineProgress(List<UpdateTransferProgress> output) : IProgress<UpdateTransferProgress>
    {
        public void Report(UpdateTransferProgress value) => output.Add(value);
    }

    private static string Sha(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

    private static void Reject(Action action)
    {
        try { action(); }
        catch (InvalidDataException) { return; }
        throw new Exception("An invalid asset pack update was accepted.");
    }
}
