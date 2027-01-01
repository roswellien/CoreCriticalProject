using System.IO;
using System.Text.Json.Nodes;
using System.Windows;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using MW3RemasterLauncher.Core;

internal static class MapExportChecks
{
    private static readonly MapPackMission Mission = new("ridge", 1);

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static async Task ExpectAsync(Func<Task> action, string expected)
    {
        try { await action(); }
        catch (Exception error) when (error.Message.Contains(
            expected, StringComparison.OrdinalIgnoreCase)) { return; }
        throw new Exception($"Expected an error that mentions \"{expected}\".");
    }

    private static void Expect(Action action, string expected) =>
        ExpectAsync(() => { action(); return Task.CompletedTask; }, expected).GetAwaiter().GetResult();

    public static async Task RunExportAsync(string root)
    {
        var stock = Directory.CreateDirectory(Path.Combine(root, "stock")).FullName;
        var cache = Directory.CreateDirectory(Path.Combine(root, "cache")).FullName;
        var project = MapProject.Create(
            Path.Combine(root, "map"), MapProject.NewDocument("ridge", "Ridge", "c1"));
        var sent = new List<string>();
        Action<string> afterBuild = _ => { };
        bool isSkipping = false;
        var bridge = new MapBridge("bridge.py", (arguments, _, _) =>
        {
            sent.Add(arguments[3]);
            string After(string option) => arguments[arguments.ToList().IndexOf(option) + 1];
            switch (arguments[3])
            {
                case "map-prepare":
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["base"] = "c1",
                        ["caches"] = new JsonObject { ["c1_recon"] = MakeFolder(cache, "recon") }
                    });
                case "map-extract-assets":
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["base"] = "c1", ["terrain"] = MakeFile(cache, "terrain.json"),
                        ["objects"] = MakeFile(cache, "objects.json"),
                        ["textures"] = MakeFolder(cache, "textures"),
                        ["missing_textures"] = new JsonArray()
                    });
                default:
                    isSkipping = arguments.Contains("--skip-unsupported");
                    var archive = MakeFile(After("--output"), "ridge-1.0.0.mw3pack");
                    var hash = PackExports.HashArchive(archive);
                    afterBuild(archive);
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["archive"] = archive, ["sha256"] = hash, ["pack_id"] = "ridge",
                        ["title"] = "Ridge", ["version"] = "1.0.0", ["instant_action"] = true,
                        ["missions"] = new JsonArray(
                            new JsonObject { ["world"] = "ridge", ["number"] = 1 }),
                        ["left_out"] = new JsonArray(), ["not_in_game"] = new JsonArray()
                    });
            }
        });
        Action<string> whileChecked = _ => { };
        int second = 0;
        var exports = new MapExports(project, bridge,
            () => new LauncherInputs(new LauncherSettings(), stock, "mw3.exe"),
            () => new MapToolFolders(stock, root, cache),
            (archive, _, _) => { whileChecked(archive); return Task.CompletedTask; },
            () => DateTimeOffset.UnixEpoch.AddSeconds(second++));

        var export = await exports.ExportAsync(skipUnsupported: true);
        Require(exports.Newest == export && isSkipping && export.Build.Missions.Single() == Mission
            && export.Run.Archive.StartsWith(Path.Combine(project.Folder, "build"))
            && sent.SequenceEqual(["map-prepare", "map-extract-assets", "map-build-pack"]),
            "An export skipped a step, lost its pack or went outside the project.");

        // Any edit, undo included, makes the pack out of date.
        project.Title = "Ridge 2";
        Require(exports.Newest is null, "An edit kept the old pack.");
        await ExpectAsync(() => exports.ExportAsync(false), "save");
        project.Save();
        await exports.ExportAsync(false);
        Require(exports.Newest is not null && !isSkipping, "A saved project can't be exported.");
        project.History.Undo();
        Require(exports.Newest is null, "Undo kept the old pack.");
        project.Save();

        afterBuild = archive => File.AppendAllText(archive, "changed");
        await ExpectAsync(() => exports.ExportAsync(false), "after it was built");
        afterBuild = _ => { };
        whileChecked = archive => File.AppendAllText(archive, "changed");
        await ExpectAsync(() => exports.ExportAsync(false), "while it was checked");
        whileChecked = _ => throw new InvalidDataException("The game refused it.");
        await ExpectAsync(() => exports.ExportAsync(false), "refused");
        whileChecked = _ => project.Title = "Edited meanwhile";
        await ExpectAsync(() => exports.ExportAsync(false), "save");
        Require(exports.Newest is null, "A failed export left a pack that can be played.");
        exports.Close();
    }

    public static void RunChooseMission()
    {
        var built = new MapBuildResult("ridge.mw3pack", "", "ridge", "Ridge", "1.0.0", [Mission],
            true, [], []);
        Require(MapPlay.FindMission(Report(Source("ridge")), built) == Mission,
            "An ordinary map can't be played.");
        Require(MapPlay.Arguments(Mission).SequenceEqual(
            ["--entry", "ia", "--entry-mission", "ridge", "1"]), "The start arguments are wrong.");

        Expect(() => MapPlay.FindMission(Report(), built), "doesn't use");
        Expect(() => MapPlay.FindMission(Report(Source("ridge", used: false)), built), "doesn't use");
        Expect(() => MapPlay.FindMission(
            Report(Source("ridge", origin: "player-mod")), built), "doesn't use");
        Expect(() => MapPlay.FindMission(Report(Source("ridge", ticked: "mp")), built), "ticked");
        Expect(() => MapPlay.FindMission(Report(Source("ridge", mission: "ridge/2")), built), "list");

        foreach (var origin in new[] { "pack", "player-mod" })
        {
            var rival = Source("rival", world: "RIDGE", origin: origin);
            Expect(() => MapPlay.FindMission(Report(Source("ridge"), rival), built), "rival");
            Expect(() => MapPlay.FindMission(Report(rival, Source("ridge")), built), "rival");
        }
        MapPlay.FindMission(Report(Source("ridge"), Source("rival", ticked: "mp")), built);
        MapPlay.FindMission(Report(Source("ridge"), Source("rival", used: false)), built);
    }

    public static async Task RunLogAsync(string root)
    {
        const string complete = """
            [0.737] I mw3: mod ridge (Ridge 1.0.0) mounted [pack]
            [0.737] I mw3:   world ridge added (world 9)
            [5.109] I mw3: load: Loading [ ridge ] (311 ms)
            [8.734] I mw3: phase end mission-load 3937 ms
            """;
        var file = Path.Combine(root, "mw3.log");
        var moment = TimeSpan.FromMilliseconds(5);
        var minute = TimeSpan.FromMinutes(1);

        File.WriteAllText(file, complete);
        var log = new MapLaunchLog(root, "ridge", "ridge");
        Require(log.FindMissing() is not null, "The log of an earlier run counted.");

        // The game writes while Studio reads, and the order of the lines counts.
        using (var game = new StreamWriter(new FileStream(
            file, FileMode.Create, FileAccess.Write, FileShare.ReadWrite)))
        {
            // Every start has its own times, so two logs are never the same.
            var lines = ("[0.351] I mw3 v1\n" + complete).Split('\n');
            foreach (var line in lines)
            {
                Require(log.FindMissing() is not null, "A map counted before it had loaded.");
                game.WriteLine(line.TrimEnd());
                game.Flush();
            }
            Require(log.FindMissing() is null, "A map that runs wasn't recognised.");
        }
        await log.WaitAsync(Task.CompletedTask, minute, moment, CancellationToken.None);

        var next = new MapLaunchLog(root, "ridge", "ridge");
        File.AppendAllText(file, "[0.351] I mw3: this start's lines follow it\n");
        Require(next.FindMissing() is not null, "Lines above this start's own counted for it.");
        File.AppendAllText(file, complete);
        Require(next.FindMissing() is null, "A map isn't recognised below an older log.");

        // A load that fails ends the same phase as one that works.
        foreach (var (line, meaning) in new[]
        {
            ("the mission load failed", "couldn't load"),
            ("Not enough video memory to load this mission. Close other applications.", "memory")
        })
        {
            File.WriteAllText(file, complete.Replace(
                "[8.734]", $"[8.700] I mw3: {line}\n[8.734]"));
            await ExpectAsync(() => log.WaitAsync(
                null, minute, moment, CancellationToken.None), meaning);
        }

        File.WriteAllText(file, complete.Replace("[ ridge ]", "[ ridge2 ]"));
        await ExpectAsync(() => log.WaitAsync(
            Task.CompletedTask, minute, moment, CancellationToken.None), "started to load");
        await ExpectAsync(() => log.WaitAsync(
            null, TimeSpan.Zero, moment, CancellationToken.None), "hasn't started");
        using var cancellation = new CancellationTokenSource();
        var waiting = log.WaitAsync(null, minute, moment, cancellation.Token);
        cancellation.Cancel();
        try
        {
            await waiting;
            throw new Exception("Cancelling didn't end the wait.");
        }
        catch (OperationCanceledException) { }
    }

    public static async Task RunPlayAsync(string root)
    {
        var stock = Directory.CreateDirectory(Path.Combine(root, "stock")).FullName;
        var library = Directory.CreateDirectory(Path.Combine(root, "library")).FullName;
        var data = Directory.CreateDirectory(Path.Combine(root, "data")).FullName;
        var archive = MakeFile(Path.Combine(root, "export"), "ridge.mw3pack");
        var run = new ExportRun(root, archive, PackExports.HashArchive(archive));
        IReadOnlyList<int> running = [];
        bool isInstalled = false;
        IReadOnlyList<string>? started = null;
        var service = new InstallAndTest(
            new ModStudioLayout(root, "tools", "python.exe", IsInstalled: false), data,
            new BridgeClient("bridge.py", (_, _, _) => throw new Exception("Unexpected command.")),
            loadInputs: () => new LauncherInputs(
                new LauncherSettings { GamePath = stock, PackFolder = library }, stock, "mw3.exe"),
            runningGames: () => running,
            createInstaller: (_, _) => new StudioInstaller
            {
                InstallAction = (_, _) =>
                {
                    isInstalled = true;
                    return Task.FromResult(new PackManifest
                    {
                        Id = "ridge", DirectoryPath = Path.Combine(library, "ridge")
                    });
                }
            },
            launch: (_, _, _, arguments) =>
            {
                started = arguments;
                return new StudioLaunch(new StudioProcess(), Task.FromResult(0));
            },
            checkPack: (_, _, _, _) => Task.CompletedTask);

        var played = await service.InstallAsync(run, chooseLaunch: (_, packs, _) =>
        {
            Require(isInstalled, "The map was chosen before it was installed.");
            // The game only looks for packs directly inside the folder it is given.
            Require(packs == PackLibrary.ModsRoot(library, GameCatalog.Mw3),
                "The game is asked about a folder that doesn't hold the installed packs.");
            return Task.FromResult(MapPlay.Arguments(Mission));
        });
        Require(played.Launched && started!.SequenceEqual(MapPlay.Arguments(Mission)),
            "The chosen mission didn't start.");

        started = null;
        var refused = await service.InstallAsync(run, chooseLaunch: (_, _, _) =>
            throw new InvalidOperationException("It isn't ticked."));
        Require(!refused.Launched && started is null && refused.LaunchFailure == "It isn't ticked.",
            "A refusal started the game, or its reason was lost.");

        var second = await service.InstallAsync(run, chooseLaunch: (_, _, _) =>
        {
            running = [42];
            return Task.FromResult(MapPlay.Arguments(Mission));
        });
        Require(!second.Launched && started is null, "A second game started beside a running one.");
    }

    public const string RealGameNeeds = "MOD_STUDIO_TEST_MW3_EXE, MOD_STUDIO_TEST_GAME_FOLDER "
        + "and MOD_STUDIO_TEST_MECH3AX_FOLDER";

    public sealed record RealGame(string Executable, string Stock, string Mech3Ax);

    /// <summary>The user's own files for the check below, or null when they aren't named.</summary>
    public static RealGame? FindRealGame()
    {
        string? game = Environment.GetEnvironmentVariable("MOD_STUDIO_TEST_MW3_EXE");
        string? stock = Environment.GetEnvironmentVariable("MOD_STUDIO_TEST_GAME_FOLDER");
        string? mech3Ax = Environment.GetEnvironmentVariable("MOD_STUDIO_TEST_MECH3AX_FOLDER");
        if (game is null && stock is null && mech3Ax is null) return null;
        // A wrong path must not look like a check that nobody asked for.
        Require(File.Exists(game) && Directory.Exists(stock) && Directory.Exists(mech3Ax),
            $"One of {RealGameNeeds} is missing or names nothing.");
        return new RealGame(game!, stock!, mech3Ax!);
    }

    /// <summary>
    /// Exports the demo map, installs it into an empty library and lets a real mw3.exe say what it
    /// would start. The game itself isn't started: the content report opens no window.
    /// </summary>
    public static async Task RunRealGameAsync(string root, string checkout, RealGame real)
    {
        var (game, stock, mech3Ax) = real;
        var layout = ModStudioLayout.Discover(checkout);
        var data = Directory.CreateDirectory(Path.Combine(root, "data")).FullName;
        var library = Directory.CreateDirectory(Path.Combine(root, "library")).FullName;
        var inputs = new LauncherInputs(
            new LauncherSettings { GamePath = stock, PackFolder = library }, stock, game);
        var bridge = new BridgeClient(layout);
        var project = MapProject.Create(
            Path.Combine(root, "map"), MapImport.Read(layout.MapDemoPath).Document);
        var exports = new MapExports(project, new MapBridge(layout), () => inputs,
            () => new MapToolFolders(stock, mech3Ax, Path.Combine(root, "cache")),
            (archive, _, cancellation) => bridge.CheckPackAsync(archive, game, stock, cancellation));
        var made = await exports.ExportAsync(skipUnsupported: false);

        IReadOnlyList<string>? started = null;
        string? modsRoot = null;
        // Everything is the Studio's own code, except that the last step only notes the start.
        var service = new InstallAndTest(layout, data, bridge, loadInputs: () => inputs,
            launch: (_, _, _, arguments) =>
            {
                started = arguments;
                return new StudioLaunch(new StudioProcess(), Task.FromResult(0));
            });
        var played = await service.InstallAsync(made.Run, chooseLaunch: async (found, folder, token) =>
        {
            modsRoot = folder;
            return MapPlay.Arguments(
                await MapPlay.AskGameAsync(found, folder, data, made.Build, token));
        });
        Require(played.Launched, "The installed demo map wouldn't start: " + played.LaunchFailure);
        Require(started!.SequenceEqual(MapPlay.Arguments(made.Build.Missions.Single())),
            "Another mission than the demo map's would start.");

        // The folder above it holds no pack directly, so this is what a wrong folder looks like.
        await RequireNotUsedAsync(library, "The game found the pack through the wrong folder.");
        File.WriteAllText(Path.Combine(played.InstalledPack.DirectoryPath, "pack.json"), "{");
        await RequireNotUsedAsync(modsRoot!, "A damaged pack counts as used.");

        async Task RequireNotUsedAsync(string folder, string problem)
        {
            try { await MapPlay.AskGameAsync(inputs, folder, data, made.Build, default); }
            catch (InvalidOperationException error) when (error.Message.Contains("doesn't use the pack"))
            {
                return;
            }
            throw new Exception(problem);
        }
    }

    /// <summary>The export tab shows what it would leave out, and plays only what it exported.</summary>
    public static async Task RunPanelAsync(Application application, string root)
    {
        var stock = Directory.CreateDirectory(Path.Combine(root, "stock")).FullName;
        var project = MapProject.Create(
            Path.Combine(root, "map"), MapProject.NewDocument("ridge", "Ridge", "c1"));
        var found = new JsonArray();
        bool wasBuilt = false;
        TaskCompletionSource<JsonObject>? late = null;
        var bridge = new MapBridge("bridge.py", (arguments, _, _) =>
        {
            var reply = new JsonObject
            {
                ["ok"] = true,
                ["pack_id"] = "ridge", ["title"] = "Ridge", ["version"] = "1.0.0",
                ["instant_action"] = true,
                ["missions"] = new JsonArray(new JsonObject { ["world"] = "ridge", ["number"] = 1 }),
                ["not_in_game"] = new JsonArray(
                    new JsonObject { ["field"] = "lighting.fog", ["issue"] = 1019 })
            };
            if (arguments[3] == "map-check-project")
            {
                if (late is not null) return late.Task;
                reply["problems"] = found.DeepClone();
                return Task.FromResult(reply);
            }
            wasBuilt = true;
            throw new InvalidDataException("The build was reached.");
        });
        var panel = new MapExportPanel
        {
            Save = () => { project.Save(); return true; },
            CreateExports = shown => new MapExports(shown, bridge,
                () => new LauncherInputs(new LauncherSettings(), stock, "mw3.exe"),
                () => new MapToolFolders(stock, root, root), (_, _, _) => Task.CompletedTask)
        };
        panel.Show(project);
        Require(!panel.PlayButton.IsEnabled && !panel.SkipButton.IsEnabled,
            "An unchecked map can already be exported in part or played.");

        found.Add(Problem("unsupported_object", "The tripod isn't in the game.", skippable: true));
        string? wanted = null;
        panel.ObjectRequested += id => wanted = id;
        await panel.ExportAsync(skipUnsupported: false);
        Require(!wasBuilt && panel.ProblemList.Items.Count == 1 && panel.SkipButton.IsEnabled
            && panel.NotInGame.Text.EndsWith("yet: fog."),
            "Objects were left out without asking, or the lists are missing.");
        panel.ProblemList.SelectedIndex = 0;
        Require(wanted == "tripod_1", "A problem doesn't lead to its object.");

        project.Title = "Ridge 2";
        Require(panel.ProblemList.Items.Count == 0 && !panel.SkipButton.IsEnabled,
            "An edit kept the old list.");

        found.Add(Problem("title", "The title is missing.", skippable: false));
        await panel.ExportAsync(skipUnsupported: true);
        Require(!wasBuilt && !panel.SkipButton.IsEnabled && panel.Result.Text.Contains("must be"),
            "A problem that can't be left out didn't stop the export.");

        bool isBusySeen = false;
        panel.BusyChanged += () => isBusySeen |= panel.IsBusy;
        await panel.PlayAsync();
        Require(isBusySeen && !panel.IsBusy && panel.Result.Text.Contains("Export the map first"),
            "A map without a pack was played, or the panel stayed busy.");

        late = new TaskCompletionSource<JsonObject>();
        var running = panel.CheckAsync();
        panel.Show(MapProject.Create(
            Path.Combine(root, "other"), MapProject.NewDocument("other", "Other", "c1")));
        var shown = panel.Result.Text;
        bool isReported = false;
        panel.Failed += _ => isReported = true;
        late.SetException(new InvalidDataException("Too late."));
        await running;
        Require(panel.Result.Text == shown && !isReported && !panel.IsBusy,
            "A closed project's failure shows for the next one.");

        // The wait for a started game belongs to the project that was played.
        var following = panel.FollowGameAsync(
            new MapLaunchLog(root, "ridge", "ridge"), gameEnded: null);
        Require(panel.Result.Text.Contains("Waiting"), "Nothing says that the map is loading.");
        panel.Show(project);
        shown = panel.Result.Text;
        await following;
        Require(panel.Result.Text == shown && !shown.Contains("Waiting")
            && !panel.CancelButton.IsEnabled,
            "The wait for one project's game shows for the next one.");
        panel.Close();
    }

    private static JsonObject Problem(string code, string message, bool skippable) => new()
    {
        ["code"] = code, ["message"] = message, ["field"] = "assets",
        ["asset_id"] = skippable ? "tripod_1" : null, ["skippable"] = skippable
    };

    private static ContentReport Report(params JsonObject[] sources) =>
        ContentReport.Parse(new JsonObject
        {
            ["report_version"] = "1.0", ["game_id"] = "mw3", ["runtime_version"] = "1.0",
            ["sources"] = new JsonArray(sources.Select(source => source.DeepClone()).ToArray()),
            ["problems"] = new JsonArray()
        }.ToJsonString());

    private static JsonObject Source(string id, string world = "ridge", string mission = "ridge/1",
        string ticked = "ia", bool used = true, string origin = "pack") => new()
    {
        ["id"] = id, ["name"] = id, ["version"] = "1.0.0", ["origin"] = origin,
        ["location"] = "mods/" + id, ["used"] = used, ["counts_for_multiplayer"] = true,
        ["adds"] = new JsonObject
        {
            ["maps"] = new JsonArray(new JsonObject { ["name"] = world, ["kind"] = "world" }),
            ["missions"] = new JsonArray(new JsonObject { ["name"] = mission })
        },
        ["ticked_for"] = new JsonArray(ticked), ["problems"] = new JsonArray()
    };

    private static string MakeFolder(string parent, string name) =>
        Directory.CreateDirectory(Path.Combine(parent, name)).FullName;

    private static string MakeFile(string folder, string name)
    {
        Directory.CreateDirectory(folder);
        var file = Path.Combine(folder, name);
        File.WriteAllText(file, name);
        return file;
    }
}
