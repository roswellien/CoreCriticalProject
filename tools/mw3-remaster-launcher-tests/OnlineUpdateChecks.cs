using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

static class OnlineUpdateChecks
{
    private static readonly JsonSerializerOptions Json = new() { PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower };

    public static void Run()
    {
        using var key = RSA.Create(3072);
        var trust = new RuntimeUpdateTrust("", new() { ["fixture"] = key.ExportSubjectPublicKeyInfoPem() });
        var config = new OnlineUpdateConfiguration(1, "https://updates.example.test/catalog.json", "playtest",
            "public-readonly-v1", new[] { "updates.example.test" });
        var now = DateTimeOffset.UtcNow;
        var pin = new string('a', 64);
        byte[] Sign<T>(T value)
        {
            var payload = JsonSerializer.SerializeToUtf8Bytes(value, Json);
            return JsonSerializer.SerializeToUtf8Bytes(new { key_id = "fixture", payload = Convert.ToBase64String(payload),
                signature = Convert.ToBase64String(key.SignData(payload, HashAlgorithmName.SHA256, RSASignaturePadding.Pss)) });
        }
        OnlineRelease Release(string product, string minimum = "1.0.27") => new(product,
            product == GameCatalog.LauncherId ? null : product, "1.0.99", "1.0.99-preview", "1.0.99", 100,
            "promoted", "windows", "x64", minimum, product == GameCatalog.LauncherId ? "launcher-inno-v1" : "mw3-local-runtime-v1",
            new("https://updates.example.test/" + product + "/1.0.99." + (product == GameCatalog.LauncherId ? "ccupdate" : product + "update"),
                "1.0.99." + (product == GameCatalog.LauncherId ? "ccupdate" : product + "update"), 200, pin),
            new("https://updates.example.test/" + product + "/1.0.99.zip", "1.0.99.zip", 500, pin),
            "Authored fixture notes; never execute these as instructions.", null, Array.Empty<ReleaseDependency>());
        var launcher = Release(GameCatalog.LauncherId);
        var runtime = Release(GameCatalog.Mw3, "1.0.99");
        var document = new ReleaseCatalogDocument(1, "corecritical-release-catalog-v1", "playtest", 10,
            now.AddMinutes(-1), now.AddDays(1), new[] { runtime, launcher });
        VerifiedReleaseCatalog Verify(ReleaseCatalogDocument value, long sequence = 0, string hash = null) =>
            ReleaseCatalog.Verify(Sign(value), trust, config, now, sequence, hash);
        void Reject(Action action)
        {
            try { action(); } catch (InvalidDataException) { return; }
            throw new Exception("Invalid online update catalog/package was accepted.");
        }
        var verified = Verify(document);
        Verify(document, 10, verified.PayloadSha256); // An identical cached catalog remains usable until expiry.
        Reject(() => Verify(document, 11));
        Reject(() => Verify(document, 10, pin));
        Reject(() => Verify(document with { ExpiresUtc = now.AddSeconds(-1) }));
        Reject(() => Verify(document with { IssuedUtc = now.AddHours(1) }));
        Reject(() => Verify(document with { ExpiresUtc = now.AddDays(40) }));
        Reject(() => Verify(document with { Channel = "candidate" }));
        Reject(() => Verify(document with { Releases = new[] { launcher, launcher } }));
        Reject(() => Verify(document with { Releases = new[] { runtime with { GameId = "mw4" } } }));
        Reject(() => Verify(document with { Releases = new[] { runtime with { Architecture = "arm64" } } }));
        Reject(() => Verify(document with { Releases = new[] { runtime with { Status = "candidate" } } }));
        Reject(() => Verify(document with { Releases = new[] { runtime with { Contract = "mw3-source-runtime-v2" } } }));
        Reject(() => Verify(document with { Releases = new[] { launcher with { Metadata = launcher.Metadata with { Filename = "latest.ccupdate" } } } }));
        Reject(() => Verify(document with { Releases = new[] { launcher with { Payload = launcher.Payload with { Url = "https://evil.example/1.0.99.zip" } } } }));
        Reject(() => Verify(document with { Releases = new[] { launcher with { Payload = launcher.Payload with { Bytes = 513L * 1024 * 1024 } } } }));
        Reject(() => (config with { CatalogUrl = "http://updates.example.test/catalog.json" }).Validate());
        Reject(() => (config with { DeliveryPolicy = "private-broker-v1" }).Validate());
        Reject(() => config.Destination("https://updates.example.test:444/1.0.99.zip"));
        var tampered = Sign(document);
        var text = System.Text.Encoding.UTF8.GetString(tampered).Replace("fixture", "unknown");
        Reject(() => ReleaseCatalog.Verify(System.Text.Encoding.UTF8.GetBytes(text), trust, config, now));
        var invalidSignature = JsonSerializer.Deserialize<Dictionary<string, string>>(tampered)!;
        invalidSignature["signature"] = Convert.ToBase64String(new byte[key.KeySize / 8]);
        Reject(() => ReleaseCatalog.Verify(JsonSerializer.SerializeToUtf8Bytes(invalidSignature), trust, config, now));
        Reject(() => ReleaseCatalog.Verify(new byte[ReleaseCatalog.MaximumMetadataBytes + 1], trust, config, now));

        var installed = new[] { new InstalledUpdateProduct(GameCatalog.LauncherId, "1.0.37", 90), new InstalledUpdateProduct(GameCatalog.Mw3, "1.0.34", 91) };
        var plan = OnlineUpdatePlanner.Plan(verified, new Version(1, 0, 37), installed);
        if (plan.Count != 2 || plan[0].Release.ProductId != GameCatalog.LauncherId || plan.Any(p => p.BlockedReason != null))
            throw new Exception("Launcher dependency was not ordered before its runtime.");
        var missing = Verify(document with { Releases = new[] { runtime } });
        if (OnlineUpdatePlanner.Plan(missing, new Version(1, 0, 37), installed).Single().BlockedReason == null)
            throw new Exception("Unsupported launcher upgrade chain was offered for installation.");
        if (OnlineUpdatePlanner.Plan(verified, new Version(1, 0, 99), new[] { installed[0] }).Count != 0)
            throw new Exception("An uninstalled game or current launcher was offered an update.");
        var replay = installed.Select(p => p with { HighestSequence = 101 }).ToArray();
        if (OnlineUpdatePlanner.Plan(verified, new Version(1, 0, 37), replay).Count != 0)
            throw new Exception("Product anti-downgrade sequence was bypassed.");

        var trial = Path.Combine(Path.GetTempPath(), "CC online update checks " + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(trial);
        try
        {
            var manifest = new LauncherUpdateManifest(1, GameCatalog.LauncherId, "launcher-inno-v1", "1.0.99", 100,
                "1.0.27", 500, pin, new(450, pin));
            var metadata = Sign(manifest);
            var actual = launcher with { Metadata = launcher.Metadata with { Bytes = metadata.Length,
                Sha256 = Convert.ToHexString(SHA256.HashData(metadata)).ToLowerInvariant() } };
            var updates = new LauncherUpdates(trial, trust, trial);
            ReleaseCatalog.VerifyLauncherPackage(actual, metadata, updates);
            Reject(() => ReleaseCatalog.VerifyLauncherPackage(actual with { Sequence = 101 }, metadata, updates));
            Reject(() => ReleaseCatalog.VerifyLauncherPackage(actual with { Payload = actual.Payload with { Sha256 = new string('b', 64) } }, metadata, updates));
            Reject(() => ReleaseCatalog.VerifyLauncherPackage(actual, Sign(manifest with { Sequence = 101 }), updates));
            var gameManifest = new RuntimeUpdateManifest(1, "1.0.99", 100, "1.0.27", "mw3-local-runtime-v1", "", 500, pin,
                "copy.exe", new() { ["copy.exe"] = new(123, pin) }, new() { ["MECH3.EXE"] = new(123, pin) });
            var gameMetadata = Sign(gameManifest);
            var gameRelease = Release(GameCatalog.Mw3) with { Metadata = runtime.Metadata with { Bytes = gameMetadata.Length,
                Sha256 = Convert.ToHexString(SHA256.HashData(gameMetadata)).ToLowerInvariant() } };
            var runtimeUpdates = new RuntimeUpdates(trial, trust, trial);
            ReleaseCatalog.VerifyRuntimePackage(gameRelease, gameMetadata, runtimeUpdates);
            Reject(() => ReleaseCatalog.VerifyRuntimePackage(gameRelease with { Sequence = 101 }, gameMetadata, runtimeUpdates));
            File.WriteAllBytes(Path.Combine(trial, "online-updates.json"), JsonSerializer.SerializeToUtf8Bytes(config, Json));
            OnlineUpdateConfiguration.Read(trial);
            if (File.Exists(Path.Combine(trial, "update-trust.json"))) throw new Exception("Discovery changed installed trust.");

            File.WriteAllBytes(Path.Combine(trial, "update-trust.json"), JsonSerializer.SerializeToUtf8Bytes(trust, Json));
            string pendingFile;
            using (var service = new OnlineUpdateService(trial, trial, trial))
                pendingFile = service.PendingFile;
            var stage = Path.Combine(updates.Store, "pending-reconciliation-fixture");
            Directory.CreateDirectory(stage);
            var job = Path.Combine(stage, "job.json");
            File.WriteAllText(job, "{}");
            var resultFile = Path.Combine(stage, "result.txt");
            var sequenceFile = Path.Combine(updates.Store, "installed-sequence.json");
            void SavePlan(ReleaseCatalogDocument savedCatalog, string[] products = null,
                bool includeJob = true)
            {
                var application = Path.TrimEndingDirectorySeparator(Path.GetFullPath(trial));
                var pending = new PendingOnlineUpdates(1, application,
                    config.Channel, Convert.ToBase64String(Sign(savedCatalog)),
                    products ?? new[] { GameCatalog.LauncherId }, includeJob ? job : null);
                File.WriteAllBytes(pendingFile, JsonSerializer.SerializeToUtf8Bytes(pending, Json));
            }
            void CheckPending(string name, bool expected)
            {
                var savedBytes = File.ReadAllBytes(pendingFile);
                using var service = new OnlineUpdateService(trial, trial, trial);
                var planChanged = expected &&
                    !savedBytes.SequenceEqual(File.ReadAllBytes(pendingFile));
                if (service.HasPending != expected || planChanged)
                    throw new Exception("Launcher restart reconciliation failed: " + name);
            }
            void CheckInstallRefuses(string name)
            {
                var savedBytes = File.ReadAllBytes(pendingFile);
                using var service = new OnlineUpdateService(trial, trial, trial);
                Reject(() => service.InstallAsync(null, CancellationToken.None)
                    .GetAwaiter().GetResult());
                var planUnchanged = File.Exists(pendingFile) &&
                    savedBytes.SequenceEqual(File.ReadAllBytes(pendingFile));
                if (!planUnchanged)
                    throw new Exception("Install cleared launcher state without proof: " + name);
            }
            void CheckDiscardRefuses(string name)
            {
                var savedBytes = File.ReadAllBytes(pendingFile);
                using var service = new OnlineUpdateService(trial, trial, trial);
                if (service.CanDiscardLauncherUpdate())
                    throw new Exception("Launcher discard should be disabled: " + name);
                Reject(() => service.DiscardPendingLauncherUpdate());
                var planUnchanged = File.Exists(pendingFile) &&
                    savedBytes.SequenceEqual(File.ReadAllBytes(pendingFile));
                if (!planUnchanged)
                    throw new Exception("Refused discard changed the saved plan: " + name);
            }
            string PreviousVersion(Version version)
            {
                if (version.Build > 0)
                    return new Version(version.Major, version.Minor, version.Build - 1).ToString();
                if (version.Minor > 0)
                    return new Version(version.Major, version.Minor - 1, 0).ToString();
                if (version.Major > 0)
                    return new Version(version.Major - 1, 0, 0).ToString();
                return "0.0.0";
            }
            foreach (var zeroBuildVersion in new[] { "1.1.0", "2.0.0", "0.0.0" })
            {
                var version = Version.Parse(zeroBuildVersion);
                if (Version.Parse(PreviousVersion(version)) > version)
                    throw new Exception("The earlier-version fixture is newer than its input.");
            }
            var currentVersion = typeof(OnlineUpdateService).Assembly.GetName().Version;
            var numericVersion = currentVersion.ToString(3);
            var olderVersion = PreviousVersion(currentVersion);
            var newerVersion = new Version(currentVersion.Major, currentVersion.Minor,
                currentVersion.Build + 1).ToString();
            var completedRelease = launcher;
            foreach (var test in new[]
            {
                (Name: "older running launcher", Version: newerVersion, Sequence: 100L, Pending: true),
                (Name: "missing installed sequence", Version: numericVersion, Sequence: 0L, Pending: true),
                (Name: "older installed sequence", Version: numericVersion, Sequence: 99L, Pending: true),
                (Name: "running launcher meets earlier release", Version: olderVersion,
                    Sequence: 100L, Pending: false),
                (Name: "newer installed sequence", Version: numericVersion, Sequence: 101L, Pending: false),
                (Name: "four-part numeric version", Version: currentVersion.ToString(),
                    Sequence: 100L, Pending: false),
                (Name: "catalog rejects invalid numeric version", Version: "invalid",
                    Sequence: 100L, Pending: true),
                (Name: "catalog rejects missing numeric version", Version: (string)null,
                    Sequence: 100L, Pending: true),
                (Name: "preview assembly matches numeric release", Version: numericVersion,
                    Sequence: 100L, Pending: false)
            })
            {
                var savedMetadata = Sign(manifest with { Version = test.Version });
                File.WriteAllBytes(Path.Combine(stage, "update.ccupdate"), savedMetadata);
                completedRelease = launcher with
                {
                    Version = test.Version, NumericVersion = test.Version, DisplayVersion = test.Version + "-preview",
                    Metadata = new("https://updates.example.test/" + test.Version + ".ccupdate",
                        test.Version + ".ccupdate", savedMetadata.Length,
                        Convert.ToHexString(SHA256.HashData(savedMetadata)).ToLowerInvariant()),
                    Payload = launcher.Payload with
                    {
                        Url = "https://updates.example.test/" + test.Version + ".zip",
                        Filename = test.Version + ".zip"
                    }
                };
                if (test.Sequence == 0) File.Delete(sequenceFile);
                else File.WriteAllText(sequenceFile, JsonSerializer.Serialize(test.Sequence));
                File.WriteAllText(resultFile, "Core Critical updated to " + test.Version);
                SavePlan(document with { Releases = new[] { completedRelease } });
                CheckPending(test.Name, test.Pending);
                var numericVersionValid = Version.TryParse(test.Version, out var releaseVersion);
                var releaseAlreadyCurrent = numericVersionValid &&
                    currentVersion >= releaseVersion;
                if (test.Pending && releaseAlreadyCurrent)
                    CheckInstallRefuses(test.Name);
                if (numericVersionValid && currentVersion < releaseVersion)
                    CheckDiscardRefuses(test.Name);
            }

            // A signed null entry reaches a NullReferenceException outside the old catch filter.
            var unexpectedFailure = document with { Releases = new OnlineRelease[] { null } };
            try
            {
                Verify(unexpectedFailure);
                throw new Exception("The unexpected-exception fixture no longer raises NullReferenceException.");
            }
            catch (NullReferenceException) { }
            SavePlan(unexpectedFailure);
            CheckPending("unexpected verifier exception leaves the plan unchanged", true);

            var completedCatalog = document with { Releases = new[] { completedRelease } };
            File.Delete(resultFile);
            SavePlan(completedCatalog);
            CheckPending("missing helper receipt", true);
            CheckInstallRefuses("missing helper receipt");
            File.WriteAllText(resultFile, "Core Critical updated to " + numericVersion);

            var metadataFile = Path.Combine(stage, "update.ccupdate");
            var originalMetadata = File.ReadAllBytes(metadataFile);
            File.AppendAllText(metadataFile, "tampered");
            SavePlan(completedCatalog);
            CheckPending("helper metadata must match the signed catalog", true);
            CheckInstallRefuses("tampered helper metadata");
            File.WriteAllBytes(metadataFile, originalMetadata);

            SavePlan(completedCatalog, includeJob: false);
            CheckPending("missing launcher job", true);
            CheckInstallRefuses("missing launcher job");

            var expiredCatalog = completedCatalog with
            {
                IssuedUtc = now.AddDays(-3), ExpiresUtc = now.AddDays(-2)
            };
            Reject(() => Verify(expiredCatalog));
            SavePlan(expiredCatalog);
            var defaultSettings = new LauncherSettings();
            if (defaultSettings.AutomaticUpdateChecks)
                throw new Exception("The startup fixture no longer represents default settings.");
            // This is the same offline Task.Run entry point called before the UI preference guard.
            OnlineUpdateService.ReconcileAtStartupAsync(trial, defaultSettings.GamePath, trial)
                .GetAwaiter().GetResult();
            if (File.Exists(pendingFile))
                throw new Exception("Default startup retained a proven expired-catalog update.");

            var unsignedEnvelope = JsonSerializer.Deserialize<Dictionary<string, string>>(
                Sign(expiredCatalog));
            unsignedEnvelope["signature"] = Convert.ToBase64String(new byte[key.KeySize / 8]);
            SavePlan(expiredCatalog);
            var unsignedPlan = JsonSerializer.Deserialize<PendingOnlineUpdates>(
                File.ReadAllBytes(pendingFile), Json);
            File.WriteAllBytes(pendingFile, JsonSerializer.SerializeToUtf8Bytes(unsignedPlan with
            {
                CatalogEnvelope = Convert.ToBase64String(
                    JsonSerializer.SerializeToUtf8Bytes(unsignedEnvelope))
            }, Json));
            CheckPending("expired catalog still requires a valid signature", true);
            CheckInstallRefuses("invalid catalog signature");
            CheckDiscardRefuses("invalid catalog signature");

            // Stage after construction so InstallAsync must do the same offline proof itself.
            File.Delete(pendingFile);
            using (var service = new OnlineUpdateService(trial, trial, trial))
            {
                SavePlan(expiredCatalog);
                var restart = service.InstallAsync(null, CancellationToken.None)
                    .GetAwaiter().GetResult();
                if (restart || service.HasPending)
                    throw new Exception("Install retained a proven local launcher update.");
            }

            SavePlan(document with { Releases = new[] { completedRelease, runtime } },
                new[] { GameCatalog.LauncherId, GameCatalog.Mw3 });
            var mixedPlan = JsonSerializer.Deserialize<PendingOnlineUpdates>(
                File.ReadAllBytes(pendingFile), Json);
            using (var service = new OnlineUpdateService(trial, trial, trial))
            {
                var remaining = JsonSerializer.Deserialize<PendingOnlineUpdates>(
                    File.ReadAllBytes(pendingFile), Json);
                var gamePlanPreserved = service.HasPending &&
                    remaining.Products.SequenceEqual(new[] { GameCatalog.Mw3 }) &&
                    remaining.LauncherJob == null &&
                    remaining.Application == mixedPlan.Application &&
                    remaining.Channel == mixedPlan.Channel &&
                    remaining.CatalogEnvelope == mixedPlan.CatalogEnvelope;
                if (!gamePlanPreserved)
                    throw new Exception("Reconciliation did not preserve the remaining game plan.");
            }
            CheckPending("remaining game plan is valid and unchanged on the next start", true);

            File.WriteAllText(resultFile, "Launcher update failed: authored failure fixture");
            SavePlan(completedCatalog);
            CheckPending("failed helper receipt", true);
            CheckInstallRefuses("failed helper receipt with sufficient installed sequence");
            // Standalone setup does not write helper sequence or receipt state.
            File.Delete(sequenceFile);
            SavePlan(completedCatalog);
            CheckPending("installer repair cannot masquerade as helper success", true);
            CheckInstallRefuses("failed helper after installer repair");
            SavePlan(document with { Releases = new[] { completedRelease, runtime } },
                new[] { GameCatalog.LauncherId, GameCatalog.Mw3 });
            using (var service = new OnlineUpdateService(trial, trial, trial))
            {
                if (!service.CanDiscardLauncherUpdate() || !service.DiscardPendingLauncherUpdate())
                    throw new Exception("Cannot discard a repaired launcher's stale update.");
                var remaining = JsonSerializer.Deserialize<PendingOnlineUpdates>(
                    File.ReadAllBytes(pendingFile), Json);
                var failedReceiptPreserved = File.ReadAllText(resultFile) ==
                    "Launcher update failed: authored failure fixture";
                if (!remaining.Products.SequenceEqual(new[] { GameCatalog.Mw3 }) ||
                    remaining.LauncherJob != null || File.Exists(sequenceFile) ||
                    !failedReceiptPreserved)
                    throw new Exception("Discard changed game selection or success evidence.");
                CheckDiscardRefuses("game-only plan");
                SavePlan(completedCatalog);
                if (!service.CanDiscardLauncherUpdate() ||
                    !service.DiscardPendingLauncherUpdate() || service.HasPending)
                    throw new Exception("Discard did not clear the launcher-only failed attempt.");
            }

            File.WriteAllText(resultFile, "Core Critical updated to " + numericVersion);
            File.WriteAllText(sequenceFile, JsonSerializer.Serialize(100L));
            SavePlan(completedCatalog);
            var workflowDirectory = Path.GetDirectoryName(pendingFile);
            var workflowLockFile = Path.Combine(workflowDirectory, ".workflow-lock");
            using (var workflowLock = new FileStream(workflowLockFile,
                FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None))
                CheckPending("busy workflow lock leaves the plan unchanged", true);
            CheckPending("completed update clears after the workflow lock is released", false);
        }
        finally { Directory.Delete(trial, true); }
        RunMw3ReDiscoveryChecks(key, trust, now, pin);
        Console.WriteLine("Online update contract checks passed: signed catalog, freshness, product/channel/host policy, dependency order, package cross-checks, independent configuration, restart reconciliation and MW3-RE discovery.");
    }

    private sealed class StubUpdateHandler(Func<Uri, byte[]> fetch) : HttpMessageHandler
    {
        public List<string> RequestedUrls { get; } = new();
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
        {
            RequestedUrls.Add(request.RequestUri!.AbsoluteUri);
            var bytes = fetch(request.RequestUri!);
            var response = new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(bytes) };
            response.Headers.ETag = new EntityTagHeaderValue("\"fixture\"");
            response.Content.Headers.ContentType = new MediaTypeHeaderValue("application/json");
            return Task.FromResult(response);
        }
    }

    private static void WriteMw3ReBundled(string appRoot, string versionMarker)
    {
        var root = Path.Combine(appRoot, NativeGameRunner.RuntimeFolder);
        if (Directory.Exists(root)) Directory.Delete(root, true);
        Directory.CreateDirectory(Path.Combine(root, "bin"));
        File.Copy(Path.Combine(AppContext.BaseDirectory, "LauncherChecks.exe"), Path.Combine(root, "bin", "mw3.exe"), true);
        File.WriteAllText(Path.Combine(root, "profile.json"),
            """{"schema_version":1,"engine":"mw3-re","purpose":"planning-defaults","options":{"renderer":"vulkan-wsi","width":1280,"height":720,"aa":"fxaa","af":16,"window_mode":"windowed","render_thread":true,"lighting":"off"}}""");
        var dependencies = new List<string>();
        var pinned = new List<string> { "bin/mw3.exe", "profile.json" };
        if (versionMarker != null)
        {
            Directory.CreateDirectory(Path.Combine(root, "metadata"));
            File.WriteAllBytes(Path.Combine(root, "metadata", "runtime-version.txt"), Encoding.ASCII.GetBytes(versionMarker));
            dependencies.Add(Mw3ReUpdateLayout.RuntimeVersionMarker);
            pinned.Add(Mw3ReUpdateLayout.RuntimeVersionMarker);
        }
        var files = new JsonObject();
        foreach (var relative in pinned)
        {
            var data = File.ReadAllBytes(Path.Combine(root, relative));
            files[relative] = new JsonObject { ["bytes"] = data.Length, ["sha256"] = Convert.ToHexString(SHA256.HashData(data)).ToLowerInvariant() };
        }
        var descriptor = new JsonObject
        {
            ["schema_version"] = 2,
            ["engine"] = "mw3-re",
            ["roles"] = new JsonObject { ["executable"] = "bin/mw3.exe", ["profile"] = "profile.json" },
            ["dependencies"] = new JsonArray(dependencies.Select(item => (JsonNode)JsonValue.Create(item)!).ToArray()),
            ["files"] = files,
            ["provenance"] = new JsonObject { ["source_commit"] = new string('a', 40), ["build_id"] = "authored-online-re", ["builder"] = "fixture" },
            ["capabilities"] = new JsonObject()
        };
        File.WriteAllText(Path.Combine(root, "runtime.json"), GameRunner.SerializeLaunchProfile(descriptor));
    }

    private static void RunMw3ReDiscoveryChecks(RSA key, RuntimeUpdateTrust trust, DateTimeOffset now, string pin)
    {
        const string legacyUrl = "https://updates.example.test/channels/playtest/catalog.json";
        const string reUrl = "https://updates.example.test/channels/playtest/mw3-re/catalog.json";
        var baseConfig = new OnlineUpdateConfiguration(1, legacyUrl, "playtest", "public-readonly-v1",
            new[] { "updates.example.test", "other.example.test" });
        var reConfig = baseConfig with { Mw3ReCatalogUrl = reUrl };
        reConfig.Validate();
        void Reject(Action action)
        {
            try { action(); } catch (InvalidDataException) { return; }
            throw new Exception("Invalid MW3-RE discovery state was accepted.");
        }
        foreach (var badUrl in new[]
        {
            "https://other.example.test/channels/playtest/mw3-re/catalog.json",
            "http://updates.example.test/channels/playtest/mw3-re/catalog.json",
            "https://updates.example.test:444/channels/playtest/mw3-re/catalog.json",
            "https://updates.example.test/channels/playtest/catalog.json",
            "https://updates.example.test/channels/playtest/mw3-re/other.json",
            "https://updates.example.test/channels/other/mw3-re/catalog.json",
            "https://updates.example.test/channels/playtest/mw3-re/catalog.json?v=1",
            "https://updates.example.test/channels/playtest/mw3-re/catalog.json#frag"
        })
            Reject(() => (baseConfig with { Mw3ReCatalogUrl = badUrl }).Validate());

        byte[] Sign<T>(T value)
        {
            var payload = JsonSerializer.SerializeToUtf8Bytes(value, Json);
            return JsonSerializer.SerializeToUtf8Bytes(new
            {
                key_id = "fixture",
                payload = Convert.ToBase64String(payload),
                signature = Convert.ToBase64String(key.SignData(payload, HashAlgorithmName.SHA256, RSASignaturePadding.Pss))
            });
        }
        OnlineRelease MakeRelease(string product, string version, long sequence, string minimum, string contract) => new(
            product, product == GameCatalog.LauncherId ? null : product, version,
            product == GameCatalog.LauncherId ? version + "-preview" : version, version, sequence, "promoted", "windows", "x64",
            minimum, contract,
            new("https://updates.example.test/" + (product == GameCatalog.LauncherId ? "launcher" : product) + "/" + version + "/" + version + "." + (product == GameCatalog.LauncherId ? "ccupdate" : "mw3update"),
                version + "." + (product == GameCatalog.LauncherId ? "ccupdate" : "mw3update"), 200, pin),
            new("https://updates.example.test/" + (product == GameCatalog.LauncherId ? "launcher" : product) + "/" + version + "/" + version + ".zip",
                version + ".zip", 500, pin),
            "Authored fixture notes.", null, Array.Empty<ReleaseDependency>());

        var launcher99 = MakeRelease(GameCatalog.LauncherId, "1.0.99", 100, "1.0.27", "launcher-inno-v1");
        var legacyRuntime = MakeRelease(GameCatalog.Mw3, "1.0.99", 100, "1.0.27", "mw3-local-runtime-v1");
        var reRuntime = MakeRelease(GameCatalog.Mw3, "2.0.1", 101, "1.0.73", Mw3ReUpdateLayout.PreparationContract);
        var reDoc = new ReleaseCatalogDocument(1, "corecritical-release-catalog-v1", "playtest", 21,
            now.AddMinutes(-1), now.AddDays(1), new[] { reRuntime, launcher99 });
        var legacyDoc = reDoc with { Sequence = 20, Releases = new[] { legacyRuntime, launcher99 } };

        var verifiedRe = ReleaseCatalog.Verify(Sign(reDoc), trust, reConfig, now);
        var verifiedLegacy = ReleaseCatalog.Verify(Sign(legacyDoc), trust, baseConfig, now);
        Reject(() => ReleaseCatalog.Verify(Sign(reDoc with { Releases = new[] { reRuntime with { MinimumLauncherVersion = "1.0.72" } } }), trust, reConfig, now));
        Reject(() => ReleaseCatalog.Verify(Sign(reDoc with { Releases = new[] { reRuntime with { Version = "2.0.01", NumericVersion = "2.0.01" } } }), trust, reConfig, now));

        // Planner: both directions, minimum launcher, launcher-first ordering, anti-downgrade.
        var reInstalled = new[]
        {
            new InstalledUpdateProduct(GameCatalog.LauncherId, "1.0.73", 90),
            new InstalledUpdateProduct(GameCatalog.Mw3, "1.0.73", 100, Mw3ReUpdateLayout.PreparationContract)
        };
        var legacyInstalled = new[]
        {
            new InstalledUpdateProduct(GameCatalog.LauncherId, "1.0.73", 90),
            new InstalledUpdateProduct(GameCatalog.Mw3, "1.0.34", 91, "mw3-local-runtime-v1")
        };
        if (OnlineUpdatePlanner.Plan(verifiedLegacy, new Version(1, 0, 73), reInstalled).Any(p => p.Release.ProductId == GameCatalog.Mw3))
            throw new Exception("Legacy runtime was offered to an MW3-RE installation.");
        if (OnlineUpdatePlanner.Plan(verifiedRe, new Version(1, 0, 73), legacyInstalled).Any(p => p.Release.ProductId == GameCatalog.Mw3))
            throw new Exception("MW3-RE runtime was offered to a legacy installation.");
        var needsLauncherDoc = ReleaseCatalog.Verify(Sign(reDoc with { Releases = new[] { reRuntime with { MinimumLauncherVersion = "1.0.99" }, launcher99 } }), trust, reConfig, now);
        var orderedPlan = OnlineUpdatePlanner.Plan(needsLauncherDoc, new Version(1, 0, 73), reInstalled);
        if (orderedPlan.Count != 2 || orderedPlan[0].Release.ProductId != GameCatalog.LauncherId || orderedPlan.Any(p => p.BlockedReason != null))
            throw new Exception("MW3-RE launcher dependency was not ordered before runtime.");
        var blockedDoc = ReleaseCatalog.Verify(Sign(reDoc with { Releases = new[] { reRuntime with { MinimumLauncherVersion = "1.0.99" } } }), trust, reConfig, now);
        if (OnlineUpdatePlanner.Plan(blockedDoc, new Version(1, 0, 73), reInstalled).Single().BlockedReason == null)
            throw new Exception("MW3-RE runtime exceeding launcher version was not blocked.");
        if (OnlineUpdatePlanner.Plan(verifiedRe, new Version(1, 0, 99), new[] { reInstalled[0], reInstalled[1] with { HighestSequence = 101 } }).Count != 0)
            throw new Exception("MW3-RE anti-downgrade sequence was bypassed.");

        var trial = Path.Combine(Path.GetTempPath(), "CC mw3re online checks " + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(trial);
        try
        {
            var game = Path.Combine(trial, "Game");
            var legacyApp = Path.Combine(trial, "LegacyApp");
            var unmarkedApp = Path.Combine(trial, "UnmarkedReApp");
            var reApp = Path.Combine(trial, "ReApp");
            var data = Path.Combine(trial, "Data");
            Directory.CreateDirectory(game); Directory.CreateDirectory(legacyApp);
            Directory.CreateDirectory(unmarkedApp); Directory.CreateDirectory(reApp);
            File.WriteAllText(Path.Combine(game, "MECH3.EXE"), "authored-original-fixture");
            WriteMw3ReBundled(unmarkedApp, null);
            WriteMw3ReBundled(reApp, "1.0.73");
            foreach (var app in new[] { legacyApp, unmarkedApp, reApp })
                File.WriteAllBytes(Path.Combine(app, "update-trust.json"), JsonSerializer.SerializeToUtf8Bytes(trust, Json));
            File.WriteAllBytes(Path.Combine(legacyApp, "online-updates.json"), JsonSerializer.SerializeToUtf8Bytes(reConfig, Json));
            File.WriteAllBytes(Path.Combine(unmarkedApp, "online-updates.json"), JsonSerializer.SerializeToUtf8Bytes(reConfig, Json));
            File.WriteAllBytes(Path.Combine(reApp, "online-updates.json"), JsonSerializer.SerializeToUtf8Bytes(baseConfig, Json));

            if (OnlineUpdateService.InstalledRuntimeVersion(reApp, data, bundled: false) != "1.0.73" ||
                OnlineUpdateService.InstalledRuntimeVersion(reApp, data, bundled: true) != "1.0.73")
                throw new Exception("InstalledRuntimeVersion did not return numeric version for marked MW3-RE.");

            var feeds = new Dictionary<string, byte[]> { [legacyUrl] = Sign(legacyDoc), [reUrl] = Sign(reDoc) };
            StubUpdateHandler NewHandler() => new(uri => feeds[uri.AbsoluteUri]);

            // Legacy install ignores Mw3ReCatalogUrl and stays on legacy feed.
            using (var legacyService = new OnlineUpdateService(legacyApp, game, data, NewHandler()))
            {
                if (legacyService.ActiveCatalogUrl != legacyUrl) throw new Exception("Legacy install selected MW3-RE feed.");
                legacyService.CheckAsync().GetAwaiter().GetResult();
                if (!legacyService.Available.Any(p => p.Release.ProductId == GameCatalog.Mw3 && p.Release.Contract == "mw3-local-runtime-v1"))
                    throw new Exception("Legacy install did not discover legacy runtime.");
            }
            // Unmarked RE install stays on legacy feed and offers launcher-only.
            using (var unmarkedService = new OnlineUpdateService(unmarkedApp, game, data, NewHandler()))
            {
                if (unmarkedService.ActiveCatalogUrl != legacyUrl) throw new Exception("Unmarked MW3-RE install selected MW3-RE feed.");
                unmarkedService.CheckAsync().GetAwaiter().GetResult();
                if (unmarkedService.Available.Any(p => p.Release.ProductId == GameCatalog.Mw3) ||
                    !unmarkedService.Available.Any(p => p.Release.ProductId == GameCatalog.LauncherId))
                    throw new Exception("Unmarked MW3-RE install should offer launcher-only updates.");
            }
            // Marked RE without Mw3ReCatalogUrl stays on legacy feed (seq 20), offers launcher-only, never legacy runtime.
            using (var preFeedRe = new OnlineUpdateService(reApp, game, data, NewHandler()))
            {
                if (preFeedRe.ActiveCatalogUrl != legacyUrl) throw new Exception("RE install without Mw3ReCatalogUrl changed feed.");
                preFeedRe.CheckAsync().GetAwaiter().GetResult();
                if (preFeedRe.Available.Any(p => p.Release.ProductId == GameCatalog.Mw3) ||
                    !preFeedRe.Available.Any(p => p.Release.ProductId == GameCatalog.LauncherId))
                    throw new Exception("RE install on legacy feed must offer launcher-only updates.");
            }

            // Transition RE app to Mw3ReCatalogUrl: sequence must strictly increase across feeds.
            File.WriteAllBytes(Path.Combine(reApp, "online-updates.json"), JsonSerializer.SerializeToUtf8Bytes(reConfig, Json));
            feeds[reUrl] = Sign(reDoc with { Sequence = 19 });
            using (var seqRe = new OnlineUpdateService(reApp, game, data, NewHandler()))
            {
                if (seqRe.ActiveCatalogUrl != reUrl) throw new Exception("Eligible RE install did not select MW3-RE feed.");
                Reject(() => seqRe.CheckAsync().GetAwaiter().GetResult());
                feeds[reUrl] = Sign(reDoc with { Sequence = 20 });
                Reject(() => seqRe.CheckAsync().GetAwaiter().GetResult());
                // Wrong contract on RE feed is never offered to RE.
                feeds[reUrl] = Sign(reDoc with { Sequence = 21, Releases = new[] { legacyRuntime, launcher99 } });
                seqRe.CheckAsync().GetAwaiter().GetResult();
                if (seqRe.Available.Any(p => p.Release.ProductId == GameCatalog.Mw3))
                    throw new Exception("Legacy runtime on RE feed was offered to MW3-RE.");
                feeds[reUrl] = Sign(reDoc with { Sequence = 22 });
                seqRe.CheckAsync().GetAwaiter().GetResult();
                if (!seqRe.Available.Any(p => p.Release.ProductId == GameCatalog.Mw3 && p.Release.Contract == Mw3ReUpdateLayout.PreparationContract))
                    throw new Exception("Eligible RE install did not discover MW3-RE runtime.");
            }

            // Pending launcher restart across legacy -> RE feed preserves completion evidence and clears stale runtime request.
            var currentVer = typeof(OnlineUpdateService).Assembly.GetName().Version!.ToString(3);
            var launcherUpdates = new LauncherUpdates(reApp, trust, data);
            var stage = Path.Combine(launcherUpdates.Store, "feed-transition-fixture");
            Directory.CreateDirectory(stage);
            var job = Path.Combine(stage, "job.json");
            File.WriteAllText(job, "{}");
            var resultFile = Path.Combine(stage, "result.txt");
            File.WriteAllText(resultFile, "Core Critical updated to " + currentVer);
            var seqFile = Path.Combine(launcherUpdates.Store, "installed-sequence.json");
            File.WriteAllText(seqFile, JsonSerializer.Serialize(100L));
            var launcherManifest = new LauncherUpdateManifest(1, GameCatalog.LauncherId, "launcher-inno-v1", currentVer, 100, "1.0.27", 500, pin, new(450, pin));
            var launcherMetaBytes = Sign(launcherManifest);
            var metaFile = Path.Combine(stage, "update.ccupdate");
            File.WriteAllBytes(metaFile, launcherMetaBytes);
            var completedLauncher = MakeRelease(GameCatalog.LauncherId, currentVer, 100, "1.0.27", "launcher-inno-v1") with
            {
                Metadata = new("https://updates.example.test/launcher/" + currentVer + "/" + currentVer + ".ccupdate",
                    currentVer + ".ccupdate", launcherMetaBytes.Length, Convert.ToHexString(SHA256.HashData(launcherMetaBytes)).ToLowerInvariant())
            };
            var oldMixedCatalog = legacyDoc with { Sequence = 10, Releases = new[] { completedLauncher, legacyRuntime } };
            string rePendingFile;
            using (var s = new OnlineUpdateService(reApp, game, data, NewHandler())) rePendingFile = s.PendingFile;
            var appPath = Path.TrimEndingDirectorySeparator(Path.GetFullPath(reApp));
            File.WriteAllBytes(rePendingFile, JsonSerializer.SerializeToUtf8Bytes(
                new PendingOnlineUpdates(1, appPath, "playtest", Convert.ToBase64String(Sign(oldMixedCatalog)),
                    new[] { GameCatalog.LauncherId, GameCatalog.Mw3 }, job), Json));
            using (var transitioned = new OnlineUpdateService(reApp, game, data, NewHandler()))
            {
                if (!transitioned.HasPending) throw new Exception("Remaining game entry disappeared before recheck.");
                Reject(() => transitioned.InstallAsync(null, CancellationToken.None).GetAwaiter().GetResult());
                if (transitioned.HasPending) throw new Exception("Stale legacy runtime request was not cleared after feed change.");
                if (File.ReadAllText(resultFile) != "Core Critical updated to " + currentVer ||
                    !File.Exists(metaFile) || !File.Exists(seqFile))
                    throw new Exception("Clearing stale runtime request lost launcher completion evidence.");
            }
            // Pending launcher-only restart across feeds reconciles cleanly.
            File.WriteAllBytes(rePendingFile, JsonSerializer.SerializeToUtf8Bytes(
                new PendingOnlineUpdates(1, appPath, "playtest", Convert.ToBase64String(Sign(oldMixedCatalog with { Releases = new[] { completedLauncher } })),
                    new[] { GameCatalog.LauncherId }, job), Json));
            using (var launcherOnlyRestart = new OnlineUpdateService(reApp, game, data, NewHandler()))
                if (launcherOnlyRestart.HasPending) throw new Exception("Pending launcher-only restart across feeds did not reconcile.");

            // Rollback of feed (removing Mw3ReCatalogUrl) clears stale pending RE runtime request on resume.
            File.WriteAllBytes(rePendingFile, JsonSerializer.SerializeToUtf8Bytes(
                new PendingOnlineUpdates(1, appPath, "playtest", Convert.ToBase64String(Sign(reDoc with { Sequence = 22 })),
                    new[] { GameCatalog.Mw3 }, null), Json));
            File.WriteAllBytes(Path.Combine(reApp, "online-updates.json"), JsonSerializer.SerializeToUtf8Bytes(baseConfig, Json));
            feeds[legacyUrl] = Sign(legacyDoc with { Sequence = 23 });
            using (var rolledBackFeed = new OnlineUpdateService(reApp, game, data, NewHandler()))
            {
                Reject(() => rolledBackFeed.DownloadAsync(null, null, CancellationToken.None).GetAwaiter().GetResult());
                if (rolledBackFeed.HasPending) throw new Exception("Stale RE runtime request survived feed rollback.");
            }

            // Runtime rollback retains sequence watermark so rolled-back RE sequence is not re-offered.
            File.WriteAllBytes(Path.Combine(reApp, "online-updates.json"), JsonSerializer.SerializeToUtf8Bytes(reConfig, Json));
            var reStore = new RuntimeUpdates(reApp, trust, data).Store;
            Directory.CreateDirectory(reStore);
            File.WriteAllBytes(Path.Combine(reStore, "selection.json"),
                JsonSerializer.SerializeToUtf8Bytes(new RuntimeUpdateState(null, "2.0.1", 101), Json));
            feeds[reUrl] = Sign(reDoc with { Sequence = 24 });
            using (var afterRollback = new OnlineUpdateService(reApp, game, data, NewHandler()))
            {
                afterRollback.CheckAsync().GetAwaiter().GetResult();
                if (afterRollback.Available.Any(p => p.Release.ProductId == GameCatalog.Mw3))
                    throw new Exception("Rolled-back MW3-RE runtime sequence was re-offered.");
                feeds[reUrl] = Sign(reDoc with { Sequence = 25, Releases = new[] { reRuntime with { Version = "2.0.2", DisplayVersion = "2.0.2", NumericVersion = "2.0.2", Sequence = 102,
                    Metadata = reRuntime.Metadata with { Url = "https://updates.example.test/mw3/2.0.2/2.0.2.mw3update", Filename = "2.0.2.mw3update" },
                    Payload = reRuntime.Payload with { Url = "https://updates.example.test/mw3/2.0.2/2.0.2.zip", Filename = "2.0.2.zip" } }, launcher99 } });
                afterRollback.CheckAsync().GetAwaiter().GetResult();
                if (!afterRollback.Available.Any(p => p.Release.ProductId == GameCatalog.Mw3 && p.Release.Version == "2.0.2"))
                    throw new Exception("Newer MW3-RE runtime sequence was not offered after rollback.");
            }
        }
        finally { Directory.Delete(trial, true); }
    }
}
