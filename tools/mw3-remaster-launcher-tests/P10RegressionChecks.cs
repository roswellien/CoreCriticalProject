using System.IO;
using System.IO.Compression;
using System.Text;
using System.Text.Json;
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
            ("ordinary startup does not read payload or runtime bytes", OrdinarySelectionCost)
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

    private static void RequireWorkingPack(PackManager manager, string runtime)
    {
        manager.RefreshPacks();
        Require(manager.Packs.Any(pack => pack.Id == "dev-pack"), "Recovery stranded every working development build.");
        var active = manager.Packs.Single(pack => pack.Id == "dev-pack");
        Require(LocalStudioDevelopment.TryAdmit(manager.ModsRoot, active.DirectoryPath, out _, out var error),
            "Recovery lost the working pack's receipt: " + error);
        LocalStudioDevelopment.RequireLaunchAdmission(active.DirectoryPath, runtime);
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
            RequireWorkingPack(manager, runtime);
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
            RequireWorkingPack(manager, runtime);
            // Recovery must preserve admission for the retained copy as well, rather than delete its receipt.
            var pendingFolder = LocalStudioDevelopment.Folder(manager.ModsRoot);
            var secondManifest = Path.Combine(manager.ModsRoot, ".staging-interrupted", "pack.json");
            var secondHash = Sha256File(secondManifest);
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
            RequireWorkingPack(manager, runtime);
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
}
