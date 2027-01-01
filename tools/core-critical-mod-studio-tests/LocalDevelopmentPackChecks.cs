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

        /// <summary>In-process checks: bridge flags, install through the real launcher transaction.</summary>
        public static async Task CheckAsync(string root)
        {
            Require(await RunP10RegressionsAsync(root) == 0, "Studio development regressions failed.");
            // The export guard: when this process has the donor import feature off, a local
            // development export refuses before touching any source or bridge.
            if (!DonorImportFeature.Enabled)
            {
                var fixture = LauncherFixture(root, "guard");
                var exports = new PackExports(null!, new BridgeClient("bridge.py",
                    (_, _, _) => throw new Exception("Guarded export reached the bridge.")),
                    fixture.Layout, fixture.Data);
                await ExpectAsync<InvalidOperationException>(
                    () => exports.ExportAsync(localModStudioDevelopment: true),
                    "A local development export ran while the donor import feature is disabled.");
                Require(exports.CheckedExport is null, "Guarded export retained a checked run.");
            }

            // Bridge argument forwarding for both pack commands.
            {
                var calls = new List<IReadOnlyList<string>>();
                var bridge = new BridgeClient("bridge path.py", (arguments, _, _) =>
                {
                    calls.Add(arguments);
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["archive"] = Path.Combine(root, "out", "a.mw3pack"),
                        ["pack"] = Path.Combine(root, "out", "a.mw3pack"),
                        ["message"] = "checked"
                    });
                });
                var source = Path.Combine(root, "src");
                var output = Path.Combine(root, "out");
                var runtime = Path.Combine(root, "rt", "mw3.exe");
                var stock = Path.Combine(root, "stock");
                await bridge.BuildPackAsync(source, output, runtime, stock, CancellationToken.None, localModStudio: true);
                await bridge.CheckPackAsync(Path.Combine(output, "a.mw3pack"), runtime, stock, CancellationToken.None, localModStudio: true);
                await bridge.BuildPackAsync(source, output, runtime, stock);
                await bridge.CheckPackAsync(Path.Combine(output, "a.mw3pack"), runtime, stock);
                Require(calls.Count == 4, "Bridge pack calls were lost.");
                Require(calls[0].Contains("--local-mod-studio") && calls[1].Contains("--local-mod-studio"),
                    "The development context was not forwarded on build-pack and check-pack.");
                Require(!calls[2].Contains("--local-mod-studio") && !calls[3].Contains("--local-mod-studio"),
                    "An ordinary pack command carried --local-mod-studio.");
                Require(calls[0][3] == "build-pack" && calls[1][3] == "check-pack", "Pack command order changed.");
            }

            // A checked development export installs through the real PackManager transaction.
            {
                var fixture = LauncherFixture(root, "install");
                var settings = LauncherSettingsSnapshot.Load(fixture.Data);
                var exportDirectory = Folder(root, "install-export");
                var archive = BuildArchive(Path.Combine(exportDirectory, "studio-dev.mw3pack"),
                    "studio-dev", "0.0.0", "studio build one");
                var export = CheckedExport(exportDirectory, archive, development: true);
                var calls = new List<IReadOnlyList<string>>();
                var checker = RecordingChecker(calls);
                var process = new StudioProcess();
                var completion = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
                var launched = false;
                var service = new InstallAndTest(fixture.Layout, fixture.Data, checker,
                    loadInputs: () => LauncherSettingsSnapshot.Resolve(settings, fixture.Layout, fixture.Data),
                    runningGames: () => Array.Empty<int>(),
                    createInstaller: (data, library) => new InstallAndTest.LauncherPackInstaller(new PackManager(data,
                        entryTicks: new PackEntryTicks(data, gameIsRunning: () => false), packLibraryRoot: library)),
                    launch: (_, _, _, _) => { launched = true; return new StudioLaunch(process, completion.Task); });
                var result = await service.InstallAsync(export);
                Require(result.Launched && launched, "Development install did not launch the session.");
                Require(calls.Count == 1 && calls[0].Contains("--local-mod-studio"),
                    "Install did not re-check the development export with the development context.");
                var mods = Path.Combine(fixture.Data, "mods");
                var packDirectory = Path.Combine(mods, "studio-dev");
                Require(result.InstalledPack.DirectoryPath == packDirectory
                    && File.Exists(Path.Combine(packDirectory, "mod", "mod.txt")),
                    "Development pack was not installed into the resolved library.");
                var receipt = Path.Combine(mods, LocalStudioDevelopment.FolderName, "studio-dev.json");
                Require(File.Exists(receipt), "The launcher receipt was not written beside the pack.");
                var parsed = LocalStudioDevelopment.Read(mods, "studio-dev");
                Require(parsed != null && parsed.ArchiveSha256 == export.Sha256
                    && parsed.RuntimeSha256 == Sha256File(fixture.Runtime),
                    "The receipt does not bind the checked archive and tested runtime.");
                var manager = new PackManager(fixture.Data,
                    entryTicks: new PackEntryTicks(fixture.Data, gameIsRunning: () => false));
                manager.RefreshPacks();
                Require(manager.DiscoveryErrors.Count == 0
                    && manager.Packs.Single(pack => pack.Id == "studio-dev").IsLocalStudioDevelopment,
                    "The installed development pack was not admitted at discovery.");
                completion.SetResult(0);
                await result.SessionObservation!;
            }

            // The archive changing after the check is refused.
            {
                var fixture = LauncherFixture(root, "tamper");
                var settings = LauncherSettingsSnapshot.Load(fixture.Data);
                var exportDirectory = Folder(root, "tamper-export");
                var archive = BuildArchive(Path.Combine(exportDirectory, "studio-dev.mw3pack"),
                    "studio-dev", "0.0.0", "tamper target");
                var export = CheckedExport(exportDirectory, archive, development: true);
                var calls = new List<IReadOnlyList<string>>();
                var checker = RecordingChecker(calls, _ => File.AppendAllText(export.Archive, "changed after check"));
                var service = new InstallAndTest(fixture.Layout, fixture.Data, checker,
                    loadInputs: () => LauncherSettingsSnapshot.Resolve(settings, fixture.Layout, fixture.Data),
                    runningGames: () => Array.Empty<int>(),
                    createInstaller: (_, _) => { throw new Exception("Tampered archive created an installer."); });
                await ExpectAsync<InvalidDataException>(() => service.InstallAsync(export),
                    "An archive changed after the check was installed.");
                Require(!Directory.Exists(Path.Combine(fixture.Data, "mods", "studio-dev")),
                    "Tampered archive left an installed pack.");
            }

            // An ordinary (non-development) export never sends the flag, and a reserved archive
            // without the development context is refused by the ordinary launcher path.
            {
                var fixture = LauncherFixture(root, "ordinary");
                var settings = LauncherSettingsSnapshot.Load(fixture.Data);
                var exportDirectory = Folder(root, "ordinary-export");
                var releaseArchive = BuildArchive(Path.Combine(exportDirectory, "studio-rel.mw3pack"),
                    "studio-rel", "1.0.0", "release build");
                var release = CheckedExport(exportDirectory, releaseArchive, development: false);
                var calls = new List<IReadOnlyList<string>>();
                var checker = RecordingChecker(calls);
                var process = new StudioProcess();
                var completion = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);
                var service = new InstallAndTest(fixture.Layout, fixture.Data, checker,
                    loadInputs: () => LauncherSettingsSnapshot.Resolve(settings, fixture.Layout, fixture.Data),
                    runningGames: () => Array.Empty<int>(),
                    createInstaller: (data, library) => new InstallAndTest.LauncherPackInstaller(new PackManager(data,
                        entryTicks: new PackEntryTicks(data, gameIsRunning: () => false), packLibraryRoot: library)),
                    launch: (_, _, _, _) => new StudioLaunch(process, completion.Task));
                var result = await service.InstallAsync(release);
                Require(result.Launched && calls.Count == 1 && !calls[0].Contains("--local-mod-studio"),
                    "An ordinary export sent --local-mod-studio or skipped its check.");
                Require(!File.Exists(Path.Combine(fixture.Data, "mods", LocalStudioDevelopment.FolderName, "studio-rel.json")),
                    "An ordinary install wrote a development receipt.");
                completion.SetResult(0);
                await result.SessionObservation!;

                // The same reserved archive without the development export is refused ordinarily.
                var devArchive = BuildArchive(Path.Combine(exportDirectory, "studio-dev.mw3pack"),
                    "studio-dev", "0.0.0", "local test build");
                var devExport = CheckedExport(exportDirectory, devArchive, development: false);
                calls.Clear();
                await ExpectAsync<InvalidDataException>(() => service.InstallAsync(devExport),
                    "Studio installed a reserved local build without the development context.");
                try { await service.InstallAsync(devExport); }
                catch (InvalidDataException error)
                {
                    Require(error.Message.Contains(PackCheck.ReservedEngineVersionCode)
                        && error.Message.Contains("local Mod Studio test build")
                        && error.Message.Contains("your own Mod Studio"),
                        "Ordinary refusal lost its code or guidance: " + error.Message);
                }
                Require(!File.Exists(Path.Combine(fixture.Data, "mods", LocalStudioDevelopment.FolderName, "studio-dev.json")),
                    "Refused ordinary install wrote a receipt.");
            }

            // A test installer that does not implement the development path gets a clear refusal.
            {
                var fixture = LauncherFixture(root, "default-installer");
                var settings = LauncherSettingsSnapshot.Load(fixture.Data);
                var exportDirectory = Folder(root, "default-export");
                var archive = BuildArchive(Path.Combine(exportDirectory, "studio-dev.mw3pack"),
                    "studio-dev", "0.0.0", "default installer target");
                var export = CheckedExport(exportDirectory, archive, development: true);
                var installer = new StudioInstaller();
                var service = new InstallAndTest(fixture.Layout, fixture.Data, RecordingChecker(new List<IReadOnlyList<string>>()),
                    loadInputs: () => LauncherSettingsSnapshot.Resolve(settings, fixture.Layout, fixture.Data),
                    runningGames: () => Array.Empty<int>(),
                    createInstaller: (_, _) => installer,
                    launch: (_, _, _, _) => throw new Exception("Refused install launched."));
                await ExpectAsync<InvalidDataException>(() => service.InstallAsync(export),
                    "The default installer accepted a development request.");
            }
        }

        /// <summary>
        /// Child-process probe: with the donor import feature enabled in the child, the export
        /// forwards --local-mod-studio on build-pack and check-pack. Program.cs owns the probe
        /// itself because it reuses the export fixture helpers.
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
        }
}
