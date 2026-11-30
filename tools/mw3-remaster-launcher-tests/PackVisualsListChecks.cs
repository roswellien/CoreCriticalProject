#nullable enable
using System.IO;
using System.IO.Compression;
using System.Text;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncherTests;

/// <summary>Contract 2 selection files have no earlier writer or lifecycle fixture.</summary>
public static class PackVisualsListChecks
{
    private static readonly string[] Groups = ["reader", "form", "atomic", "running", "links",
        "install", "update", "drop", "unlisted", "uninstall", "ordering", "rollback", "failure", "arguments"];

    private static void Assert(bool condition, string message)
    {
        if (!condition) throw new Exception("Pack visuals: " + message);
    }

    private static PackManifest Visual(string id, int schema = 3) =>
        new() { Id = id, SchemaVersion = schema, Visuals = [new PackVisual()] };

    private static PackManager Manager(string root, Func<bool>? gameIsRunning = null) =>
        new(root, entryTicks: new PackEntryTicks(root, gameIsRunning: gameIsRunning ?? (() => false)));

    internal static string Archive(string root, string id, string version = "1.0.0",
        bool gameplay = false, bool visuals = true)
    {
        Directory.CreateDirectory(root);
        var fixture = gameplay ? "gameplay-and-visuals" : "visuals-only";
        var archive = Path.Combine(root, Guid.NewGuid().ToString("N") + ".mw3pack");
        ZipFile.CreateFromDirectory(Path.Combine(PackContractChecks.FindRepositoryRoot(),
            "tests/fixtures/packs/valid", fixture), archive);
        using var zip = ZipFile.Open(archive, ZipArchiveMode.Update);
        var original = zip.GetEntry("pack.json")!;
        JsonObject manifest;
        using (var reader = new StreamReader(original.Open()))
            manifest = JsonNode.Parse(reader.ReadToEnd())!.AsObject();
        original.Delete();
        manifest["id"] = id;
        manifest["name"] = id;
        manifest["version"] = version;
        if (!visuals) manifest.Remove("visuals");
        using var writer = new StreamWriter(zip.CreateEntry("pack.json").Open());
        writer.Write(manifest.ToJsonString());
        return archive;
    }

    private static void Reader(string root)
    {
        var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: () => false));
        var packs = new[] { Visual("second"), Visual("first"), Visual("first.bad"), Visual(new string('a', 41)),
            Visual("Second"), Visual("legacy", 2),
            new PackManifest { Id = "gameplay", SchemaVersion = 3, Gameplay = new() } };
        Assert(writer.Read(packs).Count == 0, "a missing file enabled visuals");
        var text = "\ufeff# note\r\n \t\r\npack=first\r\npack=second\npack=first\n" +
            "pack=legacy\npack=gameplay\npack=unknown\npack=Bad\n pack=second\n" +
            "pack=second \npack=first.bad\npack=" + new string('a', 41) + "\npack=first\r";
        File.WriteAllBytes(writer.FilePath, Encoding.UTF8.GetBytes(text));
        Assert(writer.Read(packs).SequenceEqual(new[] { "first", "second" }),
            "reader did not preserve exact first occurrence order and filter nonvisual packs");
        foreach (var prefix in new[] { "", "\ufeff" })
        foreach (var ending in new[] { "", "\n", "\r\n" })
        {
            File.WriteAllBytes(writer.FilePath, Encoding.UTF8.GetBytes(prefix + "pack=second" + ending));
            Assert(writer.Read(packs).SequenceEqual(new[] { "second" }), "valid line ending refused");
        }
        foreach (var invalid in new[] { "pack=second\r", "\ufeff\ufeffpack=second", "pack =second",
            "pack=second\t", "PACK=second", "pack=Second", "#pack=second", " \t" })
        {
            File.WriteAllBytes(writer.FilePath, Encoding.UTF8.GetBytes(invalid));
            Assert(writer.Read(packs).Count == 0, "invalid or skipped line enabled a pack: " + invalid);
        }
        File.WriteAllBytes(writer.FilePath, [.. "pack=first\npack="u8, 0xff, .. "second\npack=second\n"u8]);
        Assert(writer.Read(packs).SequenceEqual(new[] { "first", "second" }), "invalid UTF-8 damaged valid siblings");
        foreach (var overLimit in new[] { new string(' ', 1024 * 1024 + 1), new string('\n', 65537) })
        {
            File.WriteAllText(writer.FilePath, overLimit);
            try { writer.Read(packs); throw new Exception("Over-limit visuals file accepted."); }
            catch (InvalidDataException) { }
        }
    }

    private static void Form(string root)
    {
        var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: () => false));
        var packs = new[] { Visual("second"), Visual("first"), Visual("second"), Visual("legacy", 2),
            new PackManifest { Id = "gameplay", SchemaVersion = 3, Gameplay = new() } };
        File.WriteAllText(writer.FilePath, "# old\r\npack=unknown\r\n");
        writer.Write(packs, ["first", "unknown", "legacy", "second", "gameplay"]);
        Assert(File.ReadAllBytes(writer.FilePath).SequenceEqual("pack=second\npack=first\n"u8.ToArray()),
            "canonical bytes differ (BOM, LF, order, duplicate, unknown or nonvisual selection)");
        writer.Write(packs, []);
        Assert(File.Exists(writer.FilePath) && new FileInfo(writer.FilePath).Length == 0,
            "empty selection must leave an empty file");
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode,
        SetLastError = true)]
    private static extern bool CreateHardLink(string link, string existing, IntPtr reserved);

    private static void Atomic(string root)
    {
        var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: () => false));
        File.WriteAllText(writer.FilePath, "old bytes\n");
        var oldLink = Path.Combine(root, "old-selection.txt");
        Assert(CreateHardLink(oldLink, writer.FilePath, IntPtr.Zero), "could not prepare an old-file hard-link snapshot");
        writer.Write([Visual("first")], ["first"]);
        Assert(File.ReadAllText(oldLink) == "old bytes\n", "write modified original bytes instead of replacing the file");
        Assert(File.ReadAllText(writer.FilePath) == "pack=first\n", "replacement did not publish new bytes");
        Assert(!Directory.GetFiles(root, "*.new").Any(), "successful replacement left a temporary file");
    }

    private static void Running(string root)
    {
        var path = Path.Combine(root, "visuals.txt");
        File.WriteAllText(path, "pack=first\n");
        var sawTemporary = false;
        var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: () =>
        {
            var temporary = Directory.GetFiles(root, "visuals.txt.launcher-*.new");
            sawTemporary |= temporary.Length == 1 && File.ReadAllText(temporary[0]) == "pack=second\n";
            return temporary.Length != 0;
        }));
        try { writer.Write([Visual("second")], ["second"]); throw new Exception("Game-start race accepted."); }
        catch (InvalidOperationException error) { Assert(error.Message.Contains("Close the game"), "refusal lacks player instruction"); }
        Assert(sawTemporary && File.ReadAllText(path) == "pack=first\n" && !Directory.GetFiles(root, "*.new").Any(),
            "game-start refusal did not preserve original and clean sibling temp");
        var running = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: () => true));
        try { running.Write([], []); throw new Exception("Running game accepted."); }
        catch (InvalidOperationException) { }
        Assert(File.ReadAllText(path) == "pack=first\n", "initial running-game guard changed the file");
    }

    private static void Links(string root)
    {
        var outside = Path.Combine(root, "outside"); Directory.CreateDirectory(outside);
        File.WriteAllText(Path.Combine(outside, "visuals.txt"), "keep\n");
        foreach (var rootLink in new[] { true, false })
        {
            var library = Path.Combine(root, rootLink ? "library-link" : "library");
            var link = rootLink ? library : Path.Combine(library, "visuals.txt");
            if (!rootLink) Directory.CreateDirectory(library);
            PackEntryTickChecks.CreateJunction(link, outside);
            try
            {
                var writer = new PackVisualsList(library, new PackEntryTicks(root, gameIsRunning: () => false));
                try { writer.Write([Visual("first")], ["first"]); throw new Exception("Linked selection accepted."); }
                catch (InvalidDataException error) { Assert(error.Message.Contains("Links"), "linked path was not refused as a link"); }
                Assert(File.ReadAllText(Path.Combine(outside, "visuals.txt")) == "keep\n" &&
                    Directory.GetFiles(outside).Length == 1, "link refusal modified the target");
            }
            finally { Directory.Delete(link); }
        }
        // File symlinks need developer mode or a privilege; root and file-path junction cases above always run.
        var fileLink = Path.Combine(root, "visuals.txt");
        try { File.CreateSymbolicLink(fileLink, Path.Combine(outside, "visuals.txt")); }
        catch (IOException error) when ((error.HResult & 0xffff) == 1314)
        {
            Console.WriteLine("NOT RUN visuals file symlink (no symlink privilege); reparse-point junction checks passed.");
            return;
        }
        try
        {
            var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: () => false));
            try { writer.Write([], []); throw new Exception("File symlink accepted."); }
            catch (InvalidDataException) { }
            Assert(File.ReadAllText(Path.Combine(outside, "visuals.txt")) == "keep\n", "file symlink changed its target");
        }
        finally { File.Delete(fileLink); }
    }

    private static void Lifecycle(string root, string group)
    {
        var manager = Manager(root);
        var first = manager.InstallPack(Archive(root, "first", gameplay: true));
        if (group == "install") File.WriteAllText(manager.Visuals.FilePath, "pack=second\npack=first\n");
        var second = manager.InstallPack(Archive(root, "second"));
        var expected = "pack=first\npack=second\n";
        Assert(File.ReadAllText(manager.Visuals.FilePath) == expected, "install did not append without outranking existing visuals");
        if (group == "install")
        {
            Assert(!manager.EntryTicks.Read(second, manager.Packs).Any(), "visual-only install has gameplay ticks");
            Assert(manager.Packs.Where(pack => pack.VisualsEnabled).Select(pack => pack.Id)
                .SequenceEqual(new[] { "first", "second" }), "installed display order differs from file");
        }
        else if (group == "update")
        {
            manager.InstallPack(Archive(root, "first", "2.0.0", gameplay: true));
            Assert(File.ReadAllText(manager.Visuals.FilePath) == expected, "update changed enabled position");
        }
        else if (group == "drop")
        {
            manager.InstallPack(Archive(root, "first", "2.0.0", gameplay: true, visuals: false));
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n", "update retained a removed visuals section");
        }
        else if (group == "unlisted")
        {
            manager.SetVisualsEnabled(first, false);
            manager.InstallPack(Archive(root, "first", "2.0.0", gameplay: true));
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n", "update re-enabled an unlisted pack");
            manager.SetVisualsEnabled(manager.Packs.Single(pack => pack.Id == "first"), true);
            manager.SetVisualsEnabled(second, false);
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=first\n", "toggle failed to persist selection");
        }
        else if (group == "uninstall")
        {
            manager.UninstallPack(first);
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n", "uninstall left its selection line");
            manager.UninstallPack(second);
            Assert(File.Exists(manager.Visuals.FilePath) && new FileInfo(manager.Visuals.FilePath).Length == 0,
                "last uninstall deleted or retained content in selection file");
        }
        else if (group == "rollback")
        {
            var updated = manager.InstallPack(Archive(root, "first", "2.0.0", gameplay: true));
            manager.RollbackPack(updated);
            Assert(File.ReadAllText(manager.Visuals.FilePath) == expected,
                "rollback changed an enabled pack's selection or place");
            manager.InstallPack(Archive(root, "first", "2.0.0", gameplay: true, visuals: false));
            updated = manager.InstallPack(Archive(root, "first", "3.0.0", gameplay: true));
            manager.SetVisualsEnabled(updated, true);
            manager.RollbackPack(updated);
            Assert(!manager.Packs.Single(pack => pack.Id == "first").HasVisuals &&
                File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n",
                "rollback retained a line when the restored version has no visuals");
            manager.RollbackPack(manager.Packs.Single(pack => pack.Id == "first"));
            Assert(manager.Packs.Single(pack => pack.Id == "first").HasVisuals &&
                !manager.Packs.Single(pack => pack.Id == "first").VisualsEnabled &&
                File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n",
                "rollback re-enabled an unlisted pack");
        }
        else if (group == "ordering")
        {
            manager.MovePriority(second, -1);
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\npack=first\n", "move did not persist priority");
            var reloaded = Manager(root); reloaded.RefreshPacks(["first"]);
            Assert(reloaded.Packs.Take(2).Select(pack => pack.Id).SequenceEqual(new[] { "second", "first" }) &&
                reloaded.Packs.All(pack => pack.VisualsEnabled), "file priority was not restored independently of legacy settings");
            reloaded.SetVisualsEnabled(reloaded.Packs[0], false);
            reloaded.RefreshPacks();
            Assert(reloaded.Packs.Single(pack => pack.Id == "first").VisualsEnabled &&
                !reloaded.Packs.Single(pack => pack.Id == "second").VisualsEnabled, "refresh lost the persisted off choice");
        }
    }

    private static void Failure(string root)
    {
        var manager = Manager(root, () => Directory.Exists(Path.Combine(root, "mods")) &&
            Directory.GetFiles(Path.Combine(root, "mods"), "visuals.txt.launcher-*.new").Length > 0);
        var archive = Archive(root, "failed", gameplay: true);
        try { manager.InstallPack(archive); throw new Exception("Install with failed selection write succeeded."); }
        catch (InvalidOperationException) { }
        Assert(!Directory.Exists(Path.Combine(manager.ModsRoot, "failed")) &&
            (!Directory.Exists(manager.EntryTicks.WriteDirectory) ||
            !Directory.EnumerateFiles(manager.EntryTicks.WriteDirectory, "mods.txt", SearchOption.AllDirectories).Any()),
            "failed visuals activation left pack or default ticks behind");
    }

    private static void Arguments(string root)
    {
        var manager = Manager(root);
        var installed = manager.InstallPack(Archive(root, "visual"));
        Assert(NativeGameRunner.HasInstalledRuntimePack(root, out var library) && library == manager.ModsRoot &&
            NativeGameRunner.PackLibraryArguments(root).SequenceEqual(new[] { "--pack-library", manager.ModsRoot }),
            "visual-only pack did not enable pack-library arguments");
        manager.UninstallPack(installed);
        foreach (var schema in new[] { 1, 2 })
        {
            var directory = Path.Combine(manager.ModsRoot, "legacy-" + schema); Directory.CreateDirectory(directory);
            File.WriteAllText(Path.Combine(directory, "pack.json"),
                "{\"schema_version\":" + schema + ",\"id\":\"legacy-" + schema + "\",\"visuals\":[]}");
        }
        Assert(NativeGameRunner.PackLibraryArguments(root).Count == 0, "legacy sections enabled pack-library arguments");
    }

    public static void WriteFixture(string root)
    {
        var manager = Manager(root);
        manager.InstallPack(Archive(root, "first"));
        var second = manager.InstallPack(Archive(root, "second"));
        manager.MovePriority(second, -1);
        Console.WriteLine(manager.Visuals.FilePath);
        Console.WriteLine(string.Join(",", manager.Visuals.Read(manager.Packs)));
    }

    public static void Run(string? only = null)
    {
        if (only != null && !Groups.Contains(only, StringComparer.Ordinal))
            throw new ArgumentException("Unknown visuals check group: " + only);
        foreach (var group in only == null ? Groups : new[] { only })
        {
            var temporary = Directory.CreateTempSubdirectory("MW3Visuals-" + group + "-");
            try
            {
                switch (group)
                {
                    case "reader": Reader(temporary.FullName); break;
                    case "form": Form(temporary.FullName); break;
                    case "atomic": Atomic(temporary.FullName); break;
                    case "running": Running(temporary.FullName); break;
                    case "links": Links(temporary.FullName); break;
                    case "failure": Failure(temporary.FullName); break;
                    case "arguments": Arguments(temporary.FullName); break;
                    default: Lifecycle(temporary.FullName, group); break;
                }
                Console.WriteLine("PASS pack visuals: " + group);
            }
            finally { temporary.Delete(recursive: true); }
        }
    }
}
