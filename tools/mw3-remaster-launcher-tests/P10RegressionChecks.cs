using System.Diagnostics;
using System.Reflection;
using System.IO;
using System.IO.Compression;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncherTests;

public static partial class LocalStudioDevelopmentChecks
{
    public static int RunP10Regressions()
    {
        var cases = new (string Name, Func<Task> Run)[]
        {
            ("finding 1: mixed library receipt loss", () => MixedLibraryAdmission(false)),
            ("finding 1: mixed library runtime mismatch", () => MixedLibraryAdmission(true)),
            ("finding 1: native-readable reserved metadata cannot bypass admission", NativeReadableReservedAdmission),
            ("finding 2: admitted Studio launch selection", AdmittedLaunchSelection),
            ("finding 3: legacy schema 1 reserved version", () => LegacyReservedVersion(1)),
            ("finding 3: legacy schema 2 reserved version", () => LegacyReservedVersion(2)),
            ("finding 5: partial receipt swap exception", PartialReceiptSwap),
            ("finding 5: interrupted receipt swap on disk", InterruptedReceiptSwap),
            ("finding 6: interrupted replacement activation", InterruptedReplacement),
            ("finding 7: interrupted uninstall revokes receipts", InterruptedUninstall),
            ("finding 8: gameplay re-enable receipt loss", () => GameplayReEnable(false)),
            ("finding 8: gameplay re-enable changed payload", () => GameplayReEnable(true)),
            ("finding 9: unreadable ordinary optional pack", UnreadableOrdinarySelection),
            ("ordinary gameplay re-enable preserves ticks with a locked manifest", OrdinaryGameplayReEnable),
            ("ordinary gameplay re-enable preserves ticks with malformed metadata", OrdinaryMalformedGameplayReEnable),
            ("legacy interrupted release replacement preserves admission", LegacyInterruptedReleaseReplacement),
            ("ordinary startup does not read payload or runtime bytes", OrdinarySelectionCost),
            ("locked stale receipts and read-only admission", LockedStaleReceiptAndReadOnlyAdmission),
            ("locked unrelated helpers isolate ordinary and Studio operations", LockedHelpersAreIsolated),
            ("packs disabled do not lock storage", PacksOffSkipsStorageLock),
            ("pending receipts cannot resurrect authorization", PendingReceiptCannotResurrect),
            ("failed commit write aborts immediately", FailedCommitWriteAborts),
            ("pending cleanup survives abort failure", PendingCleanupSurvivesAbortFailure),
            ("rollback receipt copy is atomic", AtomicRollbackReceiptCopy),
            ("legacy journals preserve both ordinary folders", LegacyJournalsPreserveOrdinaryFolders),
            ("transaction recovery at every disk boundary", EveryTransactionBoundary),
            ("detached deletion recovery at every disk step", DetachedDeletionRecovery)
        };
        var failed = 0;
        foreach (var test in cases)
        {
            try { test.Run().GetAwaiter().GetResult(); Console.WriteLine("PASS " + test.Name); }
            catch (Exception error)
            {
                failed++;
                Console.WriteLine("FAIL " + test.Name + ": " + error.GetType().Name + ": " + error.Message);
            }
        }
        Console.WriteLine($"P10 launcher regressions: {cases.Length - failed} passed, {failed} failed, 0 skipped.");
        return failed == 0 ? 0 : 1;
    }

    public static async Task<int> RunCompatibilityRegressions()
    {
        var cases = new (string Name, Func<Task> Run)[]
        {
            ("ordinary locked-manifest gameplay re-enable", OrdinaryGameplayReEnable),
            ("legacy interrupted development-to-release activation", LegacyInterruptedReleaseReplacement),
            ("ordinary malformed-metadata gameplay re-enable", OrdinaryMalformedGameplayReEnable),
            ("native-readable reserved metadata admission", NativeReadableReservedAdmission)
        };
        var failed = 0;
        foreach (var test in cases)
        {
            try { await test.Run(); Console.WriteLine("PASS " + test.Name); }
            catch (Exception error)
            {
                failed++;
                Console.WriteLine("FAIL " + test.Name + ": " + error.GetType().Name + ": " + error.Message);
            }
        }
        Console.WriteLine($"P10 compatibility regressions: {cases.Length - failed} passed, {failed} failed, 0 skipped.");
        return failed == 0 ? 0 : 1;
    }

    private static async Task<(PackManager Manager, PackManifest Pack, string Runtime)> MixedLibrary(string root)
    {
        var manager = NewManager(root);
        var runtime = WriteRuntime(root, "runtime.bin", "authored runtime A");
        var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
        var ordinary = BuildArchive(Path.Combine(root, "ordinary.mw3pack"), "ordinary-pack", "1.0.0", "1.0.0", "ordinary");
        await manager.InstallPackAsync(ordinary);
        var archive = BuildArchive(Path.Combine(root, "development.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "development");
        var pack = await manager.InstallLocalModStudioDevelopmentAsync(archive, RequestFor(archive, preparation, runtime));
        manager.RefreshPacks();
        return (manager, pack, runtime);
    }

    private static async Task MixedLibraryAdmission(bool changeRuntime)
    {
        var root = NewRoot("mixed-library");
        try
        {
            var (manager, pack, runtime) = await MixedLibrary(root);
            Require(manager.ReadEntryTicks(pack).Any(tick => tick.IsTicked), "Fixture has no enabled gameplay tick.");
            Require(manager.GetActivePackDirectories().Count == 0, "Schema 3 must reach native discovery through the library.");
            if (changeRuntime) File.WriteAllText(runtime, "authored runtime B");
            else File.Delete(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, pack.Id));
            Expect<InvalidOperationException>(() => NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root,
                false, manager.GetActivePackDirectories(), runtime), "Normal PLAY exposed a refused development pack through a mixed library.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task NativeReadableReservedAdmission()
    {
        var root = NewRoot("native-readable-reserved");
        try
        {
            var (manager, pack, runtime) = await MixedLibrary(root);
            File.Delete(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, pack.Id));
            var manifestPath = Path.Combine(pack.DirectoryPath, "pack.json");
            var manifest = JsonNode.Parse(File.ReadAllText(manifestPath))!.AsObject();
            // Native gameplay discovery ignores unknown root fields while retaining this layout.
            Require(manifest["schema_version"]!.GetValue<int>() == 3
                && manifest["id"]!.GetValue<string>() == pack.Id
                && manifest["game_id"]!.GetValue<string>() == "mw3"
                && manifest["gameplay"]!["root"]!.GetValue<string>() == "mod"
                && manifest["min_engine_version"]!.GetValue<string>() == "0.0.0"
                && File.Exists(Path.Combine(pack.DirectoryPath, "mod", "mod.txt")),
                "The fixture lost its native-readable gameplay fields.");
            foreach (var variant in new[] { "unknown root field", "launcher size limit",
                "UTF-8 BOM", "escaped property" })
            {
                var largerThanLauncherLimit = variant == "launcher size limit";
                manifest["unknown_root_field"] = largerThanLauncherLimit
                    ? JsonValue.Create(new string('x', PackStorage.MaxJsonBytes)) : JsonValue.Create(true);
                var serialized = manifest.ToJsonString();
                if (variant == "escaped property")
                    serialized = serialized.Replace("\"min_engine_version\"",
                        "\"min_engine_\\u0076ersion\"", StringComparison.Ordinal);
                var manifestBytes = Encoding.UTF8.GetBytes(serialized);
                if (variant == "UTF-8 BOM")
                    manifestBytes = Encoding.UTF8.GetPreamble().Concat(manifestBytes).ToArray();
                File.WriteAllBytes(manifestPath, manifestBytes);
                if (variant == "escaped property")
                {
                    var written = File.ReadAllBytes(manifestPath);
                    Require(Encoding.UTF8.GetString(written).Contains(
                        "\"min_engine_\\u0076ersion\"", StringComparison.Ordinal),
                        "The escaped-property fixture did not write a JSON escape to disk.");
                    using var parsed = JsonDocument.Parse(written);
                    Require(parsed.RootElement.GetProperty("min_engine_version").GetString() == "0.0.0",
                        "The escaped property did not resolve to the reserved minimum engine version.");
                }
                var bytes = new FileInfo(manifestPath).Length;
                Require(bytes < 4 * 1024 * 1024 && (!largerThanLauncherLimit || bytes > PackStorage.MaxJsonBytes),
                    "The fixture does not fit the native discovery metadata limit.");
                Expect<InvalidOperationException>(() => NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root,
                    false, manager.GetActivePackDirectories(), runtime),
                    "Mixed-library selection exposed native-readable reserved content after C# schema refusal: "
                    + variant);
            }
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task AdmittedLaunchSelection()
    {
        var root = NewRoot("studio-selection");
        try
        {
            var (manager, pack, runtime) = await MixedLibrary(root);
            // Studio appends its installed directory even though normal PLAY gets schema 3 from the library.
            var directories = manager.GetActivePackDirectories().Append(pack.DirectoryPath).ToArray();
            var selected = NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false, directories, runtime);
            Require(selected.LibraryArguments.SequenceEqual(new[] { "--pack-library", manager.ModsRoot }),
                "Studio launch did not expose the admitted schema 3 library.");
            Require(selected.Models.Count == 0 && selected.Environments.Count == 0 && selected.UiPacks.Count == 0
                && selected.SkinPacks.Count == 0, "A schema 3 pack entered a legacy selector.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static string LegacyArchive(string path, int schema, string minimum)
    {
        var payload = Encoding.UTF8.GetBytes("authored mesh");
        var registry = Encoding.UTF8.GetBytes("""{"schema_version":2,"payload_profile":"prepared-native-v1","models":[{"environment":{"MW34_ORION_MESH":"payload/mesh.bin"}}]}""");
        using var archive = ZipFile.Open(path, ZipArchiveMode.Create);
        void Write(string name, byte[] bytes) { using var stream = archive.CreateEntry(name).Open(); stream.Write(bytes); }
        var files = new Dictionary<string, object>();
        foreach (var (name, bytes) in new[] { ("payload/mesh.bin", payload), ("models/models.json", registry) })
        {
            files[name] = new { bytes = bytes.Length, sha256 = Sha256Hex(bytes) };
            Write(name, bytes);
        }
        Write("pack.json", JsonSerializer.SerializeToUtf8Bytes(new
        {
            schema_version = schema, id = "legacy-pack", name = "Legacy", version = "1.0.0", min_engine_version = minimum,
            native_payload = new { profile = "prepared-native-v1", registry = "models/models.json", path_base = "pack-root" }, files
        }));
        return path;
    }

    private static async Task LegacyReservedVersion(int schema)
    {
        var root = NewRoot("legacy-reserved-" + schema);
        try
        {
            var manager = NewManager(root);
            // Prove this is a valid legacy pack first, so refusal cannot come from a bad fixture.
            await manager.InstallPackAsync(LegacyArchive(Path.Combine(root, "release.mw3pack"), schema, "1.0.0"));
            manager.UninstallPack(manager.Packs.Single());
            var archive = LegacyArchive(Path.Combine(root, "reserved.mw3pack"), schema, "0.0.0");
            var rejected = false;
            try { await manager.InstallPackAsync(archive); }
            catch (InvalidDataException error) when (error.Message.StartsWith(PackCheck.ReservedEngineVersionCode + ":")) { rejected = true; }
            Require(rejected, "Ordinary install accepted a reserved legacy schema " + schema + " pack.");
            var installed = Path.Combine(manager.ModsRoot, "legacy-pack");
            ZipFile.ExtractToDirectory(archive, installed);
            manager.RefreshPacks();
            Require(manager.Packs.Count == 0 && manager.DiscoveryErrors.Count == 1, "Discovery admitted reserved legacy content.");
            Expect<InvalidOperationException>(() => NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root,
                false, [installed], WriteRuntime(root, "runtime.bin", "authored runtime")), "Launch admitted reserved legacy content.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task<(PackManager Manager, PackManifest Pack, string First, string Second, string Runtime)>
        TwoDevelopmentBuilds(string root)
    {
        var manager = NewManager(root);
        var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
        var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
        var first = BuildArchive(Path.Combine(root, "a.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "first working build");
        var second = BuildArchive(Path.Combine(root, "b.mw3pack"), "dev-pack", "1.1.0", "0.0.0", "second working build");
        await manager.InstallLocalModStudioDevelopmentAsync(first, RequestFor(first, preparation, runtime));
        var pack = await manager.InstallLocalModStudioDevelopmentAsync(second, RequestFor(second, preparation, runtime));
        return (manager, pack, first, second, runtime);
    }

    private static void RequireWorkingPack(PackManager manager, string runtime, string dataRoot)
    {
        manager.RefreshPacks();
        Require(manager.Packs.Any(pack => pack.Id == "dev-pack"), "Recovery stranded every working development build.");
        var active = manager.Packs.Single(pack => pack.Id == "dev-pack");
        Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, active.DirectoryPath, out _, out var error),
            "Recovery lost the working pack's receipt: " + error);
        // The real launch admission path: one selection snapshot with the tested runtime.
        NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), dataRoot, false,
            [active.DirectoryPath], runtime);
    }

    private static async Task PartialReceiptSwap()
    {
        var root = NewRoot("receipt-swap-locked");
        try
        {
            var (manager, pack, _, _, runtime) = await TwoDevelopmentBuilds(root);
            var saved = Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".rollback-dev-pack.json");
            using (var held = new FileStream(saved, FileMode.Open, FileAccess.Read, FileShare.None))
                Expect<IOException>(() => manager.RollbackPack(pack), "The locked rollback receipt did not stop its move.");
            RequireWorkingPack(manager, runtime, root);
            Require(ModPayload(manager, "dev-pack").Contains("second working build"), "Failed rollback changed the active pack.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task InterruptedReceiptSwap()
    {
        var root = NewRoot("receipt-swap-interrupted");
        try
        {
            var (manager, _, _, _, runtime) = await TwoDevelopmentBuilds(root);
            Directory.Move(Path.Combine(manager.ModsRoot, "dev-pack"), Path.Combine(manager.ModsRoot, ".staging-interrupted"));
            var receipt = LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack");
            File.Move(receipt, Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".pending-interrupted.json"));
            var secondHash = Sha256File(Path.Combine(manager.ModsRoot, ".staging-interrupted", "pack.json"));
            RequireWorkingPack(manager, runtime, root);
            Require(File.Exists(Path.Combine(manager.ModsRoot, ".staging-interrupted", "pack.json")),
                "Legacy recovery discarded stranded pack files.");
            Require(Directory.GetFiles(LocalStudioDevelopment.Folder(manager.ModsRoot), ".pending-*").Length == 0,
                "Legacy pending authorization remained reusable.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task InterruptedReplacement()
    {
        var root = NewRoot("replacement-interrupted");
        try
        {
            var (manager, _, _, _, runtime) = await TwoDevelopmentBuilds(root);
            var receipt = LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack");
            var secondReceipt = StudioDevelopmentReceipt.ParseStrict(File.ReadAllBytes(receipt));
            LocalStudioDevelopment.WritePending(manager.ModsRoot, secondReceipt);
            var previousReceipt = Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".rollback-dev-pack.json");
            File.Copy(previousReceipt, receipt, overwrite: true);
            // Without a journal, a pending file cannot authorize a later installation of B.
            manager.RefreshPacks();
            Require(!LocalStudioDevelopment.TryAdmit(manager.ModsRoot,
                Path.Combine(manager.ModsRoot, "dev-pack"), out _, out _),
                "An orphan pending receipt authorized a development pack.");
            Require(ModPayload(manager, "dev-pack").Contains("second working build"),
                "Refusing orphan authorization changed the active files.");
            AssertPackFiles(root, ".rollback-dev-pack", "a.mw3pack", "orphan pending receipt");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task InterruptedUninstall()
    {
        var root = NewRoot("uninstall-interrupted");
        try
        {
            var (manager, pack, _, second, _) = await TwoDevelopmentBuilds(root);
            Directory.Delete(pack.DirectoryPath, true);
            var rollback = Path.Combine(manager.ModsRoot, ".rollback-dev-pack");
            Directory.Delete(rollback, true);
            manager.RefreshPacks();
            Require(LocalStudioDevelopment.Read(manager.ModsRoot, "dev-pack") is null,
                "Uninstall recovery retained reusable active authorization without payload bytes.");
            Require(!File.Exists(Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".rollback-dev-pack.json")),
                "Uninstall recovery retained reusable rollback authorization.");
            ZipFile.ExtractToDirectory(second, pack.DirectoryPath);
            manager.RefreshPacks();
            Require(manager.Packs.Count == 0 && !LocalStudioDevelopment.TryAdmit(manager.ModsRoot, pack.DirectoryPath, out _, out _),
                "Copying bytes back resurrected development authorization after uninstall.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task GameplayReEnable(bool changePayload)
    {
        var root = NewRoot("gameplay-re-enable");
        try
        {
            var (manager, pack, _) = await MixedLibrary(root);
            var entry = new PackCampaignEntry("ia", "Instant Action");
            manager.SetEntryTick(pack, entry, false);
            var tickFile = Path.Combine(manager.EntryTicks.WriteDirectory, "campaigns", "ia", "mods.txt");
            var before = File.ReadAllBytes(tickFile);
            if (changePayload) File.AppendAllText(Path.Combine(pack.DirectoryPath, "mod", "mod.txt"), "changed");
            else File.Delete(LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, pack.Id));
            var refused = false;
            try { manager.SetEntryTick(pack, entry, true); }
            catch (Exception error) when (error is InvalidDataException or InvalidOperationException) { refused = true; }
            Require(refused, "A stale gameplay UI row re-enabled unadmitted development bytes.");
            Require(File.ReadAllBytes(tickFile).SequenceEqual(before), "Refused tick changed the campaign file.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task UnreadableOrdinarySelection()
    {
        var root = NewRoot("ordinary-locked");
        try
        {
            var manager = NewManager(root);
            var pack = await manager.InstallPackAsync(LegacyArchive(Path.Combine(root, "ordinary.mw3pack"), 2, "1.0.0"));
            var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
            using var held = new FileStream(Path.Combine(pack.DirectoryPath, "pack.json"), FileMode.Open, FileAccess.Read, FileShare.None);
            var selected = NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false, [pack.DirectoryPath], runtime);
            Require(selected.Models.Count == 0 && selected.UiPacks.Count == 0 && selected.SkinPacks.Count == 0,
                "An unreadable optional pack was selected.");
        }
        finally { Directory.Delete(root, true); }
    }

    public static Task OrdinaryGameplayReEnable() => OrdinaryGameplayReEnableMetadata(malformed: false);

    private static Task OrdinaryMalformedGameplayReEnable() => OrdinaryGameplayReEnableMetadata(malformed: true);

    private static async Task OrdinaryGameplayReEnableMetadata(bool malformed)
    {
        var root = NewRoot("ordinary-gameplay-locked");
        try
        {
            var (manager, _, _) = await MixedLibrary(root);
            var pack = manager.Packs.Single(candidate => candidate.Id == "ordinary-pack");
            var entry = new PackCampaignEntry("ia", "Instant Action");
            manager.SetEntryTick(pack, entry, false);
            var tickFile = Path.Combine(manager.EntryTicks.WriteDirectory, "campaigns", "ia", "mods.txt");
            var preserved = Encoding.UTF8.GetBytes("; keep the existing comment\r\nmod=dev-pack\r\nunknown=value\n");
            File.WriteAllBytes(tickFile, preserved);
            var manifestPath = Path.Combine(pack.DirectoryPath, "pack.json");
            if (malformed) File.WriteAllText(manifestPath, "{ malformed metadata");
            using var manifest = malformed ? null : new FileStream(manifestPath,
                FileMode.Open, FileAccess.Read, FileShare.None);
            using var payload = new FileStream(Path.Combine(pack.DirectoryPath, "mod", "mod.txt"),
                FileMode.Open, FileAccess.Read, FileShare.None);

            manager.SetEntryTick(pack, entry, true);

            var after = File.ReadAllBytes(tickFile);
            Require(after.AsSpan().StartsWith(preserved), "Ordinary re-enable changed other tick-file bytes.");
            Require(Encoding.UTF8.GetString(after).Split('\n')
                .Count(line => line.TrimEnd('\r') == "mod=ordinary-pack") == 1,
                "An unreadable ordinary manifest prevented its cached gameplay row from enabling.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task LegacyInterruptedReleaseReplacement()
    {
        var root = NewRoot("legacy-release-replacement");
        try
        {
            var manager = NewManager(root);
            var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
            var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
            var development = BuildArchive(Path.Combine(root, "development.mw3pack"), "dev-pack", "1.0.0",
                "0.0.0", "working development build");
            var release = BuildArchive(Path.Combine(root, "release.mw3pack"), "dev-pack", "1.1.0",
                "1.0.0", "working ordinary release");
            await manager.InstallLocalModStudioDevelopmentAsync(development,
                RequestFor(development, preparation, runtime));
            await manager.InstallPackAsync(release);
            var receiptFolder = LocalStudioDevelopment.Folder(manager.ModsRoot);
            Require(!File.Exists(Path.Combine(receiptFolder, ".transaction-dev-pack.json")), "Fixture retained a transaction journal.");
            var saved = Path.Combine(receiptFolder, ".rollback-dev-pack.json");
            var active = LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack");
            // Older activation could stop after installing release bytes but before clearing authorization.
            File.Copy(saved, active);

            manager.RefreshPacks();

            Require(manager.Packs.Count == 1 && manager.Packs.Single().Version == "1.1.0"
                && !manager.Packs.Single().IsLocalStudioDevelopment,
                "Legacy interrupted release activation stranded the working ordinary pack.");
            Require(!File.Exists(active), "The ordinary release retained active development authorization.");
            manager.RollbackPack(manager.Packs.Single());
            var restored = manager.Packs.Single();
            Require(restored.Version == "1.0.0" && restored.IsLocalStudioDevelopment,
                "The previous development version lost its rollback identity.");
            Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, restored.DirectoryPath, out _, out var reason),
                "Legacy release activation lost retained development admission: " + reason);
            NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false, [restored.DirectoryPath], runtime);
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task OrdinarySelectionCost()
    {
        var root = NewRoot("ordinary-no-payload-preflight");
        try
        {
            var manager = NewManager(root);
            var pack = await manager.InstallPackAsync(LegacyArchive(Path.Combine(root, "ordinary.mw3pack"), 2, "1.0.0"));
            var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
            using var heldPayload = new FileStream(Path.Combine(pack.DirectoryPath, "payload", "mesh.bin"),
                FileMode.Open, FileAccess.Read, FileShare.None);
            using var heldRuntime = new FileStream(runtime, FileMode.Open, FileAccess.Read, FileShare.None);
            var selected = NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false, [pack.DirectoryPath], runtime);
            Require(selected.Models.SequenceEqual(new[] { pack.DirectoryPath }) && selected.LibraryArguments.Count == 0,
                "Ordinary selection changed or introduced payload/runtime hashing at startup.");
        }
        finally { Directory.Delete(root, true); }
    }

    private static readonly (string Name, string[] Boundaries)[] TransactionScenarios =
    [
        ("fresh-development", ["journal-begin", "install-previous-cleared", "receipt-pending-written",
            "install-activated", "receipt-committed", "journal-commit", "journal-cleared"]),
        ("replace-development", ["journal-begin", "install-previous-cleared", "receipt-rollback-copied",
            "receipt-pending-written", "install-previous-moved", "install-activated", "receipt-committed",
            "journal-commit", "journal-cleared"]),
        ("release-to-development", ["journal-begin", "install-previous-cleared", "receipt-rollback-copied",
            "receipt-pending-written", "install-previous-moved", "install-activated", "receipt-committed",
            "journal-commit", "journal-cleared"]),
        ("development-to-release", ["journal-begin", "install-previous-cleared", "receipt-rollback-copied",
            "install-previous-moved", "install-activated", "receipt-active-deleted", "journal-commit", "journal-cleared"]),
        ("rollback-development", ["journal-begin", "rollback-active-held", "receipt-active-held",
            "receipt-rollback-activated", "receipt-held-retained", "rollback-previous-activated",
            "journal-commit", "rollback-held-retained", "journal-cleared"]),
        ("rollback-to-development", ["journal-begin", "rollback-active-held", "receipt-rollback-activated",
            "rollback-previous-activated", "journal-commit", "rollback-held-retained", "journal-cleared"]),
        ("rollback-to-release", ["journal-begin", "rollback-active-held", "receipt-active-held", "receipt-held-retained",
            "rollback-previous-activated", "journal-commit", "rollback-held-retained", "journal-cleared"]),
        ("uninstall-development", ["journal-begin", "receipt-active-revoked", "receipt-rollback-revoked",
            "uninstall-authorization-revoked", "uninstall-rollback-deleted", "uninstall-target-deleted", "journal-cleared"])
    ];

    private static async Task PrepareTransactionScenario(string root, string scenario)
    {
        var manager = NewManager(root);
        var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
        var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
        var firstRelease = scenario is "release-to-development" or "rollback-to-release";
        var secondRelease = scenario is "development-to-release" or "rollback-to-development";
        var first = BuildArchive(Path.Combine(root, "a.mw3pack"), "dev-pack", "1.0.0",
            firstRelease ? "1.0.0" : "0.0.0", "first working build");
        var second = BuildArchive(Path.Combine(root, "b.mw3pack"), "dev-pack", "1.1.0",
            secondRelease ? "1.0.0" : "0.0.0", "second working build");
        if (scenario == "fresh-development") return;
        if (scenario == "replace-development")
        {
            var retained = BuildArchive(Path.Combine(root, "retained.mw3pack"), "dev-pack", "0.9.0",
                "0.0.0", "previous retained working build");
            await manager.InstallLocalModStudioDevelopmentAsync(retained, RequestFor(retained, preparation, runtime));
        }
        if (firstRelease) await manager.InstallPackAsync(first);
        else await manager.InstallLocalModStudioDevelopmentAsync(first, RequestFor(first, preparation, runtime));
        if (scenario.StartsWith("rollback-", StringComparison.Ordinal) || scenario == "uninstall-development")
        {
            if (secondRelease) await manager.InstallPackAsync(second);
            else await manager.InstallLocalModStudioDevelopmentAsync(second, RequestFor(second, preparation, runtime));
        }
    }

    public static async Task<int> RunTransactionChild(string root, string scenario, string stop)
    {
        var recovery = scenario == "recover";
        var trace = Path.Combine(root, recovery ? "recovery-boundaries.txt" : "boundaries.txt");
        File.WriteAllText(trace, "");
        var step = 0;
        Action<string> observe = boundary =>
        {
            File.AppendAllText(trace, boundary + "\n");
            step++;
            // Exit skips all catches and finally blocks, including recovery's own cleanup.
            if (boundary == stop || stop == "#" + step) Environment.Exit(73);
        };
        if (recovery)
            typeof(PackStorage).GetField("TransactionObserver", BindingFlags.NonPublic | BindingFlags.Static)!
                .SetValue(null, observe);
        var manager = NewManager(root);
        manager.RefreshPacks();
        if (recovery) return 0;
        var runtime = Path.Combine(root, "runtime.bin");
        var preparation = Path.Combine(root, "preparation");
        typeof(PackStorage).GetField("TransactionObserver", BindingFlags.NonPublic | BindingFlags.Static)!
            .SetValue(null, observe);
        if (scenario == "abort-fresh-development") InjectFault("activated");
        if (scenario == "uninstall-development") manager.UninstallPack(manager.Packs.Single());
        else if (scenario.StartsWith("rollback-", StringComparison.Ordinal)) manager.RollbackPack(manager.Packs.Single());
        else
        {
            var archive = Path.Combine(root, "b.mw3pack");
            if (scenario == "development-to-release") await manager.InstallPackAsync(archive);
            else await manager.InstallLocalModStudioDevelopmentAsync(archive, RequestFor(archive, preparation, runtime));
        }
        return 0;
    }

    private static async Task RunStoppedTransaction(string root, string scenario, string stop)
    {
        var start = new ProcessStartInfo(Environment.ProcessPath!)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true
        };
        foreach (var argument in new[] { "--p10-transaction-child", root, scenario, stop }) start.ArgumentList.Add(argument);
        using var child = Process.Start(start) ?? throw new Exception("The transaction check child did not start.");
        var output = child.StandardOutput.ReadToEndAsync();
        var errors = child.StandardError.ReadToEndAsync();
        try { await child.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(40)); }
        catch (TimeoutException) { child.Kill(entireProcessTree: true); throw; }
        Require(child.ExitCode == (stop.Length == 0 ? 0 : 73),
            "Transaction child did not stop at " + scenario + "/" + stop + ": " + await output + await errors);
    }

    private static void AssertRecoveredTransaction(string root, string scenario, string boundary)
    {
        var manager = NewManager(root);
        manager.RefreshPacks();
        manager.RefreshPacks(); // Recovery itself is safe to repeat.
        var rollbackOperation = scenario.StartsWith("rollback-", StringComparison.Ordinal);
        var activated = rollbackOperation
            ? boundary is "rollback-previous-activated" or "journal-commit" or "rollback-held-retained" or "journal-cleared"
            : boundary is "install-activated" or "receipt-committed" or "receipt-active-deleted" or "journal-commit" or "journal-cleared";
        var uninstall = scenario == "uninstall-development";
        var targetRemoved = uninstall && boundary is ("uninstall-target-deleted" or "journal-cleared");
        var shouldBeAbsent = targetRemoved || scenario == "fresh-development" && !activated;
        string? activeArchive = null;
        if (!shouldBeAbsent)
        {
            if (uninstall) activeArchive = "b.mw3pack";
            else if (rollbackOperation == activated) activeArchive = "a.mw3pack";
            else activeArchive = "b.mw3pack";
        }
        string? rollbackArchive = null;
        if (rollbackOperation) rollbackArchive = activated ? "b.mw3pack" : "a.mw3pack";
        else if (uninstall)
        {
            if (boundary is not ("uninstall-rollback-deleted" or "uninstall-target-deleted" or "journal-cleared"))
                rollbackArchive = "a.mw3pack";
        }
        else if (scenario != "fresh-development")
        {
            if (activated) rollbackArchive = "a.mw3pack";
            else if (scenario == "replace-development") rollbackArchive = "retained.mw3pack";
        }
        AssertPackFiles(root, "dev-pack", activeArchive, scenario + "/" + boundary);
        AssertPackFiles(root, ".rollback-dev-pack", rollbackArchive, scenario + "/" + boundary);
        Require(manager.Packs.Count == (shouldBeAbsent ? 0 : 1),
            "Recovery stranded the working pack at " + scenario + "/" + boundary);
        var runtime = Path.Combine(root, "runtime.bin");
        if (!shouldBeAbsent)
        {
            var active = manager.Packs.Single();
            var rollback = scenario.StartsWith("rollback-", StringComparison.Ordinal);
            var expectedVersion = "1.1.0";
            if (!uninstall && activated == rollback) expectedVersion = "1.0.0";
            Require(active.Version == expectedVersion, "Recovery chose the wrong working version at " + scenario + "/" + boundary);
            if (PackCheck.IsReservedEngineVersion(active.MinEngineVersion))
                Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, active.DirectoryPath, out _, out var reason),
                    "Recovery lost active admission at " + scenario + "/" + boundary + ": " + reason);
            NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false,
                manager.GetActivePackDirectories().Append(active.DirectoryPath), runtime);
            if (rollbackArchive is not null)
            {
                // Real rollback proves the retained bytes still have the authorization they need.
                manager.RollbackPack(active);
                var restored = manager.Packs.Single();
                NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false,
                    manager.GetActivePackDirectories().Append(restored.DirectoryPath), runtime);
            }
        }
        else
        {
            Require(LocalStudioDevelopment.Read(manager.ModsRoot, "dev-pack") is null,
                "Absent payload retained reusable authorization at " + scenario + "/" + boundary);
            Require(!File.Exists(Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".rollback-dev-pack.json")),
                "Absent payload retained rollback authorization at " + scenario + "/" + boundary);
            if (scenario == "uninstall-development")
            {
                ZipFile.ExtractToDirectory(Path.Combine(root, "b.mw3pack"), Path.Combine(manager.ModsRoot, "dev-pack"));
                manager.RefreshPacks();
                Require(manager.Packs.Count == 0, "Uninstall authorization was reusable after re-extraction.");
                Expect<InvalidOperationException>(() => NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root,
                    false, [], runtime), "An unreceipted re-extracted uninstall target entered launch selection.");
                Directory.Delete(Path.Combine(manager.ModsRoot, "dev-pack"), true);
            }
        }
        var refused = BuildArchive(Path.Combine(root, "unreceipted.mw3pack"), "refused-probe", "1.0.0", "0.0.0", "no receipt");
        var probeDirectory = Path.Combine(manager.ModsRoot, "refused-probe");
        ZipFile.ExtractToDirectory(refused, probeDirectory);
        manager.RefreshPacks();
        Require(manager.Packs.All(pack => pack.Id != "refused-probe"), "Recovery listed an unreceipted probe.");
        Expect<InvalidOperationException>(() => NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root,
            false, manager.GetActivePackDirectories(), runtime), "Unreceipted bytes entered production library selection.");
        var receiptFolder = LocalStudioDevelopment.Folder(manager.ModsRoot);
        if (Directory.Exists(receiptFolder))
            Require(!File.Exists(Path.Combine(receiptFolder, ".transaction-dev-pack.json"))
                && Directory.GetFiles(receiptFolder, ".pending-*").Length == 0,
                "Recovery left unresolved transaction evidence at " + scenario + "/" + boundary);
    }

    private static async Task EveryTransactionBoundary()
    {
        var count = 0;
        foreach (var (scenario, boundaries) in TransactionScenarios)
        {
            var traceRoot = NewRoot("trace-" + scenario);
            try
            {
                await PrepareTransactionScenario(traceRoot, scenario);
                await RunStoppedTransaction(traceRoot, scenario, "");
                var actual = File.ReadAllLines(Path.Combine(traceRoot, "boundaries.txt"));
                Require(actual.Where(boundaries.Contains).SequenceEqual(boundaries), "The enumerated transaction boundaries changed for " + scenario
                    + ": " + string.Join(", ", actual));
            }
            finally { Directory.Delete(traceRoot, true); }
            foreach (var boundary in boundaries)
            {
                var root = NewRoot("stop-" + scenario);
                try
                {
                    await PrepareTransactionScenario(root, scenario);
                    await RunStoppedTransaction(root, scenario, boundary);
                    await CheckInterruptedRecovery(root, scenario, boundary);
                    AssertRecoveredTransaction(root, scenario, boundary);
                    count++;
                    Console.WriteLine("PASS stopped transaction " + scenario + "/" + boundary);
                }
                finally { Directory.Delete(root, true); }
            }
        }
        Require(count == 64, "Not every documented transaction boundary was exercised.");
        Console.WriteLine("Transaction crash boundaries: 64 passed, 0 failed, 0 skipped across 8 scenarios.");
    }

    private static Dictionary<string, string>? PackFiles(string directory)
    {
        if (!Directory.Exists(directory)) return null;
        return Directory.GetFiles(directory, "*", SearchOption.AllDirectories).ToDictionary(
            file => Path.GetRelativePath(directory, file).Replace('\\', '/'), Sha256File,
            StringComparer.Ordinal);
    }

    private static void RequireSameFiles(Dictionary<string, string>? expected, string directory, string when)
    {
        var actual = PackFiles(directory);
        Require(expected is null ? actual is null : actual is not null
            && expected.Count == actual.Count && expected.All(file => actual.TryGetValue(file.Key, out var hash)
                && hash == file.Value), "Pack contents changed at " + when + ": " + directory);
    }

    private static void AssertPackFiles(string root, string slot, string? archive, string when)
    {
        Dictionary<string, string>? expected = null;
        if (archive is not null)
        {
            using var zip = ZipFile.OpenRead(Path.Combine(root, archive));
            expected = zip.Entries.Where(entry => !entry.FullName.EndsWith('/')).ToDictionary(
                entry => entry.FullName, entry =>
                {
                    using var stream = entry.Open();
                    return Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(stream)).ToLowerInvariant();
                }, StringComparer.Ordinal);
        }
        RequireSameFiles(expected, Path.Combine(NewManager(root).ModsRoot, slot), when);
    }

    private static void RequireReceiptMatchesFiles(string modsRoot, string slot)
    {
        var directory = Path.Combine(modsRoot, slot);
        if (!Directory.Exists(directory)) return;
        var manifest = PackStorage.ReadManifest(Path.Combine(directory, "pack.json"),
            LocalModStudioDevelopment.Development);
        if (!PackCheck.IsReservedEngineVersion(manifest.MinEngineVersion)) return;
        var file = slot.StartsWith(".rollback-", StringComparison.Ordinal)
            ? Path.Combine(LocalStudioDevelopment.Folder(modsRoot), slot + ".json")
            : LocalStudioDevelopment.ReceiptPath(modsRoot, slot);
        var receipt = StudioDevelopmentReceipt.ParseStrict(File.ReadAllBytes(file));
        Require(receipt.PackId == manifest.Id
            && receipt.InstalledManifestSha256 == Sha256File(Path.Combine(directory, "pack.json"))
            && receipt.FilesInventorySha256 == LocalStudioDevelopment.ComputeFilesInventorySha256(manifest)
            && PackCheck.CheckPack(directory, LocalModStudioDevelopment.Development).Count == 0,
            "Recovery lost the matching receipt for " + slot);
    }

    private static void CopyTaskFixture(string source, string destination)
    {
        Directory.CreateDirectory(destination);
        foreach (var directory in Directory.GetDirectories(source, "*", SearchOption.AllDirectories))
            Directory.CreateDirectory(Path.Combine(destination, Path.GetRelativePath(source, directory)));
        foreach (var file in Directory.GetFiles(source, "*", SearchOption.AllDirectories))
            File.Copy(file, Path.Combine(destination, Path.GetRelativePath(source, file)), overwrite: true);
    }

    // This deliberately uses only the folder operations of an older launcher. It never reads
    // or changes Studio helpers and runs while no new-launcher process holds storage.
    private static void OlderLauncherChange(string root, string change)
    {
        var manager = NewManager(root);
        var active = Path.Combine(manager.ModsRoot, "dev-pack");
        var previous = Path.Combine(manager.ModsRoot, ".rollback-dev-pack");
        void Install(string name, string version)
        {
            var archive = BuildArchive(Path.Combine(root, name + ".mw3pack"), "dev-pack", version,
                "1.0.0", name + " ordinary bytes");
            if (Directory.Exists(previous)) Directory.Delete(previous, true);
            if (Directory.Exists(active)) Directory.Move(active, previous);
            ZipFile.ExtractToDirectory(archive, active);
        }
        if (change == "remove")
        {
            if (Directory.Exists(active)) Directory.Delete(active, true);
            if (Directory.Exists(previous)) Directory.Delete(previous, true);
        }
        else if (change == "install") Install("older-release-a", "2.0.0");
        else if (change == "replace")
        {
            Install("older-release-a", "2.0.0");
            Install("older-release-b", "2.1.0");
        }
        else if (change == "reinstall")
        {
            Install("older-release-a", "2.0.0");
            Directory.Delete(active, true);
            ZipFile.ExtractToDirectory(Path.Combine(root, "older-release-a.mw3pack"), active);
        }
    }

    private static async Task CheckOlderLauncherInterleavings(string checkpoint, string when)
    {
        foreach (var change in new[] { "install", "replace", "remove", "reinstall" })
        {
            var root = NewRoot("old-" + change);
            try
            {
                CopyTaskFixture(checkpoint, root);
                OlderLauncherChange(root, change);
                var manager = NewManager(root);
                var active = Path.Combine(manager.ModsRoot, "dev-pack");
                var previous = Path.Combine(manager.ModsRoot, ".rollback-dev-pack");
                var expectedActive = PackFiles(active);
                var expectedPrevious = PackFiles(previous);
                for (var restart = 0; restart < 2; restart++)
                {
                    manager.RefreshPacks();
                    RequireSameFiles(expectedActive, active, when + "/" + change + "/active");
                    RequireSameFiles(expectedPrevious, previous, when + "/" + change + "/rollback");
                }
            }
            finally { Directory.Delete(root, true); }
        }
        await Task.CompletedTask;
    }

    private static async Task CheckInterruptedRecovery(string checkpoint, string scenario, string boundary)
    {
        await CheckOlderLauncherInterleavings(checkpoint, scenario + "/" + boundary);
        var traceRoot = NewRoot("recovery-trace");
        try
        {
            CopyTaskFixture(checkpoint, traceRoot);
            await RunStoppedTransaction(traceRoot, "recover", "");
            var steps = File.ReadAllLines(Path.Combine(traceRoot, "recovery-boundaries.txt"));
            for (var step = 1; step <= steps.Length; step++)
            {
                var root = NewRoot("recovery-stop");
                try
                {
                    CopyTaskFixture(checkpoint, root);
                    await RunStoppedTransaction(root, "recover", "#" + step);
                    await CheckOlderLauncherInterleavings(root, scenario + "/" + boundary + "/recovery#" + step);
                    // Cut off a second recovery too, then compare the final restart against
                    // the independently recovered trace, including the rollback copy.
                    var retry = NewRoot("recovery-retry");
                    try
                    {
                        CopyTaskFixture(root, retry);
                        await RunStoppedTransaction(retry, "recover", "");
                        var remaining = File.ReadAllLines(Path.Combine(retry, "recovery-boundaries.txt")).Length;
                        if (remaining > 0)
                        {
                            await RunStoppedTransaction(root, "recover", "#1");
                            await CheckOlderLauncherInterleavings(root, scenario + "/" + boundary + "/second-cut");
                        }
                    }
                    finally { Directory.Delete(retry, true); }
                    var manager = NewManager(root);
                    manager.RefreshPacks();
                    manager.RefreshPacks();
                    RequireReceiptMatchesFiles(manager.ModsRoot, "dev-pack");
                    RequireReceiptMatchesFiles(manager.ModsRoot, ".rollback-dev-pack");
                    Require(Directory.GetDirectories(manager.ModsRoot, ".studio-delete-*").Length == 0,
                        "Recovery did not finish deletion of detached folders.");
                    var baseline = NewManager(traceRoot);
                    RequireSameFiles(PackFiles(Path.Combine(baseline.ModsRoot, "dev-pack")),
                        Path.Combine(manager.ModsRoot, "dev-pack"), "recovery repeat active");
                    RequireSameFiles(PackFiles(Path.Combine(baseline.ModsRoot, ".rollback-dev-pack")),
                        Path.Combine(manager.ModsRoot, ".rollback-dev-pack"), "recovery repeat rollback");
                    Require(!Directory.GetFiles(LocalStudioDevelopment.Folder(manager.ModsRoot), ".transaction*.json").Any(),
                        "Recovery left its journal after " + scenario + "/" + boundary + "/" + step);
                }
                finally { Directory.Delete(root, true); }
            }
        }
        finally { Directory.Delete(traceRoot, true); }
    }

    private static async Task DetachedDeletionRecovery()
    {
        foreach (var slot in new[] { "active", "rollback", "incoming" })
        {
            var root = NewRoot("detached-" + slot);
            try
            {
                var scenario = slot == "incoming" ? "fresh-development" : "uninstall-development";
                await PrepareTransactionScenario(root, scenario);
                await RunStoppedTransaction(root, slot == "incoming" ? "abort-fresh-development" : scenario,
                    "deletion-detached-" + slot);
                await CheckInterruptedRecovery(root, scenario, "deletion-detached-" + slot);
            }
            finally { Directory.Delete(root, true); }
        }
    }


    private static async Task LockedStaleReceiptAndReadOnlyAdmission()
    {
        var root = NewRoot("locked-stale");
        try
        {
            var (manager, _, _, _, runtime) = await TwoDevelopmentBuilds(root);
            OlderLauncherChange(root, "install");
            var directory = Path.Combine(manager.ModsRoot, "dev-pack");
            var receipt = LocalStudioDevelopment.ReceiptPath(manager.ModsRoot, "dev-pack");
            var receiptBytes = File.ReadAllBytes(receipt);
            var expectedActive = PackFiles(directory);
            var previous = Path.Combine(manager.ModsRoot, ".rollback-dev-pack");
            var expectedPrevious = PackFiles(previous);
            foreach (var sharing in new[] { FileShare.None, FileShare.Read })
            {
                using (var helper = new FileStream(receipt, FileMode.Open, FileAccess.Read, sharing))
                using (var payload = new FileStream(Path.Combine(directory, "stripe.bwtex"),
                    FileMode.Open, FileAccess.Read, FileShare.None))
                using (var executable = new FileStream(runtime, FileMode.Open, FileAccess.Read, FileShare.None))
                {
                    // Neither admission nor fallback entry discovery owns storage here.
                    using var storage = PackStorage.Lock(manager.ModsRoot);
                    var manifest = LocalStudioDevelopment.ReadAdmittedManifest(manager.ModsRoot, directory);
                    manifest.DirectoryPath = directory;
                    Require(!manifest.IsLocalStudioDevelopment, "A stale helper changed ordinary admission.");
                    manager.ReadEntryTicks(manifest);
                    Require(File.Exists(receipt), "A metadata read removed a helper.");
                }
                // PLAY and cleanup have their own storage scope, after the reader releases it.
                using (var helper = new FileStream(receipt, FileMode.Open, FileAccess.Read, sharing))
                {
                    var selected = NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false, [directory], runtime);
                    Require(selected.LibraryArguments.Count == 2, "A locked stale receipt hid the ordinary library.");
                    manager.RefreshPacks();
                    Require(manager.Packs.Single().Version == "2.0.0", "Cleanup failure refused an ordinary pack.");
                }
                Require(File.ReadAllBytes(receipt).SequenceEqual(receiptBytes), "Read/failed cleanup changed a helper.");
                RequireSameFiles(expectedActive, directory, "locked stale receipt active");
                RequireSameFiles(expectedPrevious, previous, "locked stale receipt rollback");
            }
            // An unlocked read must also leave helper bytes alone. This catches the original
            // fallback-reader race without requiring a timing-sensitive thread schedule.
            var admitted = LocalStudioDevelopment.ReadAdmittedManifest(manager.ModsRoot, directory);
            admitted.DirectoryPath = directory;
            manager.ReadEntryTicks(admitted);
            Require(File.ReadAllBytes(receipt).SequenceEqual(receiptBytes), "Unlocked admission mutated a receipt.");
            // Legacy selectors accept ordinary folders independently of their spelling.
            foreach (var name in new[] { "MyPack", "My Pack" })
            {
                var legacy = Path.Combine(root, name);
                ZipFile.ExtractToDirectory(LegacyArchive(Path.Combine(root, name + ".mw3pack"), 2, "1.0.0"), legacy);
                var selected = NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false, [legacy], runtime);
                Require(selected.Models.Contains(legacy), "An ordinary legacy folder name was refused: " + name);
            }
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task LockedHelpersAreIsolated()
    {
        var root = NewRoot("locked-unrelated-helpers");
        var handles = new List<FileStream>();
        try
        {
            var manager = NewManager(root);
            var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
            var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
            var folder = Directory.CreateDirectory(LocalStudioDevelopment.Folder(manager.ModsRoot)).FullName;
            foreach (var name in new[] { ".transaction.json", ".transaction-other.json", ".pending-held.json",
                ".rollback-orphan.json", "orphan.json", "Bad Name!.json", "Bad Name!.json.bad",
                "ordinary-pack.json", ".rollback-ordinary-pack.json" })
            {
                var path = Path.Combine(folder, name);
                File.WriteAllText(path, "{ truncated");
                handles.Add(new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.None));
            }
            // No refresh is allowed to remove the damage before these operations.
            var first = BuildArchive(Path.Combine(root, "ordinary1.mw3pack"), "ordinary-pack", "1.0.0", "1.0.0", "first");
            var second = BuildArchive(Path.Combine(root, "ordinary2.mw3pack"), "ordinary-pack", "1.1.0", "1.0.0", "second");
            await manager.InstallPackAsync(first);
            var pack = await manager.InstallPackAsync(second);
            AssertPackFiles(root, "ordinary-pack", "ordinary2.mw3pack", "held helper install");
            AssertPackFiles(root, ".rollback-ordinary-pack", "ordinary1.mw3pack", "held helper retained");
            manager.RollbackPack(pack);
            AssertPackFiles(root, "ordinary-pack", "ordinary1.mw3pack", "held helper rollback");
            AssertPackFiles(root, ".rollback-ordinary-pack", "ordinary2.mw3pack", "held helper retained after rollback");
            Require(manager.UninstallPack(manager.Packs.Single()), "Unrelated locked helpers blocked uninstall.");
            var other = BuildArchive(Path.Combine(root, "other.mw3pack"), "other-dev", "1.0.0", "0.0.0", "other Studio pack");
            await manager.InstallLocalModStudioDevelopmentAsync(other, RequestFor(other, preparation, runtime));
            manager.RefreshPacks();
            Require(manager.Packs.Single().Id == "other-dev", "One locked journal blocked another Studio pack.");
            Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, manager.Packs.Single().DirectoryPath, out _, out var error),
                "Other Studio pack lost admission: " + error);
        }
        finally
        {
            foreach (var handle in handles) handle.Dispose();
            Directory.Delete(root, true);
        }
    }

    private static async Task PacksOffSkipsStorageLock()
    {
        var root = NewRoot("packs-off-busy-storage");
        try
        {
            var manager = NewManager(root);
            using var held = PackStorage.Lock(manager.ModsRoot);
            var selected = NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, true,
                [Path.Combine(root, "must-not-be-read")], Path.Combine(root, "no-runtime-needed"));
            Require(selected.ActiveDirectories.Count == 0 && selected.LibraryArguments.Count == 0,
                "A packs-off session inspected or enabled packs.");
        }
        finally { Directory.Delete(root, true); }
        await Task.CompletedTask;
    }

    private static async Task PendingReceiptCannotResurrect()
    {
        foreach (var operation in new[] { "uninstall", "rollback" })
        {
            var root = NewRoot("pending-revoked-" + operation);
            try
            {
                await PrepareTransactionScenario(root, "replace-development");
                await RunStoppedTransaction(root, "replace-development", "receipt-pending-written");
                var manager = NewManager(root);
                var pack = PackStorage.ReadManifest(Path.Combine(manager.ModsRoot, "dev-pack", "pack.json"),
                    LocalModStudioDevelopment.Development);
                pack.DirectoryPath = Path.Combine(manager.ModsRoot, "dev-pack");
                // Seed the collection without allowing Refresh to resolve the pending receipt.
                manager.Packs.Add(pack);
                if (operation == "uninstall") manager.UninstallPack(pack);
                else manager.RollbackPack(pack);
                var active = Path.Combine(manager.ModsRoot, "dev-pack");
                if (Directory.Exists(active)) Directory.Delete(active, true);
                ZipFile.ExtractToDirectory(Path.Combine(root, "b.mw3pack"), active);
                manager.RefreshPacks();
                Require(!LocalStudioDevelopment.TryAdmit(manager.ModsRoot, active, out _, out _),
                    "Pending authorization survived " + operation + " and admitted later bytes.");
                AssertPackFiles(root, "dev-pack", "b.mw3pack", "pending resurrection refused");
            }
            finally { Directory.Delete(root, true); }
        }
    }

    private static async Task FailedCommitWriteAborts()
    {
        var root = NewRoot("commit-write-failure");
        try
        {
            var (manager, _, _, second, _) = await TwoDevelopmentBuilds(root);
            var preparation = Path.Combine(root, "preparation");
            var runtime = Path.Combine(root, "runtime.bin");
            var third = BuildArchive(Path.Combine(root, "third.mw3pack"), "dev-pack", "1.2.0", "0.0.0", "third build");
            InjectFault("journal-commit-write");
            try
            {
                await ExpectAsync<InvalidDataException>(() => manager.InstallLocalModStudioDevelopmentAsync(third,
                    RequestFor(third, preparation, runtime)), "Commit-write failure was not exercised.");
            }
            finally { ClearFault(); }
            // Check before Refresh: it must not silently undo a still-active failed install later.
            AssertPackFiles(root, "dev-pack", Path.GetFileName(second), "failed commit active before refresh");
            AssertPackFiles(root, ".rollback-dev-pack", "a.mw3pack", "failed commit rollback before refresh");
            Require(!File.Exists(Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".transaction-dev-pack.json")),
                "A failed commit skipped abort.");
        }
        finally { ClearFault(); Directory.Delete(root, true); }
    }

    private static async Task PendingCleanupSurvivesAbortFailure()
    {
        var root = NewRoot("abort-failure-pending");
        try
        {
            var manager = NewManager(root);
            var archive = BuildArchive(Path.Combine(root, "dev.mw3pack"), "dev-pack", "1.0.0", "0.0.0", "input");
            var runtime = WriteRuntime(root, "runtime.bin", "authored runtime");
            var preparation = Directory.CreateDirectory(Path.Combine(root, "preparation")).FullName;
            typeof(PackStorage).GetField("FaultInjection", BindingFlags.NonPublic | BindingFlags.Static)!
                .SetValue(null, new Func<string, bool>(step => step is "activate" or "journal-abort-write"));
            try
            {
                await ExpectAsync<InvalidDataException>(() => manager.InstallLocalModStudioDevelopmentAsync(archive,
                    RequestFor(archive, preparation, runtime)), "The abort failure did not fire.");
            }
            finally { ClearFault(); }
            Require(Directory.GetFiles(LocalStudioDevelopment.Folder(manager.ModsRoot), ".pending-*").Length == 0,
                "An abort exception skipped pending-receipt revocation.");
            AssertPackFiles(root, "dev-pack", null, "abort failure active");
            AssertPackFiles(root, ".rollback-dev-pack", null, "abort failure rollback");
        }
        finally { ClearFault(); Directory.Delete(root, true); }
    }

    private static async Task AtomicRollbackReceiptCopy()
    {
        var root = NewRoot("atomic-receipt-copy");
        try
        {
            var (manager, _, _, _, _) = await TwoDevelopmentBuilds(root);
            var saved = Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".rollback-dev-pack.json");
            var expected = File.ReadAllBytes(saved);
            var observed = false;
            typeof(PackStorage).GetField("TransactionObserver", BindingFlags.NonPublic | BindingFlags.Static)!
                .SetValue(null, new Action<string>(boundary =>
                {
                    if (boundary != "receipt-copy-written") return;
                    observed = true;
                    Require(File.ReadAllBytes(saved).SequenceEqual(expected), "Copy changed the published receipt before rename.");
                    throw new IOException("Stopped before publishing the flushed copy.");
                }));
            try
            {
                using var storage = PackStorage.Lock(manager.ModsRoot);
                Expect<IOException>(() => LocalStudioDevelopment.CopyReceiptForRollback(manager.ModsRoot, "dev-pack"),
                    "The copy boundary was not exercised.");
            }
            finally
            {
                typeof(PackStorage).GetField("TransactionObserver", BindingFlags.NonPublic | BindingFlags.Static)!
                    .SetValue(null, null);
            }
            Require(observed && File.ReadAllBytes(saved).SequenceEqual(expected), "Receipt copy was not atomic.");
            AssertPackFiles(root, "dev-pack", "b.mw3pack", "atomic receipt active");
            AssertPackFiles(root, ".rollback-dev-pack", "a.mw3pack", "atomic receipt rollback");
        }
        finally { Directory.Delete(root, true); }
    }

    private static async Task LegacyJournalsPreserveOrdinaryFolders()
    {
        foreach (var operation in new[] { "install", "uninstall" })
        foreach (var sameManifest in new[] { false, true })
        {
            var root = NewRoot("legacy-journal-" + operation);
            try
            {
                var (manager, _, _, _, runtime) = await TwoDevelopmentBuilds(root);
                OlderLauncherChange(root, "replace");
                var active = Path.Combine(manager.ModsRoot, "dev-pack");
                var previous = Path.Combine(manager.ModsRoot, ".rollback-dev-pack");
                var expectedActive = PackFiles(active);
                var expectedPrevious = PackFiles(previous);
                string? oldManifest = null;
                if (operation == "uninstall")
                    oldManifest = sameManifest ? Sha256File(Path.Combine(active, "pack.json")) : new string('a', 64);
                File.WriteAllText(Path.Combine(LocalStudioDevelopment.Folder(manager.ModsRoot), ".transaction.json"),
                    JsonSerializer.Serialize(new
                    {
                        Version = 1, Operation = operation, PackId = "dev-pack",
                        StageName = operation == "install" ? ".staging-" + Guid.NewGuid().ToString("N") : "",
                        OldManifest = oldManifest,
                        IncomingManifest = operation == "install" ? new string('b', 64) : (string?)null,
                        ActiveReceipt = (byte[]?)null, RollbackReceipt = (byte[]?)null,
                        IncomingReceipt = (byte[]?)null, Committed = false,
                        RemovingIncoming = true, RemovingStage = true
                    }));
                for (var restart = 0; restart < 3; restart++)
                {
                    manager.RefreshPacks();
                    RequireSameFiles(expectedActive, active, "legacy journal active");
                    RequireSameFiles(expectedPrevious, previous, "legacy journal rollback");
                    NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false, [active], runtime);
                }
            }
            finally { Directory.Delete(root, true); }
        }
    }

}
