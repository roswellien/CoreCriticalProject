using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

/// <summary>
/// Local Mod Studio development packs on the Studio side: the export passes the explicit
/// development context to the bridge, and InstallAndTest hands the checked export and
/// its digest to the launcher's receipt transaction. Authored fixtures only.
/// </summary>
internal static partial class LocalDevelopmentPackChecks
{
        private static void Require(bool condition, string message)
        {
            if (!condition) throw new Exception(message);
        }

        private static async Task ExpectAsync<T>(Func<Task> action, string message) where T : Exception
        {
            try { await action(); }
            catch (T) { return; }
            throw new Exception(message);
        }

        private static string Sha256Hex(byte[] bytes) =>
            Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

        private static string Sha256File(string path)
        {
            using var stream = File.OpenRead(path);
            return Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
        }

        private static string Folder(string root, string name)
        {
            var path = Path.Combine(root, name);
            Directory.CreateDirectory(path);
            return path;
        }

        /// <summary>A launcher input fixture: app/runtime, data with settings, stock with Mech3.exe.</summary>
        private static (ModStudioLayout Layout, string Data, string Stock, string Runtime) LauncherFixture(
            string root, string name)
        {
            var app = Folder(root, name + "-app");
            var data = Folder(root, name + "-data");
            var stock = Folder(root, name + "-stock");
            File.WriteAllText(Path.Combine(stock, "Mech3.exe"), "authored stock executable bytes");
            var runtimeRoot = Path.Combine(app, NativeGameRunner.RuntimeFolder);
            Directory.CreateDirectory(runtimeRoot);
            var runtime = Path.Combine(runtimeRoot, "mw3.exe");
            File.Copy(Environment.ProcessPath!, runtime);
            File.WriteAllText(Path.Combine(runtimeRoot, "profile.json"), "{}");
            var files = new JsonObject();
            foreach (var relative in new[] { "mw3.exe", "profile.json" })
            {
                var bytes = File.ReadAllBytes(Path.Combine(runtimeRoot, relative));
                files[relative] = new JsonObject { ["bytes"] = bytes.Length, ["sha256"] = Sha256Hex(bytes) };
            }
            var descriptor = new JsonObject
            {
                ["schema_version"] = 2, ["engine"] = "mw3-re",
                ["roles"] = new JsonObject { ["executable"] = "mw3.exe", ["profile"] = "profile.json" },
                ["dependencies"] = new JsonArray(), ["files"] = files,
                ["provenance"] = new JsonObject
                {
                    ["source_commit"] = new string('a', 40), ["build_id"] = "authored", ["builder"] = "tests"
                },
                ["capabilities"] = new JsonObject()
            };
            File.WriteAllText(Path.Combine(runtimeRoot, "runtime.json"), descriptor.ToJsonString());
            File.WriteAllText(Path.Combine(data, "settings.json"), new JsonObject
            {
                ["GamePath"] = Path.Combine(stock, "Mech3.exe"), ["ActivePacks"] = null
            }.ToJsonString());
            return (new ModStudioLayout(app, app, Environment.ProcessPath!, true), data, stock, runtime);
        }

        /// <summary>An authored schema 3 pack archive, valid except for its engine version.</summary>
        private static string BuildArchive(string path, string id, string? minEngineVersion, string payload)
        {
            if (File.Exists(path)) File.Delete(path);
            var modTxt = Encoding.UTF8.GetBytes("name=Studio dev\r\nmech=devmech tech=clan mass=70 class=heavy model=thor\r\n" + payload + "\r\n");
            var about = Encoding.UTF8.GetBytes("Authored development fixture.\r\n");
            var stripe = Encoding.UTF8.GetBytes("Example payload.\r\n");
            var files = new Dictionary<string, object>
            {
                ["mod/mod.txt"] = new { bytes = modTxt.Length, sha256 = Sha256Hex(modTxt) },
                ["mod/about_this_mod.txt"] = new { bytes = about.Length, sha256 = Sha256Hex(about) },
                ["stripe.bwtex"] = new { bytes = stripe.Length, sha256 = Sha256Hex(stripe) }
            };
            var manifest = new Dictionary<string, object?>
            {
                ["schema_version"] = 3,
                ["game_id"] = "mw3",
                ["id"] = id,
                ["name"] = "Authored Studio development fixture",
                ["version"] = "1.0.0",
                ["provides"] = new { skins = new[] { "Dev Stripe" } },
                ["gameplay"] = new { root = "mod" },
                ["visuals"] = new object[]
                {
                    new Dictionary<string, object>
                    {
                        ["target"] = "mech-model:thor",
                        ["kind"] = "skin",
                        ["name"] = "Dev Stripe",
                        ["files"] = new Dictionary<string, string> { ["textures"] = "stripe.bwtex" }
                    }
                },
                ["files"] = files
            };
            if (minEngineVersion != null) manifest["min_engine_version"] = minEngineVersion;
            using var zip = ZipFile.Open(path, ZipArchiveMode.Create);
            void Write(string name, byte[] bytes)
            {
                using var stream = zip.CreateEntry(name).Open();
                stream.Write(bytes);
            }
            Write("pack.json", JsonSerializer.SerializeToUtf8Bytes(manifest));
            Write("mod/mod.txt", modTxt);
            Write("mod/about_this_mod.txt", about);
            Write("stripe.bwtex", stripe);
            return path;
        }

        private static ExportRun CheckedExport(string directory, string archive, bool development) =>
            new(directory, archive, PackExports.HashArchive(archive), development);

        private static BridgeClient RecordingChecker(List<IReadOnlyList<string>> calls,
            Action<IReadOnlyList<string>>? duringCheck = null) =>
            new("studio-bridge.py", (arguments, _, _) =>
            {
                calls.Add(arguments);
                duringCheck?.Invoke(arguments);
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = true, ["pack"] = ArgValue(arguments, "--pack"), ["message"] = "checked"
                });
            });

        private static string? ArgValue(IReadOnlyList<string> arguments, string flag)
        {
            for (var index = 0; index < arguments.Count - 1; index++)
                if (arguments[index] == flag) return arguments[index + 1];
            return null;
        }

        /// <summary>Ordinary API compatibility and bare-flag refusal in the default-off process.</summary>
        public static async Task CheckAsync(string root)
        {
            Require(await RunP10RegressionsAsync(root) == 0, "Studio development regressions failed.");
            var fixture = LauncherFixture(root, "guard");
            var calls = new List<IReadOnlyList<string>>();
            var bridge = RecordingChecker(calls);
            var exports = new PackExports(null!, bridge, fixture.Layout, fixture.Data);
            var refused = false;
            try { await exports.ExportAsync(localModStudioDevelopment: true); }
            catch (Exception error) when (error is InvalidOperationException or InvalidDataException) { refused = true; }
            Require(refused && exports.CheckedExport is null && calls.Count == 0,
                "A bare development flag reached source staging or the bridge.");
            await ExpectAsync<InvalidDataException>(() => bridge.BuildPackAsync(root, Path.Combine(root, "output"),
                fixture.Runtime, fixture.Stock, localModStudio: true), "Bare bridge build flag was accepted.");
            await ExpectAsync<InvalidDataException>(() => bridge.CheckPackAsync(Path.Combine(root, "copied.mw3pack"),
                fixture.Runtime, fixture.Stock, localModStudio: true), "Bare bridge check flag was accepted.");
            Require(calls.Count == 0, "A refused development bridge call reached the child command.");

            // Ordinary checked exports retain the public constructor and ordinary install path.
            var output = Folder(root, "ordinary-export");
            var archive = BuildArchive(Path.Combine(output, "released.mw3pack"), "released-pack", "1.0.0", "ordinary");
            var export = CheckedExport(output, archive, development: false);
            using var cancellation = new CancellationTokenSource();
            var service = new InstallAndTest(fixture.Layout, fixture.Data, bridge,
                loadInputs: () => LauncherSettingsSnapshot.Resolve(fixture.Layout, fixture.Data),
                runningGames: () => Array.Empty<int>(),
                createInstaller: (data, library) => new InstallAndTest.LauncherPackInstaller(new PackManager(data,
                    entryTicks: new PackEntryTicks(data, gameIsRunning: () => false), packLibraryRoot: library)));
            var result = await service.InstallAsync(export, new CancelAfterInstallation(cancellation), cancellation: cancellation.Token);
            Require(result.Cancelled && !result.Launched && calls.Count == 1 && !calls[0].Contains("--local-mod-studio"),
                "Ordinary export installation changed its bridge context or launched during the check.");
            Require(!File.Exists(LocalStudioDevelopment.ReceiptPath(Path.Combine(fixture.Data, "mods"), "released-pack")),
                "An ordinary installation created a development receipt.");
            var reserved = BuildArchive(Path.Combine(output, "reserved.mw3pack"), "reserved-pack", "0.0.0", "ordinary refusal");
            await ExpectAsync<InvalidDataException>(() => service.InstallAsync(CheckedExport(output, reserved, false)),
                "An ordinary Studio install admitted a reserved archive.");
        }

        private sealed record PreparedFixture(ModStudioLayout Layout, string Data, string Stock, string Runtime,
            MechProject Project, LauncherInputs Inputs, string Input, string Report, DevelopmentPreparation Preparation,
            BridgeClient Bridge, PackExports Exports, List<IReadOnlyList<string>> Calls);

        private static PreparedFixture Prepared(string root, string name, Action<IReadOnlyList<string>>? duringCheck = null)
        {
            var launcher = LauncherFixture(root, name);
            var projectRoot = Folder(root, name + "-project");
            Directory.CreateDirectory(Path.Combine(projectRoot, "source", "payload"));
            File.WriteAllText(Path.Combine(projectRoot, "project.json"),
                """{"version":1,"model":"thor","lods":[{},{}]}""");
            File.WriteAllText(Path.Combine(projectRoot, "studio.json"), "{}");
            File.WriteAllText(Path.Combine(projectRoot, "source", "mech-source.json"), "{}");
            File.WriteAllText(Path.Combine(projectRoot, "source", "payload", "pack.json"), "{}");
            var input = Path.Combine(projectRoot, "input.bin");
            File.WriteAllText(input, "authored preparation input");
            var project = MechProject.Open(projectRoot);
            var preparationRoot = Folder(projectRoot, Path.Combine("build", "prepare-authored"));
            var source = Folder(preparationRoot, "source");
            var template = BuildArchive(Path.Combine(preparationRoot, "fixture.mw3pack"), "studio-dev", "0.0.0", "authored prepared build");
            ZipFile.ExtractToDirectory(template, Path.Combine(source, "payload"));
            File.WriteAllText(Path.Combine(source, "mech-source.json"), "{}");
            var inputs = LauncherSettingsSnapshot.Resolve(launcher.Layout, launcher.Data);
            var sourceFiles = new JsonObject();
            foreach (var path in Directory.GetFileSystemEntries(source, "*", SearchOption.AllDirectories))
            {
                var directory = Directory.Exists(path);
                sourceFiles[Path.GetRelativePath(source, path).Replace('\\', '/')] = Entry(path, directory);
            }
            var inputFiles = new JsonObject();
            foreach (var path in new[] { Path.Combine(projectRoot, "project.json"), Path.Combine(projectRoot, "studio.json"),
                launcher.Runtime, Path.Combine(launcher.Stock, "Mech3.exe"), input })
                inputFiles[Path.GetFullPath(path)] = Entry(path, false);
            var report = Path.Combine(preparationRoot, "report.json");
            File.WriteAllText(report, new JsonObject
            {
                ["version"] = 1, ["engine_mode"] = "development", ["project_root"] = projectRoot,
                ["runtime_path"] = launcher.Runtime, ["stock_root"] = launcher.Stock,
                ["source_files"] = sourceFiles, ["input_files"] = inputFiles
            }.ToJsonString());
            var preparation = DevelopmentPreparation.ReadVerified(project, report, Sha256File(report), inputs, [input]);
            var calls = new List<IReadOnlyList<string>>();
            var bridge = new BridgeClient("bridge.py", (arguments, _, _) =>
            {
                calls.Add(arguments);
                if (arguments[3] == "build-pack")
                {
                    var output = ArgValue(arguments, "--output")!;
                    Directory.CreateDirectory(output);
                    var archive = Path.Combine(output, "authored.mw3pack");
                    // The mocked builder packages the actual verified staged payload.
                    ZipFile.CreateFromDirectory(Path.Combine(ArgValue(arguments, "--source")!, "payload"), archive);
                    return Task.FromResult(new JsonObject { ["ok"] = true, ["archive"] = archive });
                }
                duringCheck?.Invoke(arguments);
                return Task.FromResult(new JsonObject { ["ok"] = true, ["pack"] = ArgValue(arguments, "--pack"), ["message"] = "checked" });
            });
            var exports = new PackExports(null!, bridge, launcher.Layout, launcher.Data, () => inputs);
            return new(launcher.Layout, launcher.Data, launcher.Stock, launcher.Runtime, project, inputs, input,
                report, preparation, bridge, exports, calls);

            static JsonObject Entry(string path, bool directory) => new()
            {
                ["directory"] = directory, ["bytes"] = directory ? 0 : new FileInfo(path).Length,
                ["sha256"] = directory ? "" : Sha256File(path)
            };
        }

        private static Task<ExportRun> Export(PreparedFixture fixture, Action<string>? status = null) =>
            fixture.Exports.ExportAsync(status: status, localModStudioDevelopment: true, preparation: fixture.Preparation);

        private static InstallAndTest Installer(PreparedFixture fixture, Action? starting = null, Action? creating = null) =>
            new(fixture.Layout, fixture.Data, fixture.Bridge, loadInputs: () => fixture.Inputs,
                runningGames: () => Array.Empty<int>(), createInstaller: (data, library) =>
                {
                    creating?.Invoke();
                    return new CoreCriticalModStudio.Sections.MechSection.WindowPackInstaller(new PackManager(data,
                        entryTicks: new PackEntryTicks(data, gameIsRunning: () => false), packLibraryRoot: library),
                        starting ?? (() => { }));
                });

        public static async Task<int> RunEvidenceProbeAsync(string root)
        {
            Require(DonorImportFeature.Enabled, "The evidence probe needs the process-local donor opt-in.");
            var passed = 0;
            await CopiedExportRefused(root);
            passed++;
            var basic = Prepared(root, "evidence-qualified");
            var export = await Export(basic);
            Require(basic.Calls.Count == 2 && basic.Calls.All(call => call.Contains("--local-mod-studio"))
                && basic.Calls[0][3] == "build-pack" && basic.Calls[1][3] == "check-pack",
                "Qualified export did not forward both development commands.");
            Require(export.PreparationReportPath == basic.Report && export.PreparationReportSha256 == Sha256File(basic.Report),
                "The checked export lost its preparation report binding.");
            passed++;
            await WindowInstallerDevelopment(root);
            passed++;
            foreach (var change in new[] { "report", "source", "staged-source", "input", "project", "dirty-project", "runtime", "stock", "archive", "clone", "copy", "superseded" })
            {
                var fixture = Prepared(root, "evidence-" + change);
                var checkedExport = await Export(fixture);
                switch (change)
                {
                    case "report": File.AppendAllText(fixture.Report, " "); break;
                    case "source": File.AppendAllText(Path.Combine(fixture.Preparation.SourceDirectory, "payload", "mod", "mod.txt"), "changed"); break;
                    case "staged-source": File.AppendAllText(Path.Combine(checkedExport.Directory, "source", "payload", "mod", "mod.txt"), "changed"); break;
                    case "input": File.AppendAllText(fixture.Input, "changed"); break;
                    case "project": File.AppendAllText(Path.Combine(fixture.Project.Folder, "project.json"), " "); break;
                    case "dirty-project": fixture.Project.Project["model"] = "changed"; break;
                    case "runtime": File.AppendAllText(fixture.Runtime, "changed"); break;
                    case "stock": File.AppendAllText(Path.Combine(fixture.Stock, "Mech3.exe"), "changed"); break;
                    case "archive": File.AppendAllText(checkedExport.Archive, "changed"); break;
                    case "clone": checkedExport = checkedExport with { }; break;
                    case "copy":
                        var copied = Path.Combine(root, "copied-checked.mw3pack");
                        File.Copy(checkedExport.Archive, copied);
                        checkedExport = checkedExport with { Archive = copied };
                        break;
                    case "superseded": await Export(fixture); break;
                }
                var callsBefore = fixture.Calls.Count;
                var refused = false;
                try { await Installer(fixture).InstallAsync(checkedExport); }
                catch (Exception error) when (error is InvalidDataException or InvalidOperationException or IOException) { refused = true; }
                Require(refused && fixture.Calls.Count == callsBefore && !Directory.Exists(Path.Combine(fixture.Data, "mods", "studio-dev")),
                    "Stale development " + change + " reached rechecking or installation.");
                passed++;
            }
            // The first check and the install-time check both revalidate after the child returns.
            foreach (var duringInstall in new[] { false, true })
            {
                PreparedFixture? changing = null;
                var mutate = false;
                changing = Prepared(root, "during-check-" + duringInstall, _ =>
                {
                    if (mutate) File.AppendAllText(changing!.Report, " ");
                });
                if (duringInstall)
                {
                    var current = await Export(changing);
                    mutate = true;
                    await ExpectAsync<InvalidDataException>(() => Installer(changing).InstallAsync(current),
                        "Preparation changed during install recheck was accepted.");
                    Require(!Directory.Exists(Path.Combine(changing.Data, "mods", "studio-dev")), "Failed recheck installed a pack.");
                }
                else
                {
                    mutate = true;
                    await ExpectAsync<InvalidDataException>(() => Export(changing), "Preparation changed during export check was accepted.");
                    Require(changing.Exports.CheckedExport is null, "Failed export retained checked evidence.");
                }
                passed++;
            }
            var beforeCheck = Prepared(root, "before-development-check");
            await ExpectAsync<InvalidDataException>(() => Export(beforeCheck, phase =>
            {
                if (phase == "Checking") File.AppendAllText(beforeCheck.Report, " ");
            }), "Development checking used a preparation changed immediately before the check.");
            Require(beforeCheck.Calls.Count == 1, "Stale preparation reached the first development check.");
            passed++;
            var beforeInstall = Prepared(root, "before-development-install");
            var installExport = await Export(beforeInstall);
            await ExpectAsync<InvalidDataException>(() => Installer(beforeInstall,
                creating: () => File.AppendAllText(beforeInstall.Report, " ")).InstallAsync(installExport),
                "Development installation used preparation changed after the recheck.");
            Require(beforeInstall.Calls.Count == 3 && !Directory.Exists(Path.Combine(beforeInstall.Data, "mods", "studio-dev")),
                "The final evidence guard did not stop installation.");
            passed++;
            foreach (var change in new[] { "mode", "project-root", "missing-input", "extra-source" })
            {
                var malformed = Prepared(root, "invalid-report-" + change);
                var report = JsonNode.Parse(File.ReadAllText(malformed.Report))!.AsObject();
                switch (change)
                {
                    case "mode": report["engine_mode"] = "release"; break;
                    case "project-root": report["project_root"] = root; break;
                    case "missing-input": report["input_files"]!.AsObject().Remove(malformed.Runtime); break;
                    case "extra-source": File.WriteAllText(Path.Combine(malformed.Preparation.SourceDirectory, "unlisted.bin"), "unlisted"); break;
                }
                File.WriteAllText(malformed.Report, report.ToJsonString());
                var refused = false;
                try { DevelopmentPreparation.ReadVerified(malformed.Project, malformed.Report, Sha256File(malformed.Report),
                    malformed.Inputs, [malformed.Input]); }
                catch (Exception error) when (error is InvalidDataException or IOException) { refused = true; }
                Require(refused, "Malformed preparation report was accepted: " + change);
                passed++;
            }
            var preexisting = Prepared(root, "preexisting-output");
            await ExpectAsync<InvalidDataException>(() => Export(preexisting, phase =>
            {
                if (phase != "Building") return;
                var run = Directory.GetDirectories(Path.Combine(preexisting.Project.Folder, "build"), "pack-*").Single();
                Directory.CreateDirectory(Path.Combine(run, "output"));
                File.Copy(Path.Combine(preexisting.Preparation.Directory, "fixture.mw3pack"), Path.Combine(run, "output", "copied.mw3pack"));
            }), "A preexisting copied archive was accepted as a fresh build.");
            Require(preexisting.Calls.Count == 0, "Preexisting build output reached the bridge.");
            passed++;
            // Even with the donor guard on, public flags and an export flag alone confer no evidence.
            var bare = Prepared(root, "bare-flags");
            await ExpectAsync<InvalidDataException>(() => bare.Exports.ExportAsync(localModStudioDevelopment: true), "Bare export flag was accepted.");
            await ExpectAsync<InvalidDataException>(() => bare.Bridge.BuildPackAsync(root, root, bare.Runtime, bare.Stock,
                localModStudio: true), "Bare build flag was accepted with guard enabled.");
            await ExpectAsync<InvalidDataException>(() => bare.Bridge.CheckPackAsync(export.Archive, bare.Runtime, bare.Stock,
                localModStudio: true), "Bare check flag was accepted with guard enabled.");
            Require(bare.Calls.Count == 0, "Bare flag reached a development bridge command.");
            passed++;
            Console.WriteLine(new JsonObject { ["ok"] = true, ["flags"] = basic.Calls.Count(call => call.Contains("--local-mod-studio")), ["export_flag"] = export.LocalModStudioDevelopment,
                ["passed"] = passed, ["failed"] = 0, ["skipped"] = 0 }.ToJsonString());
            return 0;
        }

        /// <summary>
        /// Child-process probe: with the donor import feature enabled in the child, the export
        /// verifies preparation freshness, forwarding and installation through the real window adapter.
        /// </summary>
        public static async Task ProbeAsync()
        {
            var executable = Environment.ProcessPath ?? throw new Exception("Missing check executable.");
            var client = new ContentToolClient(executable);
            var result = await client.RunAsync(["--local-development-export-probe"],
                timeout: TimeSpan.FromSeconds(120),
                environment: new Dictionary<string, string?>
                {
                    [DonorImportFeature.EnvironmentVariable] = "1"
                });
            Require(result["ok"]?.GetValue<bool>() == true,
                "Export probe failed: " + result.ToJsonString());
            Require(result["flags"]?.GetValue<int>() == 2,
                "The probe did not forward --local-mod-studio on both pack commands: " + result.ToJsonString());
            Require(result["export_flag"]?.GetValue<bool>() == true,
                "The checked export did not record the development context.");
            Require(result["passed"]?.GetValue<int>() == 25 && result["failed"]?.GetValue<int>() == 0
                && result["skipped"]?.GetValue<int>() == 0, "Evidence probe coverage changed: " + result.ToJsonString());
            Console.WriteLine("Development preparation evidence: " + result["passed"] + " passed, 0 failed, 0 skipped.");
        }
}
