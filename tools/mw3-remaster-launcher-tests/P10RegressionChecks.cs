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
            ("transaction recovery at every disk boundary", EveryTransactionBoundary)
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
            // Recovery must preserve admission for the retained copy as well, rather than delete its receipt.
            var pendingFolder = LocalStudioDevelopment.Folder(manager.ModsRoot);
            Require(Directory.GetFiles(pendingFolder, "*.json").Any(file =>
                StudioDevelopmentReceipt.ParseStrict(File.ReadAllBytes(file)).InstalledManifestSha256 == secondHash),
                "Recovery discarded the stranded working build's receipt.");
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
            // target B, rollback A, receipt A and pending B are the exact pre-commit replacement state.
            RequireWorkingPack(manager, runtime, root);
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
            Require(!File.Exists(Path.Combine(receiptFolder, ".transaction.json")), "Fixture retained a transaction journal.");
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
        var manager = NewManager(root);
        manager.RefreshPacks();
        var runtime = Path.Combine(root, "runtime.bin");
        var preparation = Path.Combine(root, "preparation");
        var trace = Path.Combine(root, "boundaries.txt");
        typeof(PackStorage).GetField("TransactionObserver", BindingFlags.NonPublic | BindingFlags.Static)!
            .SetValue(null, new Action<string>(boundary =>
            {
                File.AppendAllText(trace, boundary + "\n");
                // Exit skips every transaction catch/finally, just as a killed process does.
                if (boundary == stop) Environment.Exit(73);
            }));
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
        var committed = boundary is "journal-commit" or "rollback-held-retained" or "journal-cleared";
        var shouldBeAbsent = scenario == "uninstall-development" || scenario == "fresh-development" && !committed;
        Require(manager.Packs.Count == (shouldBeAbsent ? 0 : 1),
            "Recovery stranded the working pack at " + scenario + "/" + boundary);
        var runtime = Path.Combine(root, "runtime.bin");
        if (!shouldBeAbsent)
        {
            var active = manager.Packs.Single();
            var rollback = scenario.StartsWith("rollback-", StringComparison.Ordinal);
            var expectedVersion = committed ? (rollback ? "1.0.0" : "1.1.0") : (rollback ? "1.1.0" : "1.0.0");
            Require(active.Version == expectedVersion, "Recovery chose the wrong working version at " + scenario + "/" + boundary);
            if (PackCheck.IsReservedEngineVersion(active.MinEngineVersion))
                Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, active.DirectoryPath, out _, out var reason),
                    "Recovery lost active admission at " + scenario + "/" + boundary + ": " + reason);
            NativeGameRunner.SelectLaunchPacks(new LauncherSettings(), root, false,
                manager.GetActivePackDirectories().Append(active.DirectoryPath), runtime);
            if (Directory.Exists(Path.Combine(manager.ModsRoot, ".rollback-dev-pack")))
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
            Require(!File.Exists(Path.Combine(receiptFolder, ".transaction.json"))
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
                Require(actual.SequenceEqual(boundaries), "The enumerated transaction boundaries changed for " + scenario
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
}
