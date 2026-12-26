using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

static class RuntimeUpdateChecks
{
    private static readonly JsonSerializerOptions Json = new() { PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower };
    private static UpdateFile Pin(string path) => new(new FileInfo(path).Length, Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(path))));

    // A process fixture exercises the preparation protocol; these files are authored text, not a game runtime.
    public static async Task GenerateFixture(string[] arguments)
    {
        string Arg(string name) => arguments[Array.IndexOf(arguments, name) + 1];
        var version = Arg("--version");
        if (version == "fail") { Environment.ExitCode = 7; return; }
        if (version == "cancel") await Task.Delay(TimeSpan.FromSeconds(30));
        var stagedRuntime = Path.Combine(Environment.CurrentDirectory, "Runtime");
        if (Directory.Exists(stagedRuntime) && File.Exists(Path.Combine(stagedRuntime, "runtime.json")))
        {
            CopyTree(stagedRuntime, Arg("--output"));
            return;
        }
        WriteRuntime(Arg("--output"));
        if (version == "invalid") File.AppendAllText(Path.Combine(Arg("--output"), "host.exe"), "corrupt");
    }

    private static void CopyTree(string source, string destination)
    {
        Directory.CreateDirectory(destination);
        foreach (var file in Directory.GetFiles(source, "*", SearchOption.AllDirectories))
        {
            var target = Path.Combine(destination, Path.GetRelativePath(source, file));
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            File.Copy(file, target, true);
        }
    }

    private static void WriteRuntime(string root)
    {
        Directory.CreateDirectory(root);
        // Authored executable-format fixture, never executed as a game.
        File.Copy(Path.Combine(AppContext.BaseDirectory, "LauncherChecks.exe"), Path.Combine(root, "host.exe"), true);
        File.WriteAllText(Path.Combine(root, "coordinator.py"), "authored coordinator fixture");
        File.WriteAllText(Path.Combine(root, "python.exe"), "authored interpreter path fixture");
        var host = Pin(Path.Combine(root, "host.exe"));
        File.WriteAllText(Path.Combine(root, "profile.json"), JsonSerializer.Serialize(new
        {
            native = new { installation_layout = 1, executable = "@runtime/host.exe", executable_sha256 = host.Sha256,
                runtime_environment = new { MW34_SEED = "host", MW34_STARTUP = "loader" } }
        }));
        var files = new[] { "host.exe", "coordinator.py", "python.exe", "profile.json" }.ToDictionary(n => n, n => Pin(Path.Combine(root, n)));
        File.WriteAllText(Path.Combine(root, "runtime.json"), JsonSerializer.Serialize(new
        { schema_version = 1, profile = "profile.json", coordinator = "coordinator.py", python = "python.exe", files }, Json));
    }

    public static async Task Run()
    {
        var trial = Path.Combine(Path.GetTempPath(), "MW3-update-checks-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(trial);
        try
        {
            var app = Path.Combine(trial, "App");
            var data = Path.Combine(trial, "UserData");
            var game = Path.Combine(trial, "OriginalGame");
            Directory.CreateDirectory(app); Directory.CreateDirectory(game);
            File.WriteAllText(Path.Combine(game, "MECH3.EXE"), "AUTHORED original input fixture");
            WriteRuntime(Path.Combine(app, "Runtime"));
            using var rsa = RSA.Create(3072);
            var trust = new RuntimeUpdateTrust("", new() { ["fixture"] = rsa.ExportSubjectPublicKeyInfoPem() });
            var updates = new RuntimeUpdates(app, trust, data);
            var archive = Path.Combine(trial, "source-tools.zip");
            var toolFiles = new Dictionary<string, UpdateFile>();
            // The test apphost needs its own managed dependencies; the fixture mode runs before all checks.
            using (var zip = ZipFile.Open(archive, ZipArchiveMode.Create))
                foreach (var file in Directory.GetFiles(AppContext.BaseDirectory).Where(p =>
                    p.EndsWith(".dll", StringComparison.OrdinalIgnoreCase) || p.EndsWith(".json", StringComparison.OrdinalIgnoreCase) ||
                    Path.GetFileName(p).Equals("LauncherChecks.exe", StringComparison.OrdinalIgnoreCase)))
                {
                    var name = Path.GetFileName(file);
                    zip.CreateEntryFromFile(file, name);
                    toolFiles[name] = Pin(file);
                }
            var package = Pin(archive);
            var manifest = new RuntimeUpdateManifest(1, "v1", 1, "1.0.0", "mw3-local-runtime-v1", "", package.Bytes, package.Sha256,
                "LauncherChecks.exe", toolFiles, new() { ["MECH3.EXE"] = Pin(Path.Combine(game, "MECH3.EXE")) });
            byte[] Sign(RuntimeUpdateManifest value)
            {
                var payload = JsonSerializer.SerializeToUtf8Bytes(value, Json);
                return JsonSerializer.SerializeToUtf8Bytes(new { key_id = "fixture", payload = Convert.ToBase64String(payload),
                    signature = Convert.ToBase64String(rsa.SignData(payload, HashAlgorithmName.SHA256, RSASignaturePadding.Pss)) });
            }
            var signer = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "../../../../mw3-remaster-launcher/sign_runtime_update.ps1"));
            if (!File.Exists(signer))
                signer = Path.GetFullPath("tools/mw3-remaster-launcher/sign_runtime_update.ps1");
            if (!File.Exists(signer)) throw new Exception("Missing release signing tool.");
            var privateKey = Path.Combine(trial, "fixture-private-key.pem");
            var manifestFile = Path.Combine(trial, "manifest.json");
            var envelopeFile = Path.Combine(trial, "signed.mw3update");
            File.WriteAllText(privateKey, rsa.ExportPkcs8PrivateKeyPem());
            File.WriteAllText(manifestFile, JsonSerializer.Serialize(manifest, Json));
            var signInfo = new System.Diagnostics.ProcessStartInfo("pwsh") { UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true };
            foreach (var value in new[] { "-NoProfile", "-File", signer, "-Manifest", manifestFile, "-SigningKey", privateKey,
                "-KeyId", "fixture", "-OutputFile", envelopeFile }) signInfo.ArgumentList.Add(value);
            using (var signing = System.Diagnostics.Process.Start(signInfo)!)
            {
                var signingOut = signing.StandardOutput.ReadToEndAsync();
                var signingError = signing.StandardError.ReadToEndAsync();
                await signing.WaitForExitAsync();
                await Task.WhenAll(signingOut, signingError);
                if (signing.ExitCode != 0) throw new Exception("Release signing tool failed: " + signingError.Result);
            }
            updates.Verify(File.ReadAllBytes(envelopeFile));
            async Task Reject(Func<Task> operation)
            {
                try { await operation(); }
                catch (Exception error) when (error is IOException or InvalidDataException or CryptographicException or OperationCanceledException) { return; }
                throw new Exception("Invalid runtime update was accepted.");
            }
            void RejectEnvelope(byte[] envelope) => Reject(() => { updates.Verify(envelope); return Task.CompletedTask; }).GetAwaiter().GetResult();
            var tampered = JsonNode.Parse(Sign(manifest))!;
            tampered["payload"] = Convert.ToBase64String(Encoding.UTF8.GetBytes("{}"));
            RejectEnvelope(Encoding.UTF8.GetBytes(tampered.ToJsonString()));
            tampered = JsonNode.Parse(Sign(manifest))!; tampered["key_id"] = "unknown";
            RejectEnvelope(Encoding.UTF8.GetBytes(tampered.ToJsonString()));
            RejectEnvelope(Sign(manifest with { MinimumLauncherVersion = "999.0.0" }));
            RejectEnvelope(Sign(manifest with { PreparationContract = "unknown-service" }));
            RejectEnvelope(Sign(manifest with { PreparationContract = "mw3-source-runtime-v2" })); // incomplete original-input set
            RejectEnvelope(Sign(manifest with { Files = new() { ["../escape.exe"] = package } }));
            RejectEnvelope(Sign(manifest with { PackageUrl = "http://example.invalid/update.zip" }));
            await Reject(() => updates.PrepareAsync(updates.Verify(Sign(manifest with { PackageSha256 = new string('0', 64) })), game, archive));
            var extraArchive = Path.Combine(trial, "extra-entry.zip");
            using (var zip = ZipFile.Open(extraArchive, ZipArchiveMode.Create))
            using (var writer = new StreamWriter(zip.CreateEntry("../escape.txt").Open())) writer.Write("authored traversal fixture");
            var extraPin = Pin(extraArchive);
            await Reject(() => updates.PrepareAsync(updates.Verify(Sign(manifest with
            { PackageBytes = extraPin.Bytes, PackageSha256 = extraPin.Sha256 })), game, extraArchive));
            if (File.Exists(Path.Combine(trial, "escape.txt"))) throw new Exception("Update archive escaped staging.");
            var original = File.ReadAllText(Path.Combine(game, "MECH3.EXE"));
            File.AppendAllText(Path.Combine(game, "MECH3.EXE"), "bad");
            await Reject(() => updates.PrepareAsync(updates.Verify(Sign(manifest)), game, archive));
            File.WriteAllText(Path.Combine(game, "MECH3.EXE"), original);
            foreach (var version in new[] { "fail", "invalid" })
            {
                await Reject(() => updates.PrepareAsync(updates.Verify(Sign(manifest with { Version = version })), game, archive));
                if (updates.State().Active != null) throw new Exception("Failed preparation changed the selected runtime.");
            }
            var cancelledUpdate = updates.Verify(Sign(manifest with { Version = "cancel" }));
            using (var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(2)))
                await Reject(() => updates.PrepareAsync(cancelledUpdate, game, archive, cancellation: cancellation.Token));
            var cancelledWork = Path.Combine(updates.Store, ".preparing-" + cancelledUpdate.ManifestSha256[..24]);
            var cachedArchive = Pin(Path.Combine(cancelledWork, "source-tools.zip"));
            using (var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(2)))
                await Reject(() => updates.PrepareAsync(cancelledUpdate, game, archive, cancellation: cancellation.Token));
            if (Pin(Path.Combine(cancelledWork, "source-tools.zip")) != cachedArchive ||
                Directory.GetFiles(cancelledWork, "prepare-*.stdout.log").Length != 2)
                throw new Exception("Interrupted preparation did not retain its verified tools and separate attempt logs.");
            var unexpectedTool = Path.Combine(cancelledWork, "tools", "unregistered.dll");
            File.WriteAllText(unexpectedTool, "authored unregistered tool fixture");
            await Reject(() => updates.PrepareAsync(cancelledUpdate, game, archive));
            File.Delete(unexpectedTool);
            // Mutation of a caller-visible dictionary must not change the signed tool/input instructions.
            var verified = updates.Verify(Sign(manifest));
            verified.Manifest.Files["unexpected.txt"] = package;
            await updates.PrepareAsync(verified, game, archive);
            if (updates.State().Active != "v1" || NativeRuntimeLayout.FindInstalled(app, data)!.Root != Path.Combine(updates.Store, "versions", "v1"))
                throw new Exception("Prepared runtime was not selected by installed game discovery.");
            var bundledPath = Path.Combine(app, "Runtime", "runtime.json");
            var bundledBytes = File.ReadAllBytes(bundledPath);
            var bundledManifest = JsonNode.Parse(bundledBytes)!;
            bundledManifest["supersedes_runtime_versions"] = new JsonArray("older-release");
            File.WriteAllText(bundledPath, bundledManifest.ToJsonString());
            if (RuntimeUpdates.SelectedRoot(app, data) == null)
                throw new Exception("A future runtime update was hidden by an installer.");
            bundledManifest["supersedes_runtime_versions"] = new JsonArray("v1");
            File.WriteAllText(bundledPath, bundledManifest.ToJsonString());
            if (NativeRuntimeLayout.FindInstalled(app, data)!.Root != Path.Combine(app, "Runtime") || updates.State().Active != "v1")
                throw new Exception("Full installer did not supersede only the retired runtime without deleting its selection.");
            File.WriteAllBytes(bundledPath, bundledBytes);
            var selectionFile = Path.Combine(updates.Store, "selection.json");
            // Model power loss between directory publication and pointer activation.
            File.Delete(selectionFile);
            await updates.PrepareAsync(updates.Verify(Sign(manifest)), game, archive);
            if (updates.State().Active != "v1") throw new Exception("Interrupted activation could not resume.");
            var selectionBytes = File.ReadAllBytes(selectionFile);
            updates.Rollback();
            if (updates.State().Active != null || NativeRuntimeLayout.FindInstalled(app, data)!.Root != Path.Combine(app, "Runtime"))
                throw new Exception("Rollback to the included runtime failed.");
            File.WriteAllBytes(selectionFile, selectionBytes);
            await Reject(() => updates.PrepareAsync(updates.Verify(Sign(manifest)), game, archive));
            await updates.PrepareAsync(updates.Verify(Sign(manifest with { Version = "v2", Sequence = 2 })), game, archive);
            updates.Rollback();
            if (updates.State().Active != "v1" || updates.State().HighestSequence != 2) throw new Exception("Rollback lost update downgrade protection.");
            File.AppendAllText(Path.Combine(updates.Store, "versions", "v2", "host.exe"), "bad");
            await Reject(() => { updates.Rollback(); return Task.CompletedTask; });
            if (updates.State().Active != "v1") throw new Exception("Corrupt rollback target was selected.");
            using (var locked = new FileStream(Path.Combine(updates.Store, ".update-lock"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
                await Reject(() => updates.PrepareAsync(updates.Verify(Sign(manifest with { Version = "v3", Sequence = 3 })), game, archive));
            if (File.ReadAllText(Path.Combine(game, "MECH3.EXE")) != original) throw new Exception("Original input changed.");
            Console.WriteLine("Signed runtime update checks passed: real preparation child process, activation/discovery, tampering, unknown keys/services, source integrity, failed output, cancellation, downgrade rejection, rollback and locking. Authored fixtures only; no gameplay credit.");
            await RunMw3ReChecks();
        }
        finally { Directory.Delete(trial, true); }
    }

    private static void WriteMw3ReRuntime(string root, string? versionMarker, string? markerOverride = null)
    {
        if (Directory.Exists(root)) Directory.Delete(root, true);
        Directory.CreateDirectory(Path.Combine(root, "bin"));
        File.Copy(Path.Combine(AppContext.BaseDirectory, "LauncherChecks.exe"), Path.Combine(root, "bin", "mw3.exe"), true);
        File.WriteAllText(Path.Combine(root, "profile.json"),
            """{"schema_version":1,"engine":"mw3-re","purpose":"planning-defaults","options":{"renderer":"vulkan-wsi","width":1280,"height":720,"aa":"fxaa","af":16,"window_mode":"windowed","render_thread":true,"lighting":"off"}}""");
        var dependencies = new List<string>();
        var pinnedNames = new List<string> { "bin/mw3.exe", "profile.json" };
        if (versionMarker != null)
        {
            Directory.CreateDirectory(Path.Combine(root, "metadata"));
            File.WriteAllBytes(Path.Combine(root, "metadata", "runtime-version.txt"),
                Encoding.ASCII.GetBytes(markerOverride ?? versionMarker));
            dependencies.Add(Mw3ReUpdateLayout.RuntimeVersionMarker);
            pinnedNames.Add(Mw3ReUpdateLayout.RuntimeVersionMarker);
        }
        var files = new JsonObject();
        foreach (var relative in pinnedNames)
        {
            var pin = Pin(Path.Combine(root, relative));
            files[relative] = new JsonObject { ["bytes"] = pin.Bytes, ["sha256"] = pin.Sha256 };
        }
        var descriptor = new JsonObject
        {
            ["schema_version"] = 2,
            ["engine"] = "mw3-re",
            ["roles"] = new JsonObject { ["executable"] = "bin/mw3.exe", ["profile"] = "profile.json" },
            ["dependencies"] = new JsonArray(dependencies.Select(item => (JsonNode)JsonValue.Create(item)!).ToArray()),
            ["files"] = files,
            ["provenance"] = new JsonObject
            {
                ["source_commit"] = new string('a', 40),
                ["build_id"] = "authored-mw3-re-" + (versionMarker ?? "premarker"),
                ["builder"] = "fixture"
            },
            ["capabilities"] = new JsonObject()
        };
        File.WriteAllText(Path.Combine(root, "runtime.json"), GameRunner.SerializeLaunchProfile(descriptor));
    }

    private static async Task RunMw3ReChecks()
    {
        var trial = Path.Combine(Path.GetTempPath(), "MW3-re-update-checks-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(trial);
        try
        {
            var app = Path.Combine(trial, "App");
            var legacyApp = Path.Combine(trial, "LegacyApp");
            var data = Path.Combine(trial, "UserData");
            var game = Path.Combine(trial, "OriginalGame");
            Directory.CreateDirectory(app);
            Directory.CreateDirectory(legacyApp);
            Directory.CreateDirectory(game);
            Directory.CreateDirectory(Path.Combine(app, "Planner"));
            Directory.CreateDirectory(Path.Combine(app, "Tools", "PlannerPython"));
            File.WriteAllText(Path.Combine(app, "Planner", "mw3_re_launch.py"), "# authored planner fixture");
            File.WriteAllText(Path.Combine(game, "MECH3.EXE"), "AUTHORED original input fixture");
            WriteMw3ReRuntime(Path.Combine(app, NativeGameRunner.RuntimeFolder), "1.0.73");
            WriteRuntime(Path.Combine(legacyApp, "Runtime"));

            using var rsa = RSA.Create(3072);
            var trust = new RuntimeUpdateTrust("", new() { ["fixture"] = rsa.ExportSubjectPublicKeyInfoPem() });
            var trustJson = JsonSerializer.Serialize(trust, Json);
            File.WriteAllText(Path.Combine(app, "update-trust.json"), trustJson);
            File.WriteAllText(Path.Combine(legacyApp, "update-trust.json"), trustJson);

            byte[] Sign(RuntimeUpdateManifest value)
            {
                var payload = JsonSerializer.SerializeToUtf8Bytes(value, Json);
                return JsonSerializer.SerializeToUtf8Bytes(new
                {
                    key_id = "fixture",
                    payload = Convert.ToBase64String(payload),
                    signature = Convert.ToBase64String(rsa.SignData(payload, HashAlgorithmName.SHA256, RSASignaturePadding.Pss))
                });
            }

            (string Archive, RuntimeUpdateManifest Manifest) BuildPackage(string version, long sequence,
                string minimumLauncher = "1.0.73", string? markerOverride = null)
            {
                var stage = Path.Combine(trial, "stage-" + version + "-" + sequence + "-" + Guid.NewGuid().ToString("N")[..8]);
                var stagedRuntime = Path.Combine(stage, "Runtime");
                WriteMw3ReRuntime(stagedRuntime, version, markerOverride);
                var archivePath = Path.Combine(stage, "mw3-re-update.zip");
                var files = new Dictionary<string, UpdateFile>();
                using (var zip = ZipFile.Open(archivePath, ZipArchiveMode.Create))
                {
                    foreach (var file in Directory.GetFiles(AppContext.BaseDirectory).Where(p =>
                        p.EndsWith(".dll", StringComparison.OrdinalIgnoreCase) || p.EndsWith(".json", StringComparison.OrdinalIgnoreCase) ||
                        Path.GetFileName(p).Equals("LauncherChecks.exe", StringComparison.OrdinalIgnoreCase)))
                    {
                        var name = Path.GetFileName(file).Equals("LauncherChecks.exe", StringComparison.OrdinalIgnoreCase)
                            ? Mw3ReUpdateLayout.PreparerName : Path.GetFileName(file);
                        zip.CreateEntryFromFile(file, name);
                        files[name] = Pin(file);
                    }
                    foreach (var file in Directory.GetFiles(stagedRuntime, "*", SearchOption.AllDirectories))
                    {
                        var relative = "Runtime/" + Path.GetRelativePath(stagedRuntime, file).Replace('\\', '/');
                        zip.CreateEntryFromFile(file, relative);
                        files[relative] = Pin(file);
                    }
                }
                var package = Pin(archivePath);
                var manifest = new RuntimeUpdateManifest(1, version, sequence, minimumLauncher,
                    Mw3ReUpdateLayout.PreparationContract, "", package.Bytes, package.Sha256,
                    Mw3ReUpdateLayout.PreparerName, files,
                    new() { ["MECH3.EXE"] = Pin(Path.Combine(game, "MECH3.EXE")) });
                return (archivePath, manifest);
            }

            async Task Reject(Func<Task> operation)
            {
                try { await operation(); }
                catch (Exception error) when (error is IOException or InvalidDataException or InvalidOperationException or CryptographicException)
                { return; }
                throw new Exception("Invalid MW3-RE update operation was accepted.");
            }

            var updates = new RuntimeUpdates(app, trust, data);
            var legacyUpdates = new RuntimeUpdates(legacyApp, trust, data);
            if (!updates.Store.EndsWith(Path.DirectorySeparatorChar + "mw3-re", StringComparison.OrdinalIgnoreCase))
                throw new Exception("MW3-RE updates did not use an isolated mw3-re store.");

            var pkg74 = BuildPackage("1.0.74", 1);
            var pkg75 = BuildPackage("1.0.75", 2);

            // Wrong-engine and contract validation rejections.
            await Reject(() => { legacyUpdates.Verify(Sign(pkg74.Manifest)); return Task.CompletedTask; });
            await Reject(() => { updates.Verify(Sign(pkg74.Manifest with { PreparationContract = "mw3-local-runtime-v1" })); return Task.CompletedTask; });
            await Reject(() => { updates.Verify(Sign(pkg74.Manifest with { PreparationContract = "mw3-source-runtime-v2" })); return Task.CompletedTask; });
            await Reject(() => { updates.Verify(Sign(pkg74.Manifest with { MinimumLauncherVersion = "1.0.72" })); return Task.CompletedTask; });
            await Reject(() => { updates.Verify(Sign(pkg74.Manifest with { MinimumLauncherVersion = "999.0.0" })); return Task.CompletedTask; });
            await Reject(() => { updates.Verify(Sign(pkg74.Manifest with { Version = "v1" })); return Task.CompletedTask; });
            await Reject(() => { updates.Verify(Sign(pkg74.Manifest with { Preparer = "Other.exe" })); return Task.CompletedTask; });
            var extraInputs = new Dictionary<string, UpdateFile>(pkg74.Manifest.OriginalInputs)
            {
                ["MECH3MSG.DLL"] = pkg74.Manifest.OriginalInputs["MECH3.EXE"]
            };
            await Reject(() => { updates.Verify(Sign(pkg74.Manifest with { OriginalInputs = extraInputs })); return Task.CompletedTask; });

            // Downgrade against bundled 1.0.73 and mismatched version marker in archive rejected.
            var pkg73 = BuildPackage("1.0.73", 1);
            await Reject(() => updates.PrepareAsync(updates.Verify(Sign(pkg73.Manifest)), game, pkg73.Archive));
            var pkgBadMarker = BuildPackage("1.0.74", 1, markerOverride: "1.0.99");
            await Reject(() => updates.PrepareAsync(updates.Verify(Sign(pkgBadMarker.Manifest)), game, pkgBadMarker.Archive));

            // Install and activate 1.0.74.
            var verified74 = updates.Verify(Sign(pkg74.Manifest));
            await updates.PrepareAsync(verified74, game, pkg74.Archive);
            var selected74 = RuntimeUpdates.SelectedRoot(app, data)
                ?? throw new Exception("MW3-RE 1.0.74 was not selected.");
            var runner = new NativeGameRunner(app, data);
            if (!string.Equals(Path.GetFullPath(runner.FindRuntimeRoot() ?? ""), Path.GetFullPath(selected74), StringComparison.OrdinalIgnoreCase))
                throw new Exception("NativeGameRunner did not resolve active MW3-RE 1.0.74.");
            if (File.Exists(Path.Combine(selected74, ".prepared-update.json")) ||
                !File.Exists(Mw3ReUpdateLayout.EnvelopePath(updates.Store, "1.0.74")))
                throw new Exception("MW3-RE signed envelope must stay outside the runtime payload.");
            if (!OnlineUpdateService.InstalledRuntimeVersion(app, data, bundled: false).Contains("1.0.74", StringComparison.Ordinal) ||
                !OnlineUpdateService.InstalledRuntimeVersion(app, data, bundled: true).Contains("1.0.73", StringComparison.Ordinal))
                throw new Exception("OnlineUpdateService did not distinguish selected and bundled MW3-RE versions.");
            await Reject(() => { NativeRuntimeLayout.ReadRoot(selected74); return Task.CompletedTask; });

            // Tampering and unlisted file detection block selection without silent fallback.
            var exe74 = Path.Combine(selected74, "bin", "mw3.exe");
            var exe74Bytes = File.ReadAllBytes(exe74);
            File.AppendAllText(exe74, "tamper");
            await Reject(() => { runner.FindRuntimeRoot(); return Task.CompletedTask; });
            await Reject(() => { RuntimeUpdates.SelectedRoot(app, data); return Task.CompletedTask; });
            File.WriteAllBytes(exe74, exe74Bytes);
            var unlisted = Path.Combine(selected74, "unlisted.txt");
            File.WriteAllText(unlisted, "extra");
            await Reject(() => { runner.FindRuntimeRoot(); return Task.CompletedTask; });
            File.Delete(unlisted);

            // Interrupted activation (missing selection.json) resumes cleanly after full re-verification.
            var selectionFile = Path.Combine(updates.Store, "selection.json");
            File.Delete(selectionFile);
            await updates.PrepareAsync(updates.Verify(Sign(pkg74.Manifest)), game, pkg74.Archive);
            if (updates.State().Active != "1.0.74") throw new Exception("Interrupted MW3-RE activation did not resume.");

            // Tampered reuse is rejected before replacing selection.json.
            File.Delete(selectionFile);
            File.AppendAllText(exe74, "bad-reuse");
            await Reject(() => updates.PrepareAsync(updates.Verify(Sign(pkg74.Manifest)), game, pkg74.Archive));
            if (File.Exists(selectionFile)) throw new Exception("Tampered MW3-RE reuse wrote selection.json.");
            File.WriteAllBytes(exe74, exe74Bytes);
            await updates.PrepareAsync(updates.Verify(Sign(pkg74.Manifest)), game, pkg74.Archive);

            // Replay rejection and upgrade to 1.0.75.
            await Reject(() => updates.PrepareAsync(updates.Verify(Sign(pkg74.Manifest)), game, pkg74.Archive));
            await updates.PrepareAsync(updates.Verify(Sign(pkg75.Manifest)), game, pkg75.Archive);
            if (updates.State().Active != "1.0.75" || updates.State().Previous != "1.0.74" || updates.State().HighestSequence != 2)
                throw new Exception("MW3-RE upgrade to 1.0.75 did not record active/previous/sequence.");

            // Rollback with empty trust placeholder must read installed update-trust.json.
            new RuntimeUpdates(app, new("", new()), data).Rollback();
            if (updates.State().Active != "1.0.74" || updates.State().HighestSequence != 2)
                throw new Exception("MW3-RE rollback to 1.0.74 failed or lost sequence watermark.");

            // Tampered rollback target (1.0.75) must be rejected.
            var exe75 = Path.Combine(updates.Store, "versions", "1.0.75", "bin", "mw3.exe");
            var exe75Bytes = File.ReadAllBytes(exe75);
            File.AppendAllText(exe75, "corrupt-75");
            await Reject(() => { new RuntimeUpdates(app, new("", new()), data).Rollback(); return Task.CompletedTask; });
            if (updates.State().Active != "1.0.74") throw new Exception("Corrupt MW3-RE rollback target changed active selection.");
            File.WriteAllBytes(exe75, exe75Bytes);

            // Lock contention: GameUpdateGate blocks updates/rollback while ResolveForLaunch avoids recursive lock.
            using (var gate = GameUpdateGate.Acquire(data))
            {
                if (Mw3ReUpdateLayout.ResolveForLaunch(app, data).Version?.ToString() != "1.0.74")
                    throw new Exception("ResolveForLaunch failed while GameUpdateGate was held.");
                await Reject(() => updates.PrepareAsync(updates.Verify(Sign(pkg75.Manifest with { Sequence = 3 })), game, pkg75.Archive));
                await Reject(() => { updates.Rollback(); return Task.CompletedTask; });
            }

            // Newer full installer (1.0.76) supersedes active 1.0.74 under lock and preserves watermark.
            WriteMw3ReRuntime(Path.Combine(app, NativeGameRunner.RuntimeFolder), "1.0.76");
            var afterFullInstall = runner.FindRuntimeRoot()
                ?? throw new Exception("Newer bundled MW3-RE 1.0.76 was not selected.");
            if (!string.Equals(Path.GetFullPath(afterFullInstall),
                    Path.GetFullPath(Path.Combine(app, NativeGameRunner.RuntimeFolder)), StringComparison.OrdinalIgnoreCase) ||
                updates.State().Active != null || updates.State().HighestSequence != 2)
                throw new Exception("Newer full installer did not retire superseded MW3-RE selection while preserving watermark.");

            // Rollback to bundled NativePreview when Previous is null.
            var pkg77 = BuildPackage("1.0.77", 3);
            await updates.PrepareAsync(updates.Verify(Sign(pkg77.Manifest)), game, pkg77.Archive);
            new RuntimeUpdates(app, new("", new()), data).Rollback();
            if (updates.State().Active != null || updates.State().HighestSequence != 3 ||
                RuntimeUpdates.SelectedRoot(app, data) != null)
                throw new Exception("MW3-RE rollback to bundled NativePreview failed.");

            // Storage lock contention blocks mutation.
            using (var storageLock = new FileStream(Path.Combine(updates.Store, ".update-lock"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
                await Reject(() => updates.PrepareAsync(updates.Verify(Sign(pkg77.Manifest with { Version = "1.0.78", Sequence = 4 })), game, pkg77.Archive));

            Console.WriteLine("Signed MW3-RE runtime update checks passed: routing, floor, tampering, reuse, replay, lock contention, superseding, and rollback.");
        }
        finally { Directory.Delete(trial, true); }
    }
}
