using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using MW3RemasterLauncher.Core;

static class PackStorageChecks
{
    internal sealed class CaptureProgress(Action<PackInstallProgress> callback) : IProgress<PackInstallProgress>
    {
        public void Report(PackInstallProgress value) => callback(value);
    }
    public static void Run()
    {
        var root = Path.Combine(Path.GetTempPath(), "MW3 pack checks " + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var manager = new PackManager(root, entryTicks: new PackEntryTicks(root, gameIsRunning: () => false));
            var archive = Path.Combine(root, "authored.mw3pack");
            void Build(string id = "test.mech", string member = "payload/mesh.bin", bool corrupt = false, int schema = 2,
                string version = "1.0.0", bool scenery = false, bool badSceneryRegistry = false)
            {
                var content = Encoding.UTF8.GetBytes("authored mesh");
                var registry = Encoding.UTF8.GetBytes("""{"schema_version":2,"payload_profile":"prepared-native-v1","models":[{"environment":{"MW34_ORION_MESH":"payload/mesh.bin"}}]}""");
                var profile = scenery ? "prepared-scenery-v1" : "prepared-native-v1";
                var registryPath = scenery ? "scenery/scenery.json" : "models/models.json";
                if (scenery)
                {
                    registry = badSceneryRegistry
                        ? Encoding.UTF8.GetBytes("""{"version":1,"placements":[],"resources":[]}""")
                        : JsonSerializer.SerializeToUtf8Bytes(new {
                            version = 1,
                            archive = new { member = "zbd/c1/gamez.zbd", bytes = 11412064,
                                sha256 = "552fd635bb6ee506c4d0aa85299bb672c3e4aa79e1cdb3f0b0a0d7f6f98fd64f" },
                            resources = new[] { new { mesh = member, textures = member } },
                            placements = new[] {
                                new { root = 6045, roles = Enumerable.Range(0, 11)
                                    .Select(role => new { node = 6048 + role, slot = role == 1 ? 65536 : 605 + role, resource = 0 }) },
                                new { root = 6079, roles = Enumerable.Range(0, 11)
                                    .Select(role => new { node = 6082 + role, slot = 605 + role, resource = 0 }) },
                            },
                        });
                }
                var files = new Dictionary<string, object>();
                foreach (var (name, bytes) in new[] { (member, content), (registryPath, registry) })
                    files[name] = new { bytes = bytes.Length, sha256 = corrupt && name == member ? new string('0', 64) : Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant() };
                using var zip = ZipFile.Open(archive, ZipArchiveMode.Create);
                void Write(string name, byte[] bytes) { using var stream = zip.CreateEntry(name).Open(); stream.Write(bytes); }
                Write("pack.json", JsonSerializer.SerializeToUtf8Bytes(new { schema_version = schema, id, version, name = "Authored fixture", game_id = "mw3", native_payload = new { profile, registry = registryPath, path_base = "pack-root" }, files }));
                Write(member, content);
                Write(registryPath, registry);
            }
            void Reject(Action action)
            {
                try { action(); }
                catch (InvalidDataException) { return; }
                throw new Exception("Invalid pack was accepted.");
            }
            Build();
            var progress = new List<PackInstallProgress>();
            var installed = manager.InstallPack(archive, progress: new CaptureProgress(value =>
            {
                progress.Add(value);
                if (value.IsComplete && !File.Exists(Path.Combine(manager.ModsRoot, "test.mech", "payload", "mesh.bin")))
                    throw new Exception("Installation reached 100% before activation.");
            }));
            long workBytes;
            using (var zip = ZipFile.OpenRead(archive))
                workBytes = zip.Entries.Sum(entry => entry.Length) +
                    zip.Entries.Where(entry => entry.FullName != "pack.json").Sum(entry => entry.Length);
            if (progress.Count < 3 || !progress[^1].IsComplete || progress[^1].Percent != 100 ||
                progress[^1].CompletedBytes != workBytes || progress[^1].TotalBytes != workBytes ||
                progress.Take(progress.Count - 1).Any(value => value.IsComplete || value.Percent >= 100) ||
                progress.Zip(progress.Skip(1)).Any(pair => pair.Second.CompletedBytes < pair.First.CompletedBytes))
                throw new Exception("Asset progress did not account for extraction, verification and activation.");
            var physicalRoot = PackStorage.CanonicalPackRoot(installed.DirectoryPath);
            if (PackStorage.ReadManifest(Path.Combine(physicalRoot, "pack.json")).Id != installed.Id ||
                !File.ReadAllBytes(Path.Combine(physicalRoot, "payload/mesh.bin")).SequenceEqual(Encoding.UTF8.GetBytes("authored mesh")))
                throw new Exception("Physical pack handoff selected a different installed payload.");
            var installedPayload = Path.Combine(installed.DirectoryPath, "payload/mesh.bin");
            if (!File.Exists(installedPayload)) throw new Exception("Pack payload not installed");
            foreach (var bad in new[] { "../escape", "C:/escape", "//host/share", "payload/mesh.bin:stream", "payload/CON.bin", "payload/COM\u00b9.bin",
                "payload/LPT\u00b2.bin", "payload/a. /b", "payload/../escape", "payload\\escape" })
            {
                File.Delete(archive); Build(member: bad);
                Reject(() => manager.InstallPack(archive));
                if (!File.Exists(installedPayload)) throw new Exception("Failed update removed working version");
            }
            File.Delete(archive); Build(id: "../outside"); Reject(() => manager.InstallPack(archive));
            File.Delete(archive); Build(corrupt: true);
            progress.Clear();
            Reject(() => manager.InstallPack(archive, progress: new CaptureProgress(progress.Add)));
            if (progress.Any(value => value.IsComplete || value.Percent >= 100) || !File.Exists(installedPayload))
                throw new Exception("Failed asset verification reported completion or damaged the installed pack.");
            File.Delete(archive); Build(schema: 3); Reject(() => manager.InstallPack(archive));
            File.Delete(archive); Build();
            using (var zip = ZipFile.Open(archive, ZipArchiveMode.Update))
            { using var stream = zip.CreateEntry("PAYLOAD/MESH.BIN").Open(); stream.WriteByte(0); }
            Reject(() => manager.InstallPack(archive));
            File.Delete(archive); Build();
            manager.InstallPack(archive);
            var updated = manager.Packs.Single();
            manager.RollbackPack(updated);
            if (!File.Exists(installedPayload)) throw new Exception("Rollback lost installed content");
            // Reject links and undeclared members before touching an installed version.
            File.Delete(archive); Build();
            using (var zip = ZipFile.Open(archive, ZipArchiveMode.Update))
                zip.GetEntry("payload/mesh.bin")!.ExternalAttributes = unchecked((int)0xA1FF0000);
            Reject(() => manager.InstallPack(archive));
            File.Delete(archive); Build();
            using (var zip = ZipFile.Open(archive, ZipArchiveMode.Update))
            { using var stream = zip.CreateEntry("undeclared.txt").Open(); stream.WriteByte(0); }
            Reject(() => manager.InstallPack(archive));
            File.Delete(archive); Build();
            var truncated = File.ReadAllBytes(archive); File.WriteAllBytes(archive, truncated[..^12]);
            Reject(() => manager.InstallPack(archive));
            File.Delete(archive); Build();
            // A loose archive must never overwrite an installed version on refresh.
            var loose = Path.Combine(manager.ModsRoot, "stale.zip"); File.Copy(archive, loose);
            File.WriteAllText(installedPayload, "keep installed");
            manager.RefreshPacks(new());
            if (File.ReadAllText(installedPayload) != "keep installed" || manager.GetActivePackIds().Count != 0)
                throw new Exception("Refresh mutated installed content or selection");
            Reject(() => manager.UninstallPack(new PackManifest { Id = "test.mech", DirectoryPath = root }));
            manager.UninstallPack(manager.Packs.Single());
            manager.RefreshPacks(new());
            if (manager.Packs.Count != 0) throw new Exception("Uninstalled pack was restored");
            // Recover an interrupted activation without trusting its ID from metadata.
            File.Delete(archive); Build(); installed = manager.InstallPack(archive);
            Directory.Move(installed.DirectoryPath, Path.Combine(manager.ModsRoot, ".rollback-test.mech"));
            manager.RefreshPacks(new() { "test.mech" });
            if (manager.GetActivePackDirectories().Count != 1) throw new Exception("Interrupted update not recovered");
            File.Delete(archive);
            Build(version: "1.1.0");
            Reject(() => PackStorage.Install(manager.ModsRoot, archive,
                expectation: new("test.other", "1.1.0")));
            Reject(() => PackStorage.Install(manager.ModsRoot, archive,
                expectation: new("test.mech", "1.2.0")));
            PackStorage.Install(manager.ModsRoot, archive, expectation: new("test.mech", "1.1.0"));
            manager.RefreshPacks(new() { "test.mech" });
            if (manager.Packs.Single().Version != "1.1.0" || manager.GetActivePackIds().Single() != "test.mech" ||
                PackStorage.ReadManifest(Path.Combine(manager.ModsRoot, ".rollback-test.mech", "pack.json")).Version != "1.0.0")
            {
                throw new Exception("Online upgrade did not preserve one selected pack and a rollback.");
            }
            Reject(() => PackStorage.Install(manager.ModsRoot, archive,
                expectation: new("test.mech", "1.1.0.0")));
            File.Delete(archive);
            Build(version: "1.0.0");
            Reject(() => PackStorage.Install(manager.ModsRoot, archive,
                expectation: new("test.mech", "1.0.0")));
            File.Delete(archive);
            Build(version: "1.2");
            Reject(() => PackStorage.Install(manager.ModsRoot, archive,
                expectation: new("test.mech", "1.2.0")));
            File.Delete(archive);
            Build(id: "test.uninstalled", version: "1.1.0");
            Reject(() => PackStorage.Install(manager.ModsRoot, archive,
                expectation: new("test.uninstalled", "1.1.0")));
            manager.RefreshPacks(new() { "test.mech" });
            if (manager.Packs.Single().Version != "1.1.0")
            {
                throw new Exception("A rejected online upgrade changed the installed version.");
            }
            File.Delete(archive);
            Build(id: "test.scenery", scenery: true, badSceneryRegistry: true);
            Reject(() => manager.InstallPack(archive));
            File.Delete(archive);
            Build(id: "test.scenery", scenery: true);
            var scenery = manager.InstallPack(archive);
            var payload = scenery.NativePayload ?? throw new Exception("Scenery pack lost its native profile.");
            Reject(() => RuntimeContentCapabilities.Require(new(), payload, scenery.Id));
            var compatible = System.Text.Json.Nodes.JsonNode.Parse(
                """{"content_capabilities":{"scenery-replacements":[1]}}""")!.AsObject();
            RuntimeContentCapabilities.Require(compatible, payload, scenery.Id);
            manager.RefreshPacks(new() { "test.scenery" });
            if (manager.GetActivePackIds().Single() != "test.scenery")
                throw new Exception("Installed scenery pack was not selectable.");
            manager.RefreshPacks(new());
            if (manager.GetActivePackIds().Count != 0)
                throw new Exception("Disabled scenery pack stayed active.");

            // Thor visual muzzle capability: version 1 for prepared-native-v1 with explicit host support only.
            var thorPayload = new NativePackPayload
            {
                Profile = "prepared-native-v1",
                RequiredCapabilities = new Dictionary<string, int>(StringComparer.Ordinal)
                {
                    ["thor-visual-muzzle"] = 1,
                },
            };
            var thorHost = System.Text.Json.Nodes.JsonNode.Parse(
                """{"content_capabilities":{"prepared-mechs":[1],"thor-visual-muzzle":[1]}}""")!.AsObject();
            RuntimeContentCapabilities.Require(thorHost, thorPayload, "test.thor");
            foreach (var badHostJson in new[]
            {
                "{}",
                """{"content_capabilities":{}}""",
                """{"content_capabilities":{"prepared-mechs":[1]}}""",
                """{"content_capabilities":{"prepared-mechs":[1],"thor-visual-muzzle":[2]}}""",
                """{"content_capabilities":{"prepared-mechs":[1],"thor-visual-muzzle":[true]}}""",
            })
            {
                var badHost = System.Text.Json.Nodes.JsonNode.Parse(badHostJson)!.AsObject();
                Reject(() => RuntimeContentCapabilities.Require(badHost, thorPayload, "test.thor"));
            }
            var broadHost = System.Text.Json.Nodes.JsonNode.Parse(
                """{"content_capabilities":{"prepared-mechs":[1],"ui-artwork":[1],"thor-visual-muzzle":[1,2]}}""")!.AsObject();
            foreach (var badPayload in new[]
            {
                new NativePackPayload { Profile = "prepared-ui-v1", RequiredCapabilities = new() { ["thor-visual-muzzle"] = 1 } },
                new NativePackPayload { Profile = "prepared-native-v1", RequiredCapabilities = new() { ["thor-visual-muzzle"] = 2 } },
                new NativePackPayload { Profile = "prepared-native-v1", RequiredCapabilities = new() { ["thor-visual-muzzle"] = 0 } },
                new NativePackPayload { Profile = "prepared-native-v1", RequiredCapabilities = new() { ["unknown-capability"] = 1 } },
            })
                Reject(() => RuntimeContentCapabilities.Require(broadHost, badPayload, "test.thor.bad"));

            Console.WriteLine("Pack install, online upgrade, rejection, preservation, disable, uninstall and recovery checks passed.");
        }
        finally { PackStorage.DeleteOwnedTree(root); }
        PackStoreChecks.Run();
    }
}
