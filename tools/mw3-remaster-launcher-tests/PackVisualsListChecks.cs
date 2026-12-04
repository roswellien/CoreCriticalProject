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
        "install", "update", "drop", "unlisted", "uninstall", "ordering", "rollback", "failure",
        "arguments", "folder", "gameplay-install", "uninstall-absent", "uninstall-link",
        "uninstall-locked", "uninstall-start", "uninstall-tick-locked", "persistent-start",
        "rollback-start", "zero-tick-start", "cleanup-start", "cleanup-directory-start",
        "gameplay-retained-start",
        "visual-retained-start", "uninstall-deleted-start", "active-warnings",
        "move-disabled-up", "move-disabled-down", "move-gameplay-up", "move-gameplay-down",
        "move-legacy-up", "move-legacy-down", "move-middle", "move-running", "move-running-gate",
        "move-absent",
        "external-toggle", "external-priority", "external-enabled", "other-game", "active"];

    private static void Assert(bool condition, string message)
    {
        if (!condition) throw new Exception("Pack visuals: " + message);
    }

    private static PackManifest Visual(string id, int schema = 3) =>
        new() { Id = id, SchemaVersion = schema, Visuals = [new PackVisual()] };

    private static PackManager Manager(string root, Func<bool>? gameIsRunning = null) =>
        new(root, entryTicks: new PackEntryTicks(root, gameIsRunning: gameIsRunning ?? ((
            ) => false)));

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
        var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: (
            ) => false));
        var packs = new[] { Visual("second"), Visual("first"), Visual("first.bad"), Visual(
            new string('a', 41)),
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
            File.WriteAllBytes(writer.FilePath, Encoding.UTF8.GetBytes(
                prefix + "pack=second" + ending));
            Assert(writer.Read(packs).SequenceEqual(new[] { "second" }),
                "valid line ending refused");
        }
        foreach (var invalid in new[] { "pack=second\r", "\ufeff\ufeffpack=second", "pack =second",
            "pack=second\t", "PACK=second", "pack=Second", "#pack=second", " \t" })
        {
            File.WriteAllBytes(writer.FilePath, Encoding.UTF8.GetBytes(invalid));
            Assert(writer.Read(packs).Count == 0,
                "invalid or skipped line enabled a pack: " + invalid);
        }
        File.WriteAllBytes(writer.FilePath, [.. "pack=first\npack="u8, 0xff,
            .. "second\npack=second\n"u8]);
        Assert(writer.Read(packs).SequenceEqual(new[] { "first", "second" }),
            "invalid UTF-8 damaged valid siblings");
        foreach (var overLimit in new[] { new string(' ', 1024 * 1024 + 1), new string('\n',
            65537) })
        {
            File.WriteAllText(writer.FilePath, overLimit);
            try
            {
                writer.Read(packs);
                throw new Exception("Over-limit visuals file accepted.");
            }
            catch (InvalidDataException) { }
        }
    }

    private static void Form(string root)
    {
        var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: (
            ) => false));
        var packs = new[] { Visual("second"), Visual("first"), Visual("second"), Visual(
            "legacy", 2),
            new PackManifest { Id = "gameplay", SchemaVersion = 3, Gameplay = new() } };
        File.WriteAllText(writer.FilePath, "# old\r\npack=unknown\r\n");
        writer.Write(packs, ["first", "unknown", "legacy", "second", "gameplay"]);
        Assert(File.ReadAllBytes(writer.FilePath).SequenceEqual(
            "pack=second\npack=first\n"u8.ToArray()),
            "canonical bytes differ (BOM, LF, order, duplicate, unknown or nonvisual selection)");
        writer.Write(packs, []);
        Assert(File.Exists(writer.FilePath) && new FileInfo(writer.FilePath).Length == 0,
            "empty selection must leave an empty file");
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll",
        CharSet = System.Runtime.InteropServices.CharSet.Unicode,
        SetLastError = true)]
    private static extern bool CreateHardLink(string link, string existing, IntPtr reserved);

    private static void Atomic(string root)
    {
        var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: (
            ) => false));
        File.WriteAllText(writer.FilePath, "old bytes\n");
        var oldLink = Path.Combine(root, "old-selection.txt");
        Assert(CreateHardLink(oldLink, writer.FilePath, IntPtr.Zero),
            "could not prepare an old-file hard-link snapshot");
        writer.Write([Visual("first")], ["first"]);
        Assert(File.ReadAllText(oldLink) == "old bytes\n",
            "write modified original bytes instead of replacing the file");
        Assert(File.ReadAllText(writer.FilePath) == "pack=first\n",
            "replacement did not publish new bytes");
        Assert(!Directory.GetFiles(root, "*.new").Any(),
            "successful replacement left a temporary file");
    }

    private static void Running(string root)
    {
        var path = Path.Combine(root, "visuals.txt");
        File.WriteAllText(path, "pack=first\n");
        var sawTemporary = false;
        var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: () =>
        {
            var temporary = Directory.GetFiles(root, "visuals.txt.launcher-*.new");
            sawTemporary |= temporary.Length == 1 && File.ReadAllText(
                temporary[0]) == "pack=second\n";
            return temporary.Length != 0;
        }));
        try
        {
            writer.Write([Visual("second")], ["second"]);
            throw new Exception("Game-start race accepted.");
        }
        catch (InvalidOperationException error)
        {
            Assert(error.Message.Contains("Close the game"), "refusal lacks player instruction");
        }
        Assert(sawTemporary && File.ReadAllText(path) == "pack=first\n" && !Directory.GetFiles(
            root, "*.new").Any(),
            "game-start refusal did not preserve original and clean sibling temp");
        var running = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: (
            ) => true));
        try
        {
            running.Write([], []);
            throw new Exception("Running game accepted.");
        }
        catch (InvalidOperationException) { }
        Assert(File.ReadAllText(path) == "pack=first\n",
            "initial running-game guard changed the file");
    }

    private static void Links(string root)
    {
        var outside = Path.Combine(root, "outside");
        Directory.CreateDirectory(outside);
        File.WriteAllText(Path.Combine(outside, "visuals.txt"), "keep\n");
        foreach (var rootLink in new[] { true, false })
        {
            var library = Path.Combine(root, rootLink ? "library-link" : "library");
            var link = rootLink ? library : Path.Combine(library, "visuals.txt");
            if (!rootLink) Directory.CreateDirectory(library);
            PackEntryTickChecks.CreateJunction(link, outside);
            try
            {
                var writer = new PackVisualsList(library, new PackEntryTicks(root,
                    gameIsRunning: () => false));
                try
                {
                    writer.Write([Visual("first")], ["first"]);
                    throw new Exception("Linked selection accepted.");
                }
                catch (InvalidDataException error)
                {
                    Assert(error.Message.Contains("Links"),
                        "linked path was not refused as a link");
                }
                Assert(File.ReadAllText(Path.Combine(outside, "visuals.txt")) == "keep\n" &&
                    Directory.GetFiles(outside).Length == 1, "link refusal modified the target");
            }
            finally
            {
                Directory.Delete(link);
            }
        }
        // File symlinks need developer mode or a privilege; root and file-path junction cases above
        // always run.
        var fileLink = Path.Combine(root, "visuals.txt");
        try
        {
            File.CreateSymbolicLink(fileLink, Path.Combine(outside, "visuals.txt"));
        }
        catch (IOException error) when ((error.HResult & 0xffff) == 1314)
        {
            Console.WriteLine(
                "NOT RUN visuals file symlink (no symlink privilege); reparse-point " +
                "junction checks passed.");
            return;
        }
        try
        {
            var writer = new PackVisualsList(root, new PackEntryTicks(root, gameIsRunning: (
                ) => false));
            try
            {
                writer.Write([], []);
                throw new Exception("File symlink accepted.");
            }
            catch (InvalidDataException) { }
            Assert(File.ReadAllText(Path.Combine(outside, "visuals.txt")) == "keep\n",
                "file symlink changed its target");
        }
        finally
        {
            File.Delete(fileLink);
        }
    }

    private static void Lifecycle(string root, string group)
    {
        var manager = Manager(root);
        var first = manager.InstallPack(Archive(root, "first", gameplay: true));
        if (group == "install") File.WriteAllText(manager.Visuals.FilePath,
            "pack=second\npack=first\n");
        var second = manager.InstallPack(Archive(root, "second"));
        var expected = "pack=first\npack=second\n";
        Assert(File.ReadAllText(manager.Visuals.FilePath) == expected,
            "install did not append without outranking existing visuals");
        if (group == "install")
        {
            Assert(!manager.EntryTicks.Read(second, manager.Packs).Any(),
                "visual-only install has gameplay ticks");
            Assert(manager.Packs.Where(pack => pack.VisualsEnabled).Select(pack => pack.Id)
                .SequenceEqual(new[] { "first", "second" }),
                    "installed display order differs from file");
        }
        else if (group == "update")
        {
            manager.InstallPack(Archive(root, "first", "2.0.0", gameplay: true));
            Assert(File.ReadAllText(manager.Visuals.FilePath) == expected,
                "update changed enabled position");
        }
        else if (group == "drop")
        {
            manager.InstallPack(Archive(root, "first", "2.0.0", gameplay: true, visuals: false));
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n",
                "update retained a removed visuals section");
        }
        else if (group == "unlisted")
        {
            manager.SetVisualsEnabled(first, false);
            manager.InstallPack(Archive(root, "first", "2.0.0", gameplay: true));
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n",
                "update re-enabled an unlisted pack");
            manager.SetVisualsEnabled(manager.Packs.Single(pack => pack.Id == "first"), true);
            manager.SetVisualsEnabled(second, false);
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=first\n",
                "toggle failed to persist selection");
        }
        else if (group == "uninstall")
        {
            manager.UninstallPack(first);
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n",
                "uninstall left its selection line");
            manager.UninstallPack(second);
            Assert(File.Exists(manager.Visuals.FilePath) && new FileInfo(
                manager.Visuals.FilePath).Length == 0,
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
            Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\npack=first\n",
                "move did not persist priority");
            var reloaded = Manager(root);
            reloaded.RefreshPacks(["first"]);
            Assert(reloaded.Packs.Take(2).Select(pack => pack.Id).SequenceEqual(
                new[] { "second", "first" }) &&
                reloaded.Packs.All(pack => pack.VisualsEnabled),
                    "file priority was not restored independently of legacy settings");
            reloaded.SetVisualsEnabled(reloaded.Packs[0], false);
            reloaded.RefreshPacks();
            Assert(reloaded.Packs.Single(pack => pack.Id == "first").VisualsEnabled &&
                !reloaded.Packs.Single(pack => pack.Id == "second").VisualsEnabled,
                    "refresh lost the persisted off choice");
        }
    }

    private static void Failure(string root)
    {
        var manager = Manager(root, () => Directory.Exists(Path.Combine(root, "mods")) &&
            Directory.GetFiles(Path.Combine(root, "mods"),
                "visuals.txt.launcher-*.new").Length > 0);
        var archive = Archive(root, "failed", gameplay: true);
        try
        {
            manager.InstallPack(archive);
            throw new Exception("Install with failed selection write succeeded.");
        }
        catch (InvalidOperationException) { }
        Assert(!Directory.Exists(Path.Combine(manager.ModsRoot, "failed")) &&
            (!Directory.Exists(manager.EntryTicks.WriteDirectory) ||
            !Directory.EnumerateFiles(manager.EntryTicks.WriteDirectory, "mods.txt",
                SearchOption.AllDirectories).Any()),
            "failed visuals activation left pack or default ticks behind");
    }

    private static void Folder(string root)
    {
        var writer = new PackVisualsList(root,
            new PackEntryTicks(root, gameIsRunning: () => false));
        Directory.CreateDirectory(writer.FilePath);
        foreach (var read in new[] { true, false })
        {
            try
            {
                if (read) writer.Read([Visual("first")]);
                else writer.Write([Visual("first")], ["first"]);
                throw new Exception("A folder was accepted as visuals.txt.");
            }
            catch (InvalidDataException error)
            {
                Assert(error.Message.Contains("folder"), "folder refusal lacks its cause");
            }
        }
        Assert(!Directory.EnumerateFiles(root, "*.new").Any(), "folder refusal left a temp");
    }

    private static void MissingFile(string root, string group)
    {
        var manager = Manager(root);
        if (group == "gameplay-install")
        {
            manager.InstallPack(Archive(root, "gameplay", gameplay: true, visuals: false));
            Assert(!File.Exists(manager.Visuals.FilePath),
                "gameplay-only install created visuals.txt");
            return;
        }
        var first = manager.InstallPack(Archive(root, "first"));
        var second = manager.InstallPack(Archive(root, "second"));
        File.Delete(manager.Visuals.FilePath);
        if (group == "uninstall-absent") manager.UninstallPack(first);
        else
        {
            manager.MovePriority(second, -1);
            manager.RefreshVisualsSelection();
            Assert(manager.Packs[0] == second, "unlisted visual move snapped back");
        }
        Assert(!File.Exists(manager.Visuals.FilePath), group + " created visuals.txt");
    }

    private static void PrioritySlots(string root, string group)
    {
        var running = false;
        var manager = Manager(root, () => running);
        var first = manager.InstallPack(Archive(root, "first"));
        var second = manager.InstallPack(Archive(root, "second"));
        PackManifest third;
        if (group.Contains("legacy"))
        {
            third = new PackManifest { Id = "third", SchemaVersion = 2 };
            manager.Packs.Add(third);
        }
        else if (group.Contains("gameplay"))
            third = manager.InstallPack(Archive(root, "third", gameplay: true, visuals: false));
        else
        {
            third = manager.InstallPack(Archive(root, "third"));
            manager.SetVisualsEnabled(third, false);
        }
        const string selection = "# preserve unrelated move bytes\npack=first\npack=second\n";
        File.WriteAllText(manager.Visuals.FilePath, selection);
        if (group == "move-middle")
        {
            // API finding: a nonvisual slot between two enabled packs must stay there.
            manager.Packs.Move(2, 1);
            File.WriteAllText(manager.Visuals.FilePath, "pack=second\npack=first\n");
            manager.RefreshVisualsSelection();
            Assert(manager.Packs.SequenceEqual(new[] { second, third, first }),
                "refresh moved the nonvisual middle slot");
            manager.MovePriority(third, -1);
            manager.RefreshVisualsSelection();
            Assert(manager.Packs.SequenceEqual(new[] { third, second, first }) &&
                File.ReadAllText(manager.Visuals.FilePath) == "pack=second\npack=first\n",
                "moving a nonvisual middle pack changed enabled priority");
            return;
        }
        running = group is "move-running" or "move-running-gate";
        using var heldGate = group == "move-running-gate" ? GameUpdateGate.Acquire(root) : null;
        var moved = group.EndsWith("down", StringComparison.Ordinal) ? second : third;
        manager.MovePriority(moved, ReferenceEquals(moved, second) ? 1 : -1);
        manager.RefreshVisualsSelection();
        Assert(manager.Packs.SequenceEqual(new[] { first, third, second }),
            group + " snapped back on refresh");
        Assert(File.ReadAllText(manager.Visuals.FilePath) == selection,
            group + " rewrote visuals.txt without changing enabled priority");
        // A large nonvisual move crosses every enabled slot without changing their order.
        manager.MovePriority(third, -1);
        manager.RefreshVisualsSelection();
        Assert(manager.Packs.SequenceEqual(new[] { third, first, second }) &&
            File.ReadAllText(manager.Visuals.FilePath) == selection,
            group + " changed priority while moving the unrelated pack to the front");
    }

    private static void ExternalEdit(string root, string group)
    {
        var manager = Manager(root);
        var first = manager.InstallPack(Archive(root, "first"));
        var second = manager.InstallPack(Archive(root, "second"));
        var third = manager.InstallPack(Archive(root, "third"));
        File.WriteAllText(manager.Visuals.FilePath, "pack=second\npack=first\n");
        if (group == "external-toggle")
        {
            manager.SetVisualsEnabled(third, true);
            Assert(File.ReadAllText(manager.Visuals.FilePath) ==
                "pack=second\npack=first\npack=third\n", "toggle lost external priority");
        }
        else if (group == "external-priority")
        {
            manager.MovePriority(third, -1);
            manager.RefreshVisualsSelection();
            Assert(manager.Packs.SequenceEqual(new[] { second, third, first }) &&
                File.ReadAllText(manager.Visuals.FilePath) == "pack=second\npack=first\n",
                "unrelated move lost fresh external selection/order");
        }
        else
        {
            manager.MovePriority(first, -1);
            manager.RefreshVisualsSelection();
            Assert(manager.Packs.SequenceEqual(new[] { first, second, third }) &&
                File.ReadAllText(manager.Visuals.FilePath) == "pack=first\npack=second\n",
                "enabled move did not operate on fresh external priority");
        }
    }

    private static void OtherGame(string root)
    {
        var manager = new PackManager(root, "mw3pm",
            new PackEntryTicks(root, gameIsRunning: () => true));
        foreach (var id in new[] { "first", "second" })
        {
            var directory = Path.Combine(manager.ModsRoot, id);
            Directory.CreateDirectory(directory);
            File.WriteAllText(Path.Combine(directory, "pack.json"),
                "{\"id\":\"" + id + "\",\"name\":\"" + id + "\"," +
                "\"game_id\":\"mw3pm\",\"schema_version\":1}");
        }
        const string selection = "pack=second\npack=first\n";
        File.WriteAllText(manager.Visuals.FilePath, selection);
        manager.RefreshPacks();
        Assert(manager.Packs.Select(pack => pack.Id).SequenceEqual(new[] { "first", "second" }),
            "another game's discovery used the stray visual priority");
        var first = manager.Packs.Single(pack => pack.Id == "first");
        var second = manager.Packs.Single(pack => pack.Id == "second");
        // The discovery parser correctly ignores legacy visuals sections. In-memory schema 3
        // rows exercise the cross-game guard even if a future title learns that schema.
        foreach (var pack in manager.Packs)
        {
            pack.SchemaVersion = 3;
            pack.Visuals = [new PackVisual()];
        }
        manager.RefreshVisualsSelection();
        Assert(manager.Packs.SequenceEqual(new[] { first, second }),
            "another game's selection reordered its pack list");
        try
        {
            manager.SetVisualsEnabled(first, true);
            throw new Exception("Another game's visuals toggle was accepted.");
        }
        catch (InvalidOperationException error)
        {
            Assert(!error.Message.Contains("Close the game"), "non-MW3 toggle reached game guard");
        }
        File.Delete(manager.Visuals.FilePath);
        Directory.CreateDirectory(manager.Visuals.FilePath);
        manager.MovePriority(second, -1);
        Assert(manager.Packs[0] == second && Directory.Exists(manager.Visuals.FilePath),
            "another game's priority move inspected visuals.txt");
        manager.RefreshPacks();
        Assert(manager.VisualsStatus.Length == 0,
            "another game's discovery inspected an unusable stray visuals.txt");
    }

    private static void Active(string root)
    {
        var manager = Manager(root);
        var first = manager.InstallPack(Archive(root, "first"));
        var second = manager.InstallPack(Archive(root, "second"));
        // Old settings and callers may still carry the legacy flag for schema 3 packs.
        first.IsEnabled = true;
        second.IsEnabled = true;
        Assert(manager.IsPackActive(first), "enabled visual-only pack is inactive");
        Assert(manager.GetActivePackIds().Count == 0, "schema 3 leaked into legacy ActivePacks");
        manager.SetVisualsEnabled(first, false);
        manager.SetVisualsEnabled(second, false);
        Assert(!manager.IsPackActive(first) && manager.Packs.Count(manager.IsPackActive) == 0,
            "disabled visual-only pack remains active");
        Assert(manager.InspectConflicts().Count == 0,
            "inactive schema 3 packs participate in conflicts");
        var gameplay = manager.InstallPack(Archive(root, "gameplay", gameplay: true));
        manager.SetVisualsEnabled(gameplay, false);
        Assert(manager.IsPackActive(gameplay), "ticked gameplay is inactive with visuals off");
        foreach (var tick in manager.ReadEntryTicks(gameplay))
            manager.SetEntryTick(gameplay, tick.Entry, false);
        Assert(!manager.IsPackActive(gameplay), "unticked gameplay remains active");
        var legacy = new PackManifest { Id = "legacy", IsEnabled = true, SchemaVersion = 2 };
        manager.Packs.Add(legacy);
        Assert(manager.IsPackActive(legacy) && manager.GetActivePackIds().SequenceEqual(["legacy"]),
            "legacy activation/settings semantics changed");
    }

    private static void UninstallFailure(string root, string group)
    {
        var checks = 0;
        var armed = false;
        var manager = Manager(root, () => armed && ++checks >= 5);
        var pack = manager.InstallPack(Archive(root, "first", gameplay: true));
        var before = File.ReadAllBytes(manager.Visuals.FilePath);
        var ticks = Directory.GetFiles(manager.EntryTicks.WriteDirectory, "mods.txt",
            SearchOption.AllDirectories).ToDictionary(path => path, File.ReadAllBytes);
        if (group == "uninstall-link")
        {
            File.Delete(manager.Visuals.FilePath);
            var outside = Path.Combine(root, "outside");
            Directory.CreateDirectory(outside);
            File.WriteAllBytes(Path.Combine(outside, "keep.txt"), before);
            PackEntryTickChecks.CreateJunction(manager.Visuals.FilePath, outside);
            try
            {
                try
                {
                    manager.UninstallPack(pack);
                    throw new Exception("Uninstall accepted a linked visuals.txt.");
                }
                catch (InvalidDataException error)
                {
                    Assert(error.Message.Contains("Links"), "uninstall did not refuse the link");
                }
                Assert(Directory.Exists(pack.DirectoryPath) &&
                    File.ReadAllBytes(Path.Combine(outside, "keep.txt")).SequenceEqual(before),
                    "linked uninstall altered the pack or link target");
            }
            finally
            {
                Directory.Delete(manager.Visuals.FilePath);
            }
            return;
        }
        FileStream? locked = null;
        if (group == "uninstall-locked")
        {
            var lockPath = Path.Combine(pack.DirectoryPath, "pack.json");
            locked = new FileStream(lockPath, FileMode.Open, FileAccess.Read, FileShare.Read);
        }
        else armed = true;
        try
        {
            try
            {
                manager.UninstallPack(pack);
                throw new Exception("Uninstall failure was accepted.");
            }
            catch (IOException) when (group == "uninstall-locked") { }
            catch (InvalidOperationException error) when (group == "uninstall-start")
            {
                Assert(error.Message.Contains("Close the game"), "tick refusal lacks instruction");
            }
            Assert(Directory.Exists(pack.DirectoryPath) &&
                File.ReadAllBytes(manager.Visuals.FilePath).SequenceEqual(before),
                group + " changed visuals before ticks and folder removal succeeded");
            if (group == "uninstall-start")
                Assert(ticks.All(pair => File.ReadAllBytes(pair.Key).SequenceEqual(pair.Value)),
                    "game-start refusal altered ticks");
        }
        finally
        {
            locked?.Dispose();
        }
    }

    private static void PersistentStart(string root, bool duringRollback)
    {
        var sawTemporary = false;
        var afterFailureChecks = 0;
        var running = false;
        var library = Path.Combine(root, "mods");
        var manager = Manager(root, () =>
        {
            if (Directory.Exists(library) &&
                Directory.GetFiles(library, "visuals.txt.launcher-*.new").Length > 0)
            {
                sawTemporary = true;
                if (!duringRollback) running = true;
                return true;
            }
            if (duringRollback && sawTemporary && ++afterFailureChecks > 1) running = true;
            return running;
        });
        var installed = manager.InstallPack(Archive(root, "retained", gameplay: true));
        Assert(running && sawTemporary && Directory.Exists(installed.DirectoryPath) &&
            manager.Packs.Contains(installed),
                "game-start failure removed or hid installed payload");
        Assert(!File.Exists(manager.Visuals.FilePath) && !installed.VisualsEnabled,
            "retained install unexpectedly enabled visuals");
        Assert(manager.EntryTicks.Read(installed, manager.Packs).Any(tick => tick.IsTicked),
            "persistent game-start test did not retain written ticks");
        Assert(installed.DefaultTickWarnings.Any(warning =>
            warning.Reason.Contains("Close the game, then turn visuals on")),
            "retained install lacks the player recovery instruction");
        Assert(!Directory.GetFiles(library, "*.new").Any(), "retained install left temp selection");
    }

    private static void ZeroTickStart(string root)
    {
        var target = Path.Combine(root, "mods/first");
        var manager = Manager(root, () => Directory.Exists(target));
        try
        {
            manager.InstallPack(Archive(root, "first", gameplay: true));
            throw new Exception("Install before any tick edit was retained.");
        }
        catch (InvalidOperationException error)
        {
            Assert(error.Message.Contains("Close the game"), "original refusal was lost");
        }
        Assert(!Directory.Exists(target) && manager.Packs.Count == 0,
            "zero-tick failure retained a pack");
        Assert(!Directory.Exists(manager.EntryTicks.WriteDirectory) &&
            !File.Exists(manager.Visuals.FilePath), "zero-tick failure wrote selection state");
    }

    private static void CleanupStart(string root, bool duringDirectoryCleanup)
    {
        var sawDefaults = false;
        var running = false;
        var write = NativeGameRunner.StandardWriteDirectory(root);
        var paths = new[] { "ia", "mp" }.Select(id =>
            Path.Combine(write, "campaigns", id, "mods.txt")).ToArray();
        var markers = paths.Select(path => Path.Combine(Path.GetDirectoryName(path)!,
            "mw3-campaign.txt")).ToArray();
        var manager = Manager(root, () =>
        {
            sawDefaults |= paths.All(File.Exists);
            running |= sawDefaults && paths.All(path => !File.Exists(path)) &&
                (!duringDirectoryCleanup || markers.All(path => !File.Exists(path)));
            return running;
        });
        Directory.CreateDirectory(manager.Visuals.FilePath);
        Exception? failure = null;
        try { manager.InstallPack(Archive(root, "first", gameplay: true)); }
        catch (Exception error) { failure = error; }
        var errors = failure is AggregateException aggregate
            ? aggregate.Flatten().InnerExceptions.ToArray() : new[] { failure };
        Assert(running && sawDefaults, "cleanup fixture missed its game-start boundary");
        Assert(errors.Any(error => error is InvalidDataException &&
            error.Message.Contains("visuals.txt path is a folder")),
            "cleanup game-start masked the original visuals failure");
        Assert(!Directory.Exists(Path.Combine(manager.ModsRoot, "first")) &&
            manager.Packs.Count == 0 && paths.All(path => !File.Exists(path)),
            "clean tick rollback retained payload or changed restored ticks");
    }

    private static void PartialDefaultsStart(string root, bool visuals)
    {
        var ia = Path.Combine(NativeGameRunner.StandardWriteDirectory(root),
            "campaigns/ia/mods.txt");
        var manager = Manager(root, () => File.Exists(ia));
        var pack = manager.InstallPack(Archive(root, "first", gameplay: true, visuals: visuals));
        Assert(Directory.Exists(pack.DirectoryPath) && manager.Packs.Contains(pack),
            "partial defaults lost their referenced pack payload");
        var ticks = manager.EntryTicks.Read(pack, manager.Packs);
        Assert(ticks.Single(tick => tick.Entry.Id == "ia").IsTicked &&
            !ticks.Single(tick => tick.Entry.Id == "mp").IsTicked,
            "partial defaults fixture did not leave Multiplayer unticked");
        var warning = pack.DefaultTickWarnings.Single(item =>
            item.EntryId == "Pack installation").Reason;
        Assert(warning.Contains("mp") && warning.Contains("unticked") &&
            warning.Contains("After closing the game, tick them"),
            "partial defaults warning omitted the missing gameplay entry or recovery");
        Assert(visuals ? warning.Contains("Close the game, then turn visuals on") :
            !warning.Contains("visual", StringComparison.OrdinalIgnoreCase),
            "retained install recovery described a visuals section the pack does not have");
        Assert(!File.Exists(manager.Visuals.FilePath), "partial defaults enabled visuals");
    }

    private static void UninstallDeletedStart(string root)
    {
        var armed = false;
        var target = Path.Combine(root, "mods/first");
        var manager = Manager(root, () => armed && !Directory.Exists(target));
        var first = manager.InstallPack(Archive(root, "first"));
        var second = manager.InstallPack(Archive(root, "second"));
        var before = File.ReadAllBytes(manager.Visuals.FilePath);
        armed = true;
        try
        {
            manager.UninstallPack(first);
            throw new Exception("Uninstall accepted a game starting after deletion.");
        }
        catch (InvalidOperationException error)
        {
            Assert(error.Message.Contains("Close the game"), "visuals refusal was lost");
        }
        Assert(!Directory.Exists(target) && !manager.Packs.Contains(first) &&
            manager.Packs.SequenceEqual([second]) && second.Priority == 0,
            "deleted pack stayed in memory or surviving priorities were stale");
        Assert(File.ReadAllBytes(manager.Visuals.FilePath).SequenceEqual(before),
            "blocked post-delete write changed visuals");
    }

    private static void ActiveWarnings(string root)
    {
        var manager = Manager(root);
        var pack = manager.InstallPack(Archive(root, "first", gameplay: true, visuals: false));
        var warning = new PackEntryWarning("ia", "Uninstall skipped this entry.");
        manager.EntryWarnings.Add(warning);
        void Check(bool expected)
        {
            Assert(manager.IsPackActive(pack) == expected &&
                manager.Packs.Count(manager.IsPackActive) == (expected ? 1 : 0),
                "active check changed its tick semantics");
            Assert(manager.EntryWarnings.SequenceEqual([warning]),
                "active check changed uninstall's warnings");
        }
        Check(true);
        var document = JsonNode.Parse(File.ReadAllText(Path.Combine(
            PackContractChecks.FindRepositoryRoot(),
            "tests/fixtures/packs/example-content-report.json")))!.AsObject();
        document["sources"]![0]!["id"] = "first";
        foreach (var ticked in new[] { true, false })
        {
            document["sources"]![0]!["ticked_for"] = ticked ? new JsonArray("ia") : new JsonArray();
            var report = ContentReport.Parse(document.ToJsonString());
            manager.ConfigureContentReport(_ =>
                Task.FromResult(new ContentReportResult(report, "")));
            manager.RefreshContentReportAsync().GetAwaiter().GetResult();
            Check(ticked);
        }
    }

    private static void UninstallTickFailure(string root)
    {
        var manager = Manager(root);
        var pack = manager.InstallPack(Archive(root, "first", gameplay: true));
        var selection = File.ReadAllBytes(manager.Visuals.FilePath);
        var tickPath = Path.Combine(manager.EntryTicks.WriteDirectory, "campaigns/ia/mods.txt");
        var ticks = File.ReadAllBytes(tickPath);
        using var locked = new FileStream(tickPath, FileMode.Open, FileAccess.Read, FileShare.Read);
        Assert(manager.UninstallPack(pack) && !Directory.Exists(pack.DirectoryPath),
            "skipped tick cleanup changed existing uninstall completion semantics");
        Assert(File.ReadAllBytes(tickPath).SequenceEqual(ticks) &&
            File.ReadAllBytes(manager.Visuals.FilePath).SequenceEqual(selection),
            "failed tick cleanup changed tick or visual selection bytes");
        Assert(manager.EntryWarnings.Any(warning => warning.EntryId == "ia"),
            "failed tick cleanup did not tell the player about the skipped entry");
    }

    private static void Arguments(string root)
    {
        var manager = Manager(root);
        var installed = manager.InstallPack(Archive(root, "visual"));
        Assert(NativeGameRunner.GameplayLaunchArguments(root).SequenceEqual(new[] { "--launcher-ticks",
                "--pack-library", manager.ModsRoot }), "launcher PLAY did not select saved gameplay ticks");
        Assert(NativeGameRunner.HasInstalledRuntimePack(root, out var library)
            && library == manager.ModsRoot &&
            NativeGameRunner.PackLibraryArguments(root).SequenceEqual(new[] { "--pack-library",
                manager.ModsRoot }),
            "visual-only pack did not enable pack-library arguments");
        manager.UninstallPack(installed);
        foreach (var schema in new[] { 1, 2 })
        {
            var directory = Path.Combine(manager.ModsRoot, "legacy-" + schema);
            Directory.CreateDirectory(directory);
            File.WriteAllText(Path.Combine(directory, "pack.json"),
                "{\"schema_version\":" + schema + ",\"id\":\"legacy-" + schema +
                "\",\"visuals\":[]}");
        }
        Assert(NativeGameRunner.PackLibraryArguments(root).Count == 0,
            "legacy sections enabled pack-library arguments");
        Assert(NativeGameRunner.GameplayLaunchArguments(root).SequenceEqual(new[] { "--launcher-ticks" }),
            "launcher tick policy must also work with local mods and no schema 3 packs");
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
                    case "reader":
                        Reader(temporary.FullName);
                        break;
                    case "form":
                        Form(temporary.FullName);
                        break;
                    case "atomic":
                        Atomic(temporary.FullName);
                        break;
                    case "running":
                        Running(temporary.FullName);
                        break;
                    case "links":
                        Links(temporary.FullName);
                        break;
                    case "failure":
                        Failure(temporary.FullName);
                        break;
                    case "arguments":
                        Arguments(temporary.FullName);
                        break;
                    case "folder":
                        Folder(temporary.FullName);
                        break;
                    case "gameplay-install":
                    case "uninstall-absent":
                    case "move-absent":
                        MissingFile(temporary.FullName, group);
                        break;
                    case "move-disabled-up":
                    case "move-disabled-down":
                    case "move-gameplay-up":
                    case "move-gameplay-down":
                    case "move-legacy-up":
                    case "move-legacy-down":
                    case "move-middle":
                    case "move-running":
                    case "move-running-gate":
                        PrioritySlots(temporary.FullName, group);
                        break;
                    case "external-toggle":
                    case "external-priority":
                    case "external-enabled":
                        ExternalEdit(temporary.FullName, group);
                        break;
                    case "other-game":
                        OtherGame(temporary.FullName);
                        break;
                    case "active":
                        Active(temporary.FullName);
                        break;
                    case "uninstall-link":
                    case "uninstall-locked":
                    case "uninstall-start":
                        UninstallFailure(temporary.FullName, group);
                        break;
                    case "persistent-start":
                        PersistentStart(temporary.FullName, false);
                        break;
                    case "rollback-start":
                        PersistentStart(temporary.FullName, true);
                        break;
                    case "zero-tick-start":
                        ZeroTickStart(temporary.FullName);
                        break;
                    case "cleanup-start":
                    case "cleanup-directory-start":
                        CleanupStart(temporary.FullName, group == "cleanup-directory-start");
                        break;
                    case "gameplay-retained-start":
                    case "visual-retained-start":
                        PartialDefaultsStart(temporary.FullName, group == "visual-retained-start");
                        break;
                    case "uninstall-deleted-start":
                        UninstallDeletedStart(temporary.FullName);
                        break;
                    case "active-warnings":
                        ActiveWarnings(temporary.FullName);
                        break;
                    case "uninstall-tick-locked":
                        UninstallTickFailure(temporary.FullName);
                        break;
                    default:
                        Lifecycle(temporary.FullName, group);
                        break;
                }
                Console.WriteLine("PASS pack visuals: " + group);
            }
            finally
            {
                temporary.Delete(recursive: true);
            }
        }
    }
}
