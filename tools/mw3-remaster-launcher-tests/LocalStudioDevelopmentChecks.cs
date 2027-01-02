using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncherTests
{
    /// <summary>
    /// Local Mod Studio development packs in the launcher: the reserved 0.0.0 engine version,
    /// the receipt store, and the pack transaction (install, replace, rollback, uninstall) that
    /// keeps installed bytes and receipt matching. Authored fixtures only; no game data.
    /// </summary>
    public static partial class LocalStudioDevelopmentChecks
    {
        private static void Require(bool condition, string message)
        {
            if (!condition) throw new Exception(message);
        }

        private static void Expect<T>(Action action, string message) where T : Exception
        {
            try { action(); }
            catch (T) { return; }
            throw new Exception(message);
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

        private static string NewRoot(string name)
        {
            var root = Path.Combine(Path.GetTempPath(), "MW3LocalStudio-" + name + "-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            return root;
        }

        private static PackManager NewManager(string root) =>
            new(root, entryTicks: new PackEntryTicks(root, gameIsRunning: () => false));

        /// <summary>An authored schema 3 pack archive; valid except for its min_engine_version.</summary>
        private static string BuildArchive(string path, string id, string version, string? minEngineVersion,
            string payload, bool forgeLocalStudioField = false)
        {
            if (File.Exists(path)) File.Delete(path);
            var modTxt = Encoding.UTF8.GetBytes("name=Dev pack\r\nmech=devmech tech=clan mass=70 class=heavy model=thor\r\n" + payload + "\r\n");
            var about = Encoding.UTF8.GetBytes("Authored development fixture; no game file is included.\r\n");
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
                ["name"] = "Authored development fixture",
                ["version"] = version,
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
            // A pack can never grant the development context itself; the closed schema refuses it.
            if (forgeLocalStudioField) manifest["local_mod_studio"] = true;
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

        private static string WriteRuntime(string root, string name, string bytes)
        {
            var path = Path.Combine(root, name);
            File.WriteAllText(path, bytes);
            return path;
        }

        private static LocalStudioDevelopmentRequest RequestFor(string archive, string preparation,
            string runtimeExecutable, string runtimeVersion = "1.2.3-test")
        {
            return new LocalStudioDevelopmentRequest(Sha256File(archive), Path.GetFullPath(preparation),
                Sha256File(runtimeExecutable), runtimeVersion);
        }

        private static void InjectFault(string step) =>
            typeof(PackStorage).GetField("FaultInjection", BindingFlags.NonPublic | BindingFlags.Static)!
                .SetValue(null, new Func<string, bool>(actual => actual == step));

        private static void ClearFault() =>
            typeof(PackStorage).GetField("FaultInjection", BindingFlags.NonPublic | BindingFlags.Static)!
                .SetValue(null, null);

        /// <summary>
        /// After any crash, discovery must either list a reserved pack with a matching receipt
        /// or refuse it in DiscoveryErrors; an ordinary pack must be listed cleanly.
        /// </summary>
        private static void AssertConsistent(PackManager manager)
        {
            manager.RefreshPacks();
            foreach (var dir in Directory.GetDirectories(manager.ModsRoot))
            {
                var name = Path.GetFileName(dir);
                if (name.StartsWith('.')) continue;
                var manifestFile = Path.Combine(dir, "pack.json");
                if (!File.Exists(manifestFile)) continue;
                var listed = manager.Packs.Any(pack =>
                    string.Equals(pack.DirectoryPath, dir, StringComparison.OrdinalIgnoreCase));
                var reserved = false;
                try
                {
                    reserved = PackCheck.IsReservedEngineVersion(
                        PackStorage.ReadManifest(manifestFile, LocalModStudioDevelopment.Development).MinEngineVersion);
                }
                catch (InvalidDataException) { }
                if (reserved)
                {
                    if (listed)
                        Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, dir, out _, out var admitError),
                            "Listed development pack '" + name + "' lost its valid receipt: " + admitError);
                    else
                        Require(manager.DiscoveryErrors.Any(error =>
                                error.StartsWith(name + ":", StringComparison.Ordinal)),
                            "Refused development pack '" + name + "' is missing from discovery errors.");
                }
                else
                {
                    Require(listed, "Ordinary pack '" + name + "' was not listed after recovery.");
                    Require(manager.DiscoveryErrors.All(error => !error.StartsWith(name + ":", StringComparison.Ordinal)),
                        "Ordinary pack '" + name + "' has a discovery error.");
                }
            }
            var receiptFolder = LocalStudioDevelopment.Folder(manager.ModsRoot);
            if (Directory.Exists(receiptFolder))
                Require(Directory.GetFiles(receiptFolder, ".pending-*").Length == 0,
                    "A pending receipt survived recovery.");
        }

        private static string ModPayload(PackManager manager, string id) =>
            File.ReadAllText(Path.Combine(manager.ModsRoot, id, "mod", "mod.txt"));

        public static void Run()
        {
            Console.WriteLine("Running local Mod Studio development pack checks...");
            Require(RunP10Regressions() == 0, "Local development regressions failed.");
            ReservedVersionPolicy();
            BadHelperFilesBesideOrdinaryPack().Wait();
            UninstallRecoveryKeepsNewerRelease().Wait();
            StaleReceiptDoesNotBlockRelease().Wait();
            CorruptReceiptAllowsReinstall().Wait();
            OlderLauncherMovedTheFolders().Wait();
            OrdinaryInstallSkipsArchiveHash().Wait();
            CommittedInstallSurvivesJournalClearFailure().Wait();
            OrdinaryInstallRefusal().Wait();
            GoodLocalInstall().Wait();
            WrongArchiveDigest().Wait();
            ForgedManifestField().Wait();
            DevelopmentPathRejectsRelease().Wait();
            ChangedInstalledFile().Wait();
            ReceiptRefusals().Wait();
            RuntimeAdmission().Wait();
            DisableAndReEnable().Wait();
            ReleaseReplacesLocal().Wait();
            LocalReplacesRelease().Wait();
            UninstallRemovesReceipt().Wait();
            RollbackLocalToLocal().Wait();
            ProcessStoppedDuringRollback().Wait();
            FaultInjectionAtEveryStep().Wait();
            Console.WriteLine("All local Mod Studio development pack checks passed.");
        }

        private static void ReservedVersionPolicy()
        {
            // Version numbers, not text: every three-part spelling of zero is reserved.
            foreach (var spelling in new[] { "0.0.0", "00.0.0", "0.00.0", "0.0.00000", "000.000.00000" })
                Require(PackCheck.IsReservedEngineVersion(spelling), spelling + " must be reserved.");
            foreach (var fine in new[] { "0.0.1", "1.0.0", "10.0.0", "0.1.0" })
                Require(!PackCheck.IsReservedEngineVersion(fine), fine + " must not be reserved.");
            Require(!PackCheck.IsReservedEngineVersion(null), "null must not be reserved.");
            Require(!PackCheck.IsReservedEngineVersion("abc"), "malformed must not be reserved.");
            // Only an exact three-part zero triple is reserved: "0", "0.0" and "0.0.0.0"
            // are not. The manifest schema and the native reader's version pattern reject
            // those spellings as manifest-invalid before any reserved-value logic, and
            // tools/packs/check_pack.py now agrees with both.
            foreach (var notReserved in new[] { "0", "0.0", "0.0.0.0", "0.0.0.0.0" })
                Require(!PackCheck.IsReservedEngineVersion(notReserved), notReserved + " must not be reserved.");

            // The shared fixture reports only the reserved code ordinarily and is otherwise valid.
            var repoRoot = FindRepositoryRoot();
            var fixture = Path.Combine(repoRoot, "tests", "fixtures", "packs", "broken", "min-engine-version-reserved");
            var ordinary = PackCheck.CheckPack(fixture).Select(problem => problem.Code).ToArray();
            Require(ordinary.SequenceEqual(new[] { PackCheck.ReservedEngineVersionCode }),
                "Fixture ordinary codes: " + string.Join(", ", ordinary));
            var development = PackCheck.CheckPack(fixture, LocalModStudioDevelopment.Development);
            Require(development.Count == 0,
                "Fixture is not otherwise valid: " + string.Join("; ", development.Select(problem => problem.Line)));

            // A malformed version stays manifest-invalid, in both contexts.
            foreach (var context in new[] { LocalModStudioDevelopment.Ordinary, LocalModStudioDevelopment.Development })
            {
                var root = NewRoot("malformed");
                try
                {
                    var archive = BuildArchive(Path.Combine(root, "p.mw3pack"), "dev-pack", "1.0.0", "0.0.0\n", "v1");
                    var stage = Path.Combine(root, "stage");
                    ZipFile.ExtractToDirectory(archive, stage);
                    var codes = PackCheck.CheckPack(stage, context).Select(problem => problem.Code).ToArray();
                    Require(codes.SequenceEqual(new[] { "manifest-invalid" }),
                        "Trailing-newline version must be manifest-invalid in both contexts: " + string.Join(", ", codes));
                }
                finally { Directory.Delete(root, true); }
            }
        }

        /// <summary>
        /// One bad helper file in the receipt folder must not switch off every pack:
        /// recovery sets it aside (renamed, never deleted silently), refuses only its own
        /// pack id, and refresh still lists the ordinary pack beside every damaged state.
        /// </summary>
        private static async Task BadHelperFilesBesideOrdinaryPack()
        {
            var root = NewRoot("bad-helper-files");
            try
            {
                var manager = NewManager(root);
                var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
                var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
                var ordinary = BuildArchive(Path.Combine(root, "ordinary.mw3pack"), "ordinary-pack", "1.0.0", "1.0.0", "ordinary bytes");
                await manager.InstallPackAsync(ordinary);
                var dev = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "dev bytes");
                await manager.InstallLocalModStudioDevelopmentAsync(dev, RequestFor(dev, preparation, runtime));
                manager.RefreshPacks();
                Require(manager.Packs.Count == 2, "Fixture must list both packs before the damage.");

                var folder = LocalStudioDevelopment.Folder(manager.ModsRoot);

                // A zero-byte .rollback-*.json without its folder.
                var badRollback = Path.Combine(folder, ".rollback-orphan.json");
                File.WriteAllBytes(badRollback, Array.Empty<byte>());
                // An invalidly named *.json.
                var badName = Path.Combine(folder, "Bad Name!.json");
                File.WriteAllText(badName, "not json at all");
                // A journal whose pack folder has no pack.json.
                var ghost = Path.Combine(manager.ModsRoot, "ghost");
                Directory.CreateDirectory(ghost);
                var journal = Path.Combine(folder, ".transaction.json");
                File.WriteAllText(journal, JsonSerializer.Serialize(new
                {
                    Version = 1,
                    Operation = "install",
                    PackId = "ghost",
                    StageName = ".staging-" + Guid.NewGuid().ToString("N"),
                    OldManifest = new string('a', 64),
                    IncomingManifest = new string('b', 64),
                    ActiveReceipt = (byte[]?)null,
                    RollbackReceipt = (byte[]?)null,
                    IncomingReceipt = (byte[]?)null,
                    Committed = false,
                    RemovingIncoming = false,
                    RemovingStage = false
                }));

                var besideDamage = BuildArchive(Path.Combine(root, "beside.mw3pack"), "beside-pack",
                    "1.0.0", "1.0.0", "beside damaged helpers");
                var beside = manager.InstallPack(besideDamage);
                Require(manager.UninstallPack(beside), "An operation failed before damage cleanup.");
                manager.RefreshPacks(); // Must not throw: one bad file must not switch off every pack.
                Require(manager.Packs.Any(pack => pack.Id == "ordinary-pack"),
                    "The ordinary pack was switched off by bad helper files.");
                Require(manager.Packs.Any(pack => pack.Id == "dev-pack"),
                    "The receipted development pack was switched off by bad helper files.");
                Require(manager.DiscoveryErrors.All(error => !error.StartsWith("ordinary-pack:", StringComparison.Ordinal)),
                    "The ordinary pack gained a discovery error from unrelated damage.");
                Require(!File.Exists(badRollback), "The orphan rollback receipt was not cleaned.");
                Require(!File.Exists(badName) && File.Exists(badName + ".bad"),
                    "The invalidly named receipt file was not set aside by renaming.");
                Require(!File.Exists(journal), "The obsolete journal was not resolved.");

                // The same badly named rollback folder twice: both are set aside, neither is lost.
                for (var round = 0; round < 2; round++)
                {
                    Directory.CreateDirectory(Path.Combine(manager.ModsRoot, ".rollback-Bad Name!"));
                    manager.RefreshPacks();
                    Require(manager.DiscoveryErrors.All(error => !error.StartsWith("pack recovery:", StringComparison.Ordinal)),
                        "A badly named rollback folder stopped recovery.");
                }
                Require(Directory.GetDirectories(manager.ModsRoot, ".unusable-*").Length == 2,
                    "A badly named rollback folder was not set aside both times.");

                // A corrupt active receipt refuses only its own pack, which stays named.
                var active = LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack");
                File.WriteAllText(active, "{ not json");
                manager.RefreshPacks();
                Require(manager.Packs.Any(pack => pack.Id == "ordinary-pack"),
                    "The ordinary pack was switched off by a corrupt receipt.");
                Require(manager.Packs.All(pack => pack.Id != "dev-pack")
                    && manager.DiscoveryErrors.Any(error => error.StartsWith("dev-pack:", StringComparison.Ordinal)),
                    "The corrupt-receipt pack was not refused and named at discovery.");

                // Install and uninstall still work beside the damage.
                var extra = BuildArchive(Path.Combine(root, "extra.mw3pack"), "extra-pack", "1.0.0", "1.0.0", "extra bytes");
                var installed = manager.InstallPack(extra);
                Require(installed.Id == "extra-pack", "Install failed beside bad helper files.");
                manager.RefreshPacks();
                Require(manager.Packs.Any(pack => pack.Id == "extra-pack"), "The newly installed pack was not listed.");
                Require(manager.UninstallPack(installed), "Uninstall failed beside bad helper files.");
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        /// <summary>An interrupted uninstall must not delete a newer released pack in the target folder.</summary>
        private static async Task UninstallRecoveryKeepsNewerRelease()
        {
            var root = NewRoot("uninstall-keeps-release");
            try
            {
                var manager = NewManager(root);
                var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
                var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
                var dev = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "dev bytes");
                var release = BuildArchive(Path.Combine(root, "rel.mw3pack"), "dev-pack", "2.0.0", "1.0.0", "release bytes");
                await manager.InstallLocalModStudioDevelopmentAsync(dev, RequestFor(dev, preparation, runtime));
                var devManifestHash = Sha256File(Path.Combine(manager.ModsRoot, "dev-pack", "pack.json"));
                await manager.InstallPackAsync(release);
                Require(ModPayload(manager, "dev-pack").Contains("release bytes"), "Release replacement fixture failed.");
                // An uninstall that began while the development build was active, but whose
                // target folder now holds the newer released pack.
                var journal = Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".transaction.json");
                File.WriteAllText(journal, JsonSerializer.Serialize(new
                {
                    Version = 1,
                    Operation = "uninstall",
                    PackId = "dev-pack",
                    StageName = "",
                    OldManifest = devManifestHash,
                    IncomingManifest = (string?)null,
                    ActiveReceipt = (byte[]?)null,
                    RollbackReceipt = (byte[]?)null,
                    IncomingReceipt = (byte[]?)null,
                    Committed = false,
                    RemovingIncoming = false,
                    RemovingStage = false
                }));
                manager.RefreshPacks(); // Runs recovery; must keep the newer released pack.
                Require(Directory.Exists(Path.Combine(manager.ModsRoot, "dev-pack")),
                    "Uninstall recovery deleted the newer released pack folder.");
                Require(ModPayload(manager, "dev-pack").Contains("release bytes"),
                    "Uninstall recovery deleted the newer released pack.");
                manager.RefreshPacks();
                Require(manager.Packs.Count == 1 && manager.Packs.Single().Id == "dev-pack"
                    && manager.Packs.Single().Version == "2.0.0" && !manager.Packs.Single().IsLocalStudioDevelopment,
                    "The newer released pack was not listed after uninstall recovery.");
                Require(!File.Exists(journal), "The uninstall journal survived recovery.");
                Require(!File.Exists(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack")),
                    "Receipts survived uninstall recovery.");
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        /// <summary>A stale active receipt must not refuse a released pack and block PLAY.</summary>
        private static async Task StaleReceiptDoesNotBlockRelease()
        {
            var root = NewRoot("stale-receipt-release");
            try
            {
                var manager = NewManager(root);
                var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
                var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
                var dev = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "dev bytes");
                var release = BuildArchive(Path.Combine(root, "rel.mw3pack"), "dev-pack", "2.0.0", "1.0.0", "release bytes");
                await manager.InstallLocalModStudioDevelopmentAsync(dev, RequestFor(dev, preparation, runtime));
                await manager.InstallPackAsync(release);
                // An interrupted release activation that left the development receipt
                // active beside the released manifest.
                var folder = LocalStudioDevelopment.Folder(manager.ModsRoot);
                var active = LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack");
                File.Copy(Path.Combine(folder, ".rollback-dev-pack.json"), active, overwrite: true);
                Require(File.Exists(active), "Fixture did not restore a stale active receipt.");
                // PLAY loads the released pack instead of refusing it.
                var selected = NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false,
                    [Path.Combine(manager.ModsRoot, "dev-pack")], runtime);
                Require(selected.LibraryArguments.SequenceEqual(new[] { "--pack-library", manager.ModsRoot }),
                    "The released pack was not selected at launch.");
                Require(File.Exists(active), "Launch admission mutated a stale receipt.");
                manager.RefreshPacks();
                Require(manager.Packs.Count == 1 && !manager.Packs.Single().IsLocalStudioDevelopment
                    && manager.Packs.Single().Version == "2.0.0", "Discovery did not list the released pack.");
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        /// <summary>An unreadable receipt counts as absent so reinstalling works; the refused pack stays named.</summary>
        private static async Task CorruptReceiptAllowsReinstall()
        {
            var root = NewRoot("corrupt-receipt-reinstall");
            try
            {
                var manager = NewManager(root);
                var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
                var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
                var v1 = BuildArchive(Path.Combine(root, "v1.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "first build");
                await manager.InstallLocalModStudioDevelopmentAsync(v1, RequestFor(v1, preparation, runtime));
                // A corrupt (unparseable) active receipt blocks the advised repair today.
                File.WriteAllText(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack"), "{ not json");
                manager.RefreshPacks();
                Require(manager.Packs.All(pack => pack.Id != "dev-pack")
                    && manager.DiscoveryErrors.Any(error => error.StartsWith("dev-pack:", StringComparison.Ordinal)),
                    "The corrupt-receipt pack was not refused and named at discovery.");
                // Reinstalling over the corrupt receipt must work.
                var v2 = BuildArchive(Path.Combine(root, "v2.mw3pack"), "dev-pack", "1.1.0", "0.0.0", "second build");
                var installed = await manager.InstallLocalModStudioDevelopmentAsync(v2, RequestFor(v2, preparation, runtime));
                Require(installed.Id == "dev-pack", "Reinstall over a corrupt receipt failed.");
                Require(ModPayload(manager, "dev-pack").Contains("second build"), "Reinstall did not activate the new build.");
                manager.RefreshPacks();
                Require(manager.Packs.Count == 1 && manager.Packs.Single().IsLocalStudioDevelopment,
                    "The reinstalled pack was not admitted at discovery.");
                Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot,
                    Path.Combine(manager.ModsRoot, "dev-pack"), out _, out var error),
                    "The reinstalled pack lost admission: " + error);
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        /// <summary>An ordinary install never hashes the whole archive.</summary>
        private static async Task OrdinaryInstallSkipsArchiveHash()
        {
            var root = NewRoot("no-archive-hash");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "ordinary.mw3pack"), "ordinary-pack", "1.0.0", "1.0.0", "ordinary bytes");
                InjectFault("archive-hash");
                try
                {
                    manager.InstallPack(archive); // Must succeed: no archive hashing happens.
                }
                finally { ClearFault(); }
                Require(Directory.Exists(Path.Combine(manager.ModsRoot, "ordinary-pack")),
                    "Ordinary install did not complete without an archive-hash step.");
                // A development install does hash the archive, so the same fault stops it.
                var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
                var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
                var dev = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "dev bytes");
                InjectFault("archive-hash");
                try
                {
                    await manager.InstallLocalModStudioDevelopmentAsync(dev, RequestFor(dev, preparation, runtime));
                    throw new Exception("The archive-hash fault did not fire on the development path.");
                }
                catch (InvalidDataException error)
                {
                    Require(error.Message.Contains("Injected failure at transaction step archive-hash"),
                        "Wrong fault message: " + error.Message);
                }
                finally { ClearFault(); }
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        /// <summary>After the journal commit, a failure to clear it must not undo the install.</summary>
        private static async Task CommittedInstallSurvivesJournalClearFailure()
        {
            var root = NewRoot("journal-clear-failure");
            try
            {
                var manager = NewManager(root);
                var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
                var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
                var v1 = BuildArchive(Path.Combine(root, "v1.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "first build");
                await manager.InstallLocalModStudioDevelopmentAsync(v1, RequestFor(v1, preparation, runtime));
                var v2 = BuildArchive(Path.Combine(root, "v2.mw3pack"), "dev-pack", "1.1.0", "0.0.0", "second build");
                InjectFault("journal-clear");
                try
                {
                    await manager.InstallLocalModStudioDevelopmentAsync(v2, RequestFor(v2, preparation, runtime));
                    throw new Exception("The journal-clear fault did not fire.");
                }
                catch (InvalidDataException error)
                {
                    Require(error.Message.Contains("Injected failure at transaction step journal-clear"),
                        "Wrong fault message: " + error.Message);
                }
                finally { ClearFault(); }
                // The committed install must survive: payload and receipt stay at v2.
                Require(ModPayload(manager, "dev-pack").Contains("second build"),
                    "A journal-clear failure undid the committed install.");
                Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot,
                    Path.Combine(manager.ModsRoot, "dev-pack"), out _, out var admitError),
                    "The committed install lost its receipt: " + admitError);
                var journal = Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".transaction-dev-pack.json");
                Require(File.Exists(journal), "The journal was not left for the next Recover.");
                // The next refresh finishes the transaction instead of undoing it.
                manager.RefreshPacks();
                manager.RefreshPacks();
                Require(!File.Exists(journal), "Recovery did not clear the journal.");
                Require(manager.Packs.Count == 1 && manager.Packs.Single().Version == "1.1.0",
                    "Recovery undid the committed install.");
                Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot,
                    Path.Combine(manager.ModsRoot, "dev-pack"), out _, out _), "Admission was lost after recovery.");
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        private static string FindRepositoryRoot()
        {
            foreach (var start in new[] { AppDomain.CurrentDomain.BaseDirectory, Directory.GetCurrentDirectory() })
                for (var dir = new DirectoryInfo(start); dir != null; dir = dir.Parent)
                {
                    var marker = Path.Combine(dir.FullName, "tests", "fixtures", "packs", "expected.json");
                    if (File.Exists(marker)) return dir.FullName;
                }
            throw new FileNotFoundException("Cannot find the repository root with tests/fixtures/packs.");
        }

        private static async Task OrdinaryInstallRefusal()
        {
            var root = NewRoot("ordinary");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1");
                var directoriesBefore = Directory.GetDirectories(manager.ModsRoot).Length;
                Expect<InvalidDataException>(() => manager.InstallPack(archive),
                    "Ordinary InstallPack accepted the reserved development version.");
                try
                {
                    manager.InstallPack(archive);
                }
                catch (InvalidDataException error)
                {
                    Require(error.Message.Contains(PackCheck.ReservedEngineVersionCode),
                        "Refusal lost its problem code: " + error.Message);
                    Require(error.Message.Contains("local Mod Studio test build")
                        && error.Message.Contains("released pack")
                        && error.Message.Contains("your own Mod Studio"),
                        "Refusal lost its plain guidance: " + error.Message);
                }
                await ExpectAsync<InvalidDataException>(() => manager.InstallPackAsync(archive),
                    "Ordinary InstallPackAsync accepted the reserved development version.");
                Require(Directory.GetDirectories(manager.ModsRoot).Length == directoriesBefore
                    && !Directory.Exists(Path.Combine(manager.ModsRoot, "dev-pack"))
                    && !Directory.Exists(LocalStudioDevelopment.Folder(manager.ModsRoot)),
                    "Refused ordinary install left storage behind.");
                manager.RefreshPacks();
                Require(manager.Packs.Count == 0 && manager.DiscoveryErrors.Count == 0,
                    "Refused ordinary install changed discovery.");
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task GoodLocalInstall()
        {
            var root = NewRoot("good");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                var request = RequestFor(archive, preparation, runtime);
                var installed = await manager.InstallLocalModStudioDevelopmentAsync(archive, request);
                Require(installed.Id == "dev-pack" && installed.IsLocalStudioDevelopment,
                    "Development install did not mark the manifest.");
                var receiptPath = LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack");
                Require(File.Exists(receiptPath), "Receipt was not written outside the pack.");
                Require(Path.GetDirectoryName(receiptPath) == LocalStudioDevelopment.Folder(manager.ModsRoot),
                    "Receipt is not in the .studio-development folder.");
                var receipt = LocalStudioDevelopment.Read(manager.ModsRoot, "dev-pack");
                Require(receipt != null && receipt.PackId == "dev-pack"
                    && receipt.ArchiveSha256 == Sha256File(archive)
                    && receipt.RuntimeSha256 == Sha256File(runtime)
                    && receipt.PreparationDirectory == Path.GetFullPath(preparation),
                    "Receipt does not bind the archive, preparation and runtime.");
                manager.RefreshPacks();
                Require(manager.DiscoveryErrors.Count == 0 && manager.Packs.Count == 1
                    && manager.Packs[0].Id == "dev-pack" && manager.Packs[0].IsLocalStudioDevelopment,
                    "A receipted development pack was not discovered.");
                // Pack discovery ignores the receipt folder itself.
                Require(Directory.Exists(LocalStudioDevelopment.Folder(manager.ModsRoot))
                    && manager.Packs.All(pack => pack.Id != LocalStudioDevelopment.FolderName),
                    "Discovery listed the receipt folder as a pack.");
                Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, installed.DirectoryPath,
                    out var admitted, out var error) && admitted!.Id == "dev-pack",
                    "TryAdmit refused a good install: " + error);
                Require(NativeGameRunner.HasInstalledRuntimePack(root, out var modsFolder)
                    && string.Equals(modsFolder, manager.ModsRoot, StringComparison.OrdinalIgnoreCase),
                    "HasInstalledRuntimePack did not count the admitted development pack.");
                Require(NativeGameRunner.PackLibraryArguments(root).SequenceEqual(new[] { "--pack-library", manager.ModsRoot }),
                    "Admitted development pack did not enable --pack-library.");
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task WrongArchiveDigest()
        {
            var root = NewRoot("digest");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                var request = RequestFor(archive, preparation, runtime);
                // A different archive under the same request must be refused.
                var other = BuildArchive(Path.Combine(root, "other.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v2");
                await ExpectAsync<InvalidDataException>(
                    () => manager.InstallLocalModStudioDevelopmentAsync(other, request),
                    "Development install accepted an archive that does not match the request digest.");
                var forged = new LocalStudioDevelopmentRequest(
                    new string('0', 64), Path.GetFullPath(preparation), Sha256File(runtime), "1.2.3-test");
                await ExpectAsync<InvalidDataException>(
                    () => manager.InstallLocalModStudioDevelopmentAsync(archive, forged),
                    "Development install accepted a request whose archive digest does not match.");
                Require(!Directory.Exists(Path.Combine(manager.ModsRoot, "dev-pack"))
                    && !File.Exists(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack")),
                    "Refused digest install left storage behind.");
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task ForgedManifestField()
        {
            var root = NewRoot("forged");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1",
                    forgeLocalStudioField: true);
                var stage = Path.Combine(root, "stage");
                ZipFile.ExtractToDirectory(archive, stage);
                var codes = PackCheck.CheckPack(stage, LocalModStudioDevelopment.Development)
                    .Select(problem => problem.Code).ToArray();
                Require(codes.SequenceEqual(new[] { "manifest-unknown-field" }),
                    "A forged local_mod_studio field must be manifest-unknown-field even in the development context: "
                    + string.Join(", ", codes));
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                await ExpectAsync<InvalidDataException>(
                    () => manager.InstallLocalModStudioDevelopmentAsync(archive,
                        RequestFor(archive, preparation, runtime)),
                    "Development install accepted a forged manifest field.");
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task DevelopmentPathRejectsRelease()
        {
            var root = NewRoot("release-on-dev-path");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "rel.mw3pack"), "rel-pack", "1.0.0", "1.0.0", "v1");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                await ExpectAsync<InvalidDataException>(
                    () => manager.InstallLocalModStudioDevelopmentAsync(archive,
                        RequestFor(archive, preparation, runtime)),
                    "The development path accepted a released pack.");
                Require(!Directory.Exists(Path.Combine(manager.ModsRoot, "rel-pack")),
                    "Refused release-on-development-path left storage behind.");
                // A release archive installs normally through the ordinary path.
                var installed = manager.InstallPack(archive);
                Require(installed.Id == "rel-pack" && !installed.IsLocalStudioDevelopment,
                    "Ordinary release install was mislabelled.");
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task ChangedInstalledFile()
        {
            var root = NewRoot("changed-file");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                var installed = await manager.InstallLocalModStudioDevelopmentAsync(archive,
                    RequestFor(archive, preparation, runtime));
                // A changed installed file invalidates the files inventory and the pack check.
                File.AppendAllText(Path.Combine(installed.DirectoryPath, "mod", "mod.txt"), "tampered\r\n");
                Require(!LocalStudioDevelopment.TryAdmit(manager.ModsRoot, installed.DirectoryPath,
                    out _, out var error), "Changed installed file was still admitted.");
                manager.RefreshPacks();
                Require(manager.Packs.All(pack => pack.Id != "dev-pack")
                    && manager.DiscoveryErrors.Any(e => e.StartsWith("dev-pack:", StringComparison.Ordinal)),
                    "Changed development pack was not refused at discovery.");
                AssertConsistent(manager);
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task ReceiptRefusals()
        {
            var root = NewRoot("receipts");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                var installed = await manager.InstallLocalModStudioDevelopmentAsync(archive,
                    RequestFor(archive, preparation, runtime));
                var receiptPath = LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack");
                var goodBytes = File.ReadAllBytes(receiptPath);

                // Missing receipt.
                File.Delete(receiptPath);
                Require(!LocalStudioDevelopment.TryAdmit(manager.ModsRoot, installed.DirectoryPath, out _, out _),
                    "Missing receipt was admitted.");
                File.WriteAllBytes(receiptPath, goodBytes);

                // Edited receipt: still strict-valid, but the installed manifest digest no
                // longer matches the bytes on disk.
                var edited = JsonNode.Parse(Encoding.UTF8.GetString(goodBytes))!.AsObject();
                edited["installed_manifest_sha256"] = new string('1', 64);
                File.WriteAllText(receiptPath, edited.ToJsonString());
                Require(!LocalStudioDevelopment.TryAdmit(manager.ModsRoot, installed.DirectoryPath, out _, out _),
                    "Edited receipt was admitted.");

                // Foreign receipt: well-formed but for another pack id.
                var foreign = Encoding.UTF8.GetString(goodBytes).Replace("\"dev-pack\"", "\"other-pack\"");
                File.WriteAllText(receiptPath, foreign);
                Require(!LocalStudioDevelopment.TryAdmit(manager.ModsRoot, installed.DirectoryPath, out _, out _),
                    "Foreign receipt was admitted.");

                // Duplicate key: strict reading refuses it.
                var text = Encoding.UTF8.GetString(goodBytes);
                File.WriteAllText(receiptPath, text[..^1] + ",\"version\":1}");
                Expect<InvalidDataException>(() => LocalStudioDevelopment.Read(manager.ModsRoot, "dev-pack"),
                    "Duplicate-key receipt was read.");

                // Extra field: the closed set refuses it.
                File.WriteAllText(receiptPath, text[..^1] + ",\"extra\":1}");
                Expect<InvalidDataException>(() => LocalStudioDevelopment.Read(manager.ModsRoot, "dev-pack"),
                    "Receipt with an extra field was read.");

                // Oversized receipt: the size cap refuses it before parsing.
                File.WriteAllText(receiptPath, "{\"version\":1," + new string(' ', 70 * 1024) + "}");
                Expect<InvalidDataException>(() => LocalStudioDevelopment.Read(manager.ModsRoot, "dev-pack"),
                    "Oversized receipt was read.");

                // Restore and confirm admission again.
                File.WriteAllBytes(receiptPath, goodBytes);
                Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, installed.DirectoryPath, out _, out _),
                    "Restored receipt was not admitted.");
                manager.RefreshPacks();
                Require(manager.Packs.Any(pack => pack.Id == "dev-pack" && pack.IsLocalStudioDevelopment),
                    "Restored receipt did not rediscover the pack.");
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task RuntimeAdmission()
        {
            var root = NewRoot("runtime");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable v1");
                var older = WriteRuntime(root, "mw3-old.exe", "authored runtime executable v0");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                var installed = await manager.InstallLocalModStudioDevelopmentAsync(archive,
                    RequestFor(archive, preparation, runtime));
                // The tested runtime launches the pack through the real selection path.
                NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false,
                    [installed.DirectoryPath], runtime);
                // An older or changed runtime refuses it.
                Expect<InvalidOperationException>(
                    () => NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false,
                        [installed.DirectoryPath], older),
                    "An older runtime was admitted at launch.");
                try
                {
                    NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false,
                        [installed.DirectoryPath], older);
                }
                catch (InvalidOperationException error)
                {
                    Require(error.Message.Contains("older") || error.Message.Contains("differs"),
                        "Launch refusal lost its runtime explanation: " + error.Message);
                }
                // Without a receipt, even the matching runtime cannot launch it.
                File.Delete(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack"));
                Expect<InvalidOperationException>(
                    () => NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false,
                        [installed.DirectoryPath], runtime),
                    "Launch admitted a pack without a receipt.");
                Require(!NativeGameRunner.HasInstalledRuntimePack(root, out _),
                    "HasInstalledRuntimePack counted an unreceipted development pack.");
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task DisableAndReEnable()
        {
            var root = NewRoot("toggle");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                await manager.InstallLocalModStudioDevelopmentAsync(archive, RequestFor(archive, preparation, runtime));
                manager.RefreshPacks();
                var pack = manager.Packs.Single(p => p.Id == "dev-pack");
                Require(pack.HasVisuals, "Fixture pack must have visuals for the toggle test.");
                manager.SetVisualsEnabled(pack, false);
                manager.SetVisualsEnabled(pack, true);
                // With the receipt gone, re-enabling revalidates and refuses.
                File.Delete(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack"));
                Expect<InvalidOperationException>(() => manager.SetVisualsEnabled(pack, true),
                    "Re-enable admitted a development pack without a receipt.");
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task ReleaseReplacesLocal()
        {
            var root = NewRoot("release-over-local");
            try
            {
                var manager = NewManager(root);
                var devArchive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "dev bytes");
                var releaseArchive = BuildArchive(Path.Combine(root, "rel.mw3pack"), "dev-pack", "2.0.0", "1.0.0", "release bytes");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                await manager.InstallLocalModStudioDevelopmentAsync(devArchive,
                    RequestFor(devArchive, preparation, runtime));
                // A release replacing the local build succeeds ordinarily and clears the active receipt.
                var release = manager.InstallPack(releaseArchive);
                Require(release.Id == "dev-pack" && !release.IsLocalStudioDevelopment, "Release replacement mislabelled.");
                Require(!File.Exists(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack")),
                    "Release replacement kept an active development receipt.");
                Require(ModPayload(manager, "dev-pack").Contains("release bytes"), "Release bytes were not activated.");
                AssertConsistent(manager);
                // Rolling back restores the local build with its matching receipt.
                manager.RefreshPacks();
                var current = manager.Packs.Single(pack => pack.Id == "dev-pack");
                manager.RollbackPack(current);
                Require(ModPayload(manager, "dev-pack").Contains("dev bytes"), "Rollback did not restore the local build.");
                Require(File.Exists(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack")),
                    "Rollback to a local build did not restore its receipt.");
                AssertConsistent(manager);
                manager.RefreshPacks();
                Require(manager.Packs.Single(pack => pack.Id == "dev-pack").IsLocalStudioDevelopment,
                    "Rolled-back local build was not admitted as a development pack.");
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task LocalReplacesRelease()
        {
            var root = NewRoot("local-over-release");
            try
            {
                var manager = NewManager(root);
                var releaseArchive = BuildArchive(Path.Combine(root, "rel.mw3pack"), "dev-pack", "2.0.0", "1.0.0", "release bytes");
                var devArchive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "dev bytes");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                manager.InstallPack(releaseArchive);
                await manager.InstallLocalModStudioDevelopmentAsync(devArchive,
                    RequestFor(devArchive, preparation, runtime));
                Require(ModPayload(manager, "dev-pack").Contains("dev bytes"), "Development bytes were not activated.");
                Require(File.Exists(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack")),
                    "Development replacement did not write a receipt.");
                AssertConsistent(manager);
                // Rolling back to the release removes the receipt.
                manager.RefreshPacks();
                manager.RollbackPack(manager.Packs.Single(pack => pack.Id == "dev-pack"));
                Require(ModPayload(manager, "dev-pack").Contains("release bytes"), "Rollback did not restore the release.");
                Require(!File.Exists(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack")),
                    "Rollback to a release kept the development receipt.");
                AssertConsistent(manager);
                manager.RollbackPack(manager.Packs.Single(pack => pack.Id == "dev-pack"));
                Require(ModPayload(manager, "dev-pack").Contains("dev bytes"), "Rolling forward did not restore the local build.");
                RequireAdmitted(manager, "after rolling forward from a release");
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task UninstallRemovesReceipt()
        {
            var root = NewRoot("uninstall");
            try
            {
                var manager = NewManager(root);
                var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "v1");
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                var installed = await manager.InstallLocalModStudioDevelopmentAsync(archive,
                    RequestFor(archive, preparation, runtime));
                Require(manager.UninstallPack(installed), "Uninstall of a development pack failed.");
                Require(!Directory.Exists(Path.Combine(manager.ModsRoot, "dev-pack")), "Pack directory survived uninstall.");
                Require(!File.Exists(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack")),
                    "Receipt survived uninstall.");
                AssertConsistent(manager);
                Require(manager.Packs.Count == 0, "Uninstalled pack still listed.");
            }
            finally { Directory.Delete(root, true); }
        }

        private static async Task RollbackLocalToLocal()
        {
            var root = NewRoot("rollback-local");
            try
            {
                var manager = NewManager(root);
                var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                var preparation = Path.Combine(root, "preparation");
                Directory.CreateDirectory(preparation);
                var v1 = BuildArchive(Path.Combine(root, "v1.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "first build");
                var v2 = BuildArchive(Path.Combine(root, "v2.mw3pack"), "dev-pack", "1.1.0", "0.0.0", "second build");
                await manager.InstallLocalModStudioDevelopmentAsync(v1, RequestFor(v1, preparation, runtime));
                await manager.InstallLocalModStudioDevelopmentAsync(v2, RequestFor(v2, preparation, runtime));
                Require(ModPayload(manager, "dev-pack").Contains("second build"), "Second build was not activated.");
                manager.RefreshPacks();
                manager.RollbackPack(manager.Packs.Single(pack => pack.Id == "dev-pack"));
                Require(ModPayload(manager, "dev-pack").Contains("first build"), "Rollback did not restore the first build.");
                Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot,
                    Path.Combine(manager.ModsRoot, "dev-pack"), out _, out var error),
                    "Rolled-back build has no matching receipt: " + error);
                AssertConsistent(manager);
                // The newer build is still on disk, so its receipt must be too.
                manager.RollbackPack(manager.Packs.Single(pack => pack.Id == "dev-pack"));
                Require(ModPayload(manager, "dev-pack").Contains("second build"), "Rolling forward did not restore the second build.");
                RequireAdmitted(manager, "after rolling forward");
            }
            finally { Directory.Delete(root, true); }
        }

        /// <summary>
        /// A launcher from before this feature moves pack folders but knows nothing of receipts,
        /// so the receipts it leaves behind belong to another version or to no pack at all.
        /// </summary>
        private static async Task OlderLauncherMovedTheFolders()
        {
            foreach (var did in new[] { "uninstalled", "installed a release", "rolled back" })
            {
                var root = NewRoot("older-launcher");
                try
                {
                    var manager = NewManager(root);
                    var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
                    var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
                    var ordinary = BuildArchive(Path.Combine(root, "other.mw3pack"), "ordinary-pack", "1.0.0", "1.0.0", "other bytes");
                    var first = BuildArchive(Path.Combine(root, "v1.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "first build");
                    var second = BuildArchive(Path.Combine(root, "v2.mw3pack"), "dev-pack", "1.1.0", "0.0.0", "second build");
                    var release = BuildArchive(Path.Combine(root, "rel.mw3pack"), "dev-pack", "2.0.0", "1.0.0", "release bytes");
                    await manager.InstallPackAsync(ordinary);
                    await manager.InstallLocalModStudioDevelopmentAsync(first, RequestFor(first, preparation, runtime));
                    await manager.InstallLocalModStudioDevelopmentAsync(second, RequestFor(second, preparation, runtime));

                    var active = Path.Combine(manager.ModsRoot, "dev-pack");
                    var previous = Path.Combine(manager.ModsRoot, ".rollback-dev-pack");
                    if (did == "uninstalled")
                    {
                        Directory.Delete(active, true);
                        Directory.Delete(previous, true);
                    }
                    else if (did == "installed a release")
                    {
                        Directory.Delete(previous, true);
                        Directory.Move(active, previous);
                        System.IO.Compression.ZipFile.ExtractToDirectory(release, active);
                    }
                    else
                    {
                        var aside = Path.Combine(root, "aside");
                        Directory.Move(active, aside);
                        Directory.Move(previous, active);
                        Directory.Move(aside, previous);
                    }

                    // PLAY must work before refresh gets a chance to clean stale helpers.
                    if (did == "installed a release")
                        NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false, [active], runtime);
                    AssertConsistent(manager);
                    Require(manager.Packs.Any(pack => pack.Id == "ordinary-pack"),
                        "After an older launcher " + did + ", another pack was switched off.");
                    var listed = manager.Packs.SingleOrDefault(pack => pack.Id == "dev-pack");
                    if (did == "installed a release")
                        Require(listed is { Version: "2.0.0", IsLocalStudioDevelopment: false },
                            "The release that an older launcher installed was not listed.");
                    if (did == "uninstalled")
                    {
                        Require(listed is null, "A pack that an older launcher removed is still listed.");
                        Require(!File.Exists(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack"))
                            && !File.Exists(Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".rollback-dev-pack.json")),
                            "Older uninstall left orphan authorization.");
                    }
                    if (did == "rolled back")
                        Require(listed is null, "Mismatched older-launcher receipts admitted a development pack.");

                    // Mod Studio can always put its build back, and the launcher can remove it.
                    await manager.InstallLocalModStudioDevelopmentAsync(second, RequestFor(second, preparation, runtime));
                    RequireAdmitted(manager, "after an older launcher " + did);
                    Require(ModPayload(manager, "dev-pack").Contains("second build"),
                        "Installing after an older launcher " + did + " left another build active.");
                    Require(manager.UninstallPack(manager.Packs.Single(pack => pack.Id == "dev-pack")),
                        "Uninstalling after an older launcher " + did + " failed.");
                    AssertConsistent(manager);
                }
                finally { Directory.Delete(root, true); }
            }
        }

        private static void RequireAdmitted(PackManager manager, string when)
        {
            manager.RefreshPacks();
            Require(manager.Packs.Any(pack => pack.Id == "dev-pack"),
                "The local build is refused " + when + ": " + string.Join("; ", manager.DiscoveryErrors));
        }

        /// <summary>
        /// A stopped process runs no cleanup code, so these checks build the folders it would
        /// leave behind instead of throwing an exception.
        /// </summary>
        private static async Task ProcessStoppedDuringRollback()
        {
            foreach (var receiptsSwapped in new[] { false, true })
            {
                var root = NewRoot("stopped-rollback-" + receiptsSwapped);
                try
                {
                    var manager = NewManager(root);
                    var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                    var preparation = Path.Combine(root, "preparation");
                    Directory.CreateDirectory(preparation);
                    var v1 = BuildArchive(Path.Combine(root, "v1.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "first build");
                    var v2 = BuildArchive(Path.Combine(root, "v2.mw3pack"), "dev-pack", "1.1.0", "0.0.0", "second build");
                    await manager.InstallLocalModStudioDevelopmentAsync(v1, RequestFor(v1, preparation, runtime));
                    await manager.InstallLocalModStudioDevelopmentAsync(v2, RequestFor(v2, preparation, runtime));
                    Directory.Move(Path.Combine(manager.ModsRoot, "dev-pack"),
                        Path.Combine(manager.ModsRoot, ".staging-stopped"));
                    if (receiptsSwapped)
                        LocalStudioDevelopment.SwapReceiptsForRollback(manager.ModsRoot, "dev-pack");
                    AssertConsistent(manager);
                    Require(ModPayload(manager, "dev-pack").Contains("first build"), "Recovery did not restore the first build.");
                    RequireAdmitted(manager, "after recovery, receipts swapped: " + receiptsSwapped);
                }
                finally { Directory.Delete(root, true); }
            }
        }

        private static async Task FaultInjectionAtEveryStep()
        {
            var installSteps = new[]
            {
                "read-manifest", "check-pack", "receipt-rollback-copy", "receipt-pending",
                "move-previous", "activate", "receipt-commit", "activated"
            };
            var rollbackSteps = new[]
            {
                "rollback-swap-out", "rollback-receipt-swap", "rollback-swap-in", "rollback-finish"
            };
            var uninstallSteps = new[]
            {
                "uninstall-ticks", "uninstall-delete-rollback", "uninstall-delete-target", "uninstall-receipt"
            };

            // Fresh development install, crashed at every step that fires without a
            // previous version (move-previous and receipt-rollback-copy need one).
            foreach (var step in installSteps.Where(s =>
                s is not ("move-previous" or "receipt-rollback-copy")))
            {
                var root = NewRoot("fault-install-" + step);
                try
                {
                    var manager = NewManager(root);
                    var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "fault " + step);
                    var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                    var preparation = Path.Combine(root, "preparation");
                    Directory.CreateDirectory(preparation);
                    InjectFault(step);
                    try
                    {
                        await manager.InstallLocalModStudioDevelopmentAsync(archive,
                            RequestFor(archive, preparation, runtime));
                        throw new Exception("Injected failure at " + step + " did not fire.");
                    }
                    catch (InvalidDataException error)
                    {
                        Require(error.Message.Contains("Injected failure at transaction step " + step),
                            "Wrong fault message: " + error.Message);
                    }
                    finally { ClearFault(); }
                    if (step != "rollback-finish" && !uninstallSteps.Contains(step))
                        Require(!Directory.Exists(LocalStudioDevelopment.Folder(manager.ModsRoot))
                            || !Directory.GetFiles(LocalStudioDevelopment.Folder(manager.ModsRoot), ".transaction*.json").Any(),
                            "Fault left an un-aborted journal before refresh: " + step);
                    AssertConsistent(manager);
                    Require(manager.Packs.Count == 0, "Crashed fresh install at " + step + " left a listed pack.");
                }
                finally { ClearFault(); Directory.Delete(root, true); }
            }

            // Development install replacing a good one, crashed at every step.
            foreach (var step in installSteps)
            {
                var root = NewRoot("fault-replace-" + step);
                try
                {
                    var manager = NewManager(root);
                    var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                    var preparation = Path.Combine(root, "preparation");
                    Directory.CreateDirectory(preparation);
                    var v1 = BuildArchive(Path.Combine(root, "v1.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "first build");
                    await manager.InstallLocalModStudioDevelopmentAsync(v1, RequestFor(v1, preparation, runtime));
                    var v2 = BuildArchive(Path.Combine(root, "v2.mw3pack"), "dev-pack", "1.1.0", "0.0.0", "second build");
                    InjectFault(step);
                    try
                    {
                        await manager.InstallLocalModStudioDevelopmentAsync(v2, RequestFor(v2, preparation, runtime));
                        throw new Exception("Injected failure at " + step + " did not fire.");
                    }
                    catch (InvalidDataException error)
                    {
                        Require(error.Message.Contains("Injected failure at transaction step " + step),
                            "Wrong fault message: " + error.Message);
                    }
                    finally { ClearFault(); }
                    if (step != "rollback-finish" && !uninstallSteps.Contains(step))
                        Require(!Directory.Exists(LocalStudioDevelopment.Folder(manager.ModsRoot))
                            || !Directory.GetFiles(LocalStudioDevelopment.Folder(manager.ModsRoot), ".transaction*.json").Any(),
                            "Fault left an un-aborted journal before refresh: " + step);
                    AssertConsistent(manager);
                    // A failed replacement must leave the working pack working, not merely refused.
                    Require(ModPayload(manager, "dev-pack").Contains("first build"),
                        "Failed replace at " + step + " did not keep the first build.");
                    RequireAdmitted(manager, "after a failed replace at " + step);
                }
                finally { ClearFault(); Directory.Delete(root, true); }
            }

            // Rollback between two local builds, crashed at every step.
            foreach (var step in rollbackSteps)
            {
                var root = NewRoot("fault-rollback-" + step);
                try
                {
                    var manager = NewManager(root);
                    var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                    var preparation = Path.Combine(root, "preparation");
                    Directory.CreateDirectory(preparation);
                    var v1 = BuildArchive(Path.Combine(root, "v1.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "first build");
                    var v2 = BuildArchive(Path.Combine(root, "v2.mw3pack"), "dev-pack", "1.1.0", "0.0.0", "second build");
                    await manager.InstallLocalModStudioDevelopmentAsync(v1, RequestFor(v1, preparation, runtime));
                    await manager.InstallLocalModStudioDevelopmentAsync(v2, RequestFor(v2, preparation, runtime));
                    manager.RefreshPacks();
                    var pack = manager.Packs.Single(p => p.Id == "dev-pack");
                    InjectFault(step);
                    try
                    {
                        manager.RollbackPack(pack);
                        throw new Exception("Injected failure at " + step + " did not fire.");
                    }
                    catch (InvalidDataException error)
                    {
                        Require(error.Message.Contains("Injected failure at transaction step " + step),
                            "Wrong fault message: " + error.Message);
                    }
                    finally { ClearFault(); }
                    if (step != "rollback-finish" && !uninstallSteps.Contains(step))
                        Require(!Directory.Exists(LocalStudioDevelopment.Folder(manager.ModsRoot))
                            || !Directory.GetFiles(LocalStudioDevelopment.Folder(manager.ModsRoot), ".transaction*.json").Any(),
                            "Fault left an un-aborted journal before refresh: " + step);
                    AssertConsistent(manager);
                    // Only the last step comes after the older build has been activated.
                    var expected = step == "rollback-finish" ? "first build" : "second build";
                    Require(ModPayload(manager, "dev-pack").Contains(expected),
                        "Failed rollback at " + step + " left the wrong build.");
                    RequireAdmitted(manager, "after a failed rollback at " + step);
                }
                finally { ClearFault(); Directory.Delete(root, true); }
            }

            // Uninstall of a local build, crashed at every step.
            foreach (var step in uninstallSteps)
            {
                var root = NewRoot("fault-uninstall-" + step);
                try
                {
                    var manager = NewManager(root);
                    var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "fault " + step);
                    var runtime = WriteRuntime(root, "mw3.exe", "authored runtime executable");
                    var preparation = Path.Combine(root, "preparation");
                    Directory.CreateDirectory(preparation);
                    var installed = await manager.InstallLocalModStudioDevelopmentAsync(archive,
                        RequestFor(archive, preparation, runtime));
                    manager.RefreshPacks();
                    InjectFault(step);
                    try
                    {
                        manager.UninstallPack(manager.Packs.Single(p => p.Id == "dev-pack"));
                        throw new Exception("Injected failure at " + step + " did not fire.");
                    }
                    catch (InvalidDataException error)
                    {
                        Require(error.Message.Contains("Injected failure at transaction step " + step),
                            "Wrong fault message: " + error.Message);
                    }
                    finally { ClearFault(); }
                    AssertConsistent(manager);
                    var shouldRemain = step is "uninstall-ticks" or "uninstall-delete-rollback" or "uninstall-delete-target";
                    Require(manager.Packs.Any(pack => pack.Id == "dev-pack") == shouldRemain,
                        "Uninstall fault kept the wrong activation at " + step);
                    AssertPackFiles(root, "dev-pack", shouldRemain ? "dev.mw3pack" : null, "uninstall fault " + step);
                    AssertPackFiles(root, ".rollback-dev-pack", null, "uninstall fault " + step);
                }
                finally { ClearFault(); Directory.Delete(root, true); }
            }
        }
    }
}
