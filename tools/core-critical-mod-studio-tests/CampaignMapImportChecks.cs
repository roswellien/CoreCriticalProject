using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

// Checks the "From map project…" flow in Core/CampaignMapImport.cs (Core, no windows) and the
// install-only split of InstallAndTest, with faked dialogs, bridge, installer and map list.
internal static class CampaignMapImportChecks
{
    public static async Task RunAsync(string root)
    {
        await CheckInstallOnlyAsync(root);
        CheckSharedFactory(root);
        CheckReadPackManifestAndHash(root);
        await CheckHappyBuildImportAsync(root);
        await CheckSkippableProblemsAsync(root);
        await CheckBlockingProblemStopsAsync(root);
        await CheckExportedPackAsync(root);
        await CheckSwappedExportedPackAsync(root);
        await CheckCancelAtEachStepAsync(root);
        await CheckCancelWithoutInstallAttemptAsync(root);
        await CheckCancelAtMissionChoiceAsync(root);
        await CheckReplacedProjectAsync(root);
        await CheckPackAfterInstallAsync(root);
        await CheckSamePackAlreadyInstalledAsync(root);
        await CheckBrokenInstalledPackAsync(root);
        await CheckReplaceQuestionAsync(root);
        await CheckDirtyMapProjectAsync(root);
    }

    // ----- InstallAndTest.InstallOnlyAsync -----

    private static async Task CheckInstallOnlyAsync(string root)
    {
        var stock = Folder(root, "io-stock");
        var data = Folder(root, "io-data");
        var library = Folder(root, "io-library");
        var runtime = Path.Combine(root, "io-runtime", "mw3.exe");
        var layout = FakeLayout(Folder(root, "io-app"));
        var settings = new LauncherSettings { GamePath = stock, PackFolder = library };
        var modsRoot = PackLibrary.ModsRoot(library, GameCatalog.Mw3);
        var exportDir = Folder(root, "io-export");
        var archive = Path.Combine(exportDir, "ridge.mw3pack");
        File.WriteAllText(archive, "install-only pack bytes");
        var run = new ExportRun(exportDir, archive, PackExports.HashArchive(archive));
        var installed = new PackManifest { Id = "ridge", DirectoryPath = Path.Combine(modsRoot, "ridge") };
        var inputs = new LauncherInputs(settings, stock, runtime);

        var events = new List<string>();
        var bridge = new BridgeClient("bridge.py", (arguments, _, _) =>
        {
            events.Add(arguments[3]);
            return Task.FromResult(new JsonObject
            {
                ["ok"] = true, ["pack"] = archive, ["message"] = "ok"
            });
        });
        InstallAndTest MakeService(Func<IReadOnlyList<int>> runningGames,
            Func<string, string, IStudioPackInstaller> createInstaller) =>
            new(layout, data, bridge,
                loadInputs: () => inputs,
                runningGames: runningGames,
                createInstaller: createInstaller,
                launch: (_, _, _, _) => throw new Exception("InstallOnlyAsync started the game."));

        // RequireGameClosed applies to InstallOnlyAsync too.
        var refused = MakeService(() => [5], (_, _) => throw new Exception("Installer created despite a running game."));
        await ExpectAsync<GameAlreadyRunningException>(() => refused.InstallOnlyAsync(run),
            "InstallOnlyAsync did not refuse a running game.");

        // A failing pack check stops before the installer is created.
        var failingBridge = new BridgeClient("bridge.py", (_, _, _) => Task.FromResult(new JsonObject
        {
            ["ok"] = false, ["context"] = "check-pack", ["message"] = "refused by bridge"
        }));
        var failing = new InstallAndTest(layout, data, failingBridge,
            loadInputs: () => inputs,
            runningGames: () => Array.Empty<int>(),
            createInstaller: (_, _) => throw new Exception("Installer created despite failed check."),
            launch: (_, _, _, _) => throw new Exception("InstallOnlyAsync started the game."));
        await ExpectAsync<BridgeException>(() => failing.InstallOnlyAsync(run),
            "InstallOnlyAsync did not refuse a failed pack check.");

        // Success: the check runs before the installer, the install happens, nothing launches.
        events.Clear();
        var service = MakeService(() => Array.Empty<int>(), (_, _) =>
        {
            events.Add("factory");
            return new FakeInstaller
            {
                RefreshAction = _ => events.Add("refresh"),
                InstallAction = (_, _) =>
                {
                    events.Add("install");
                    return Task.FromResult(installed);
                }
            };
        });
        var result = await service.InstallOnlyAsync(run);
        Require(!result.Launched && !result.Cancelled && !result.Warnings.Any()
            && result.Message == "Installed."
            && events.SequenceEqual(new[] { "check-pack", "factory", "refresh", "install" }),
            "InstallOnlyAsync did not check, install and stop without launching.");

        // A modular content profile only blocks a launch; InstallOnlyAsync never launches.
        var modularSettings = new LauncherSettings
        {
            GamePath = stock, PackFolder = library, ModularContentProfile = "arena"
        };
        var modularInputs = new LauncherInputs(modularSettings, stock, runtime);
        var modularService = new InstallAndTest(layout, data, bridge,
            loadInputs: () => modularInputs,
            runningGames: () => Array.Empty<int>(),
            createInstaller: (_, _) => new FakeInstaller
            {
                InstallAction = (_, _) => Task.FromResult(installed)
            },
            launch: (_, _, _, _) => throw new Exception("The game was started."));
        var modularOnly = await modularService.InstallOnlyAsync(run);
        Require(!modularOnly.Launched && modularOnly.Message == "Installed.",
            "InstallOnlyAsync refused a modular content profile although it never launches.");
        await ExpectAsync<InvalidOperationException>(() => modularService.InstallAsync(run),
            "InstallAsync lost its modular-content-profile refusal.");

        // A cancel that arrives while the installer writes keeps the transaction and says so.
        using var cts = new CancellationTokenSource();
        var cancelService = MakeService(() => Array.Empty<int>(), (_, _) => new FakeInstaller
        {
            InstallAction = (_, progress) =>
            {
                cts.Cancel();
                return Task.FromResult(installed);
            }
        });
        var cancelled = await cancelService.InstallOnlyAsync(run, cancellation: cts.Token);
        Require(cancelled.Cancelled && !cancelled.Launched
            && cancelled.Message.Contains("Installation completed")
            && ReferenceEquals(cancelled.InstalledPack, installed),
            "InstallOnlyAsync lost the completed installation on cancel.");
    }

    // ----- the shared MapExports factory -----

    private static void CheckSharedFactory(string root)
    {
        var map = MapProject.Create(Folder(root, "factory-map"),
            MapProject.NewDocument("ridge", "Ridge", "c1"));
        var layout = FakeLayout(Folder(root, "factory-app"));
        var exports = MapExports.CreateDefault(map, layout, Folder(root, "factory-data"));
        Require(exports.Newest is null, "A fresh shared MapExports claimed a checked pack.");
        exports.Close();
    }

    // ----- one-open manifest read and archive hash -----

    private static void CheckReadPackManifestAndHash(string root)
    {
        var archive = WritePackZip(
            Path.Combine(Folder(root, "manifest-hash-packs"), "ridge-1.0.0.mw3pack"),
            "ridge", "1.0.0");
        var (manifest, hash) = CampaignMapImport.ReadPackManifestAndHash(archive);
        Require(hash == PackExports.HashArchive(archive)
            && manifest.Id == "ridge" && manifest.Version == "1.0.0"
            && manifest.Fingerprint == PackJsonFingerprint("ridge", "1.0.0")
            && CampaignMapImport.ReadPackManifest(archive) == manifest,
            "ReadPackManifestAndHash did not read the manifest and hash the same open file.");

        // Nobody can replace the archive between the two reads, so both describe one file.
        bool wasReplaced = false;
        var guarded = CampaignMapImport.ReadPackManifestAndHash(archive, betweenReads: () =>
        {
            try
            {
                WritePackZip(archive, "other", "9.9.9");
                wasReplaced = true;
            }
            catch (IOException) { }
        });
        Require(!wasReplaced && guarded.Sha256 == hash && guarded.Manifest == manifest,
            "The archive could be replaced between reading its hash and its manifest.");

        // Replacing the file changes what the same reader sees, so a post-check re-hash
        // can tell a swapped archive from the checked one.
        WritePackZip(archive, "other", "9.9.9");
        var swapped = CampaignMapImport.ReadPackManifestAndHash(archive);
        Require(swapped.Sha256 != hash && swapped.Manifest.Id == "other"
            && swapped.Manifest.Fingerprint != manifest.Fingerprint,
            "ReadPackManifestAndHash did not notice a replaced archive.");
    }

    // ----- the import flow -----

    private static async Task CheckHappyBuildImportAsync(string root)
    {
        var f = NewFixture(root, "happy");
        f.NotInGame.Add(new JsonObject { ["field"] = "lighting.fog", ["issue"] = 1019 });
        f.Choices.Enqueue(0);              // build the map project now
        f.YesNo.Enqueue(true);              // install the pack
        f.Maps.Enqueue(Library());           // nothing installed yet
        f.Maps.Enqueue(Library(InstalledRidge(f)));

        var result = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);

        var entry = result.AddedMission;
        Require(entry is not null && f.Campaign.Missions.Count == 1
            && entry!.MissionId == "m01"
            && entry.PackId == "ridge" && entry.PackVersion == "1.0.0"
            && entry.PackFingerprint == PackJsonFingerprint("ridge", "1.0.0")
            && entry.World == "ridge" && entry.MissionNumber == 1,
            "The built pack's mission was not added with the installed pack's own stamp.");
        Require(f.Calls.SequenceEqual(new[]
            { "map-check-project", "map-prepare", "map-extract-assets", "map-build-pack" }),
            "The build path did not check, prepare, extract and build in order.");
        Require(f.FactoryChecks.SequenceEqual(new[] { f.BuiltArchive! })
            && f.ImportChecks.Count == 0 && f.Installs.Count == 1
            && f.Installs[0].Archive == f.BuiltArchive
            && f.Installs[0].Sha256 == PackExports.HashArchive(f.BuiltArchive!)
            && f.MapsCalls == 2 && result.RefreshedMaps!.Packs.Count == 1
            && result.Status.Contains("Added mission m01")
            && result.DetailLines.Any(line => line.Contains("not used in the game yet")
                && line.Contains("fog") && !line.Contains("#1019")),
            "The happy import lost the game check, the install, the refresh or the not-in-game note.");
        Require(!result.InstalledNotAdded, "A successful import was marked installed-not-added.");

        // MapExports subscribed to its project, so Close must have let go on this path.
        f.Map.Title = "Ridge Edited";
        Require(f.Exports!.Newest is not null,
            "The import did not Close() its MapExports: an edit still cleared the checked pack.");
    }

    private static async Task CheckSkippableProblemsAsync(string root)
    {
        // Leaving the unsupported objects out builds with --skip-unsupported.
        var f = NewFixture(root, "skip-yes");
        f.CheckProblems.Add(SkippableProblem());
        f.Choices.Enqueue(0);
        f.YesNo.Enqueue(true);              // leave them out
        f.YesNo.Enqueue(true);              // install
        f.Maps.Enqueue(Library());
        f.Maps.Enqueue(Library(InstalledRidge(f)));
        var result = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);
        Require(f.BuildSawSkip && result.AddedMission is not null
            && f.Questions.Count == 2 && f.Questions[0].Message.Contains("tripod_1")
            && f.Questions[0].Message.Contains("Leave them out"),
            "The leave-out question did not list the skippable object or the build skipped nothing.");

        // Answering No stops before anything is built or installed.
        var no = NewFixture(root, "skip-no");
        no.CheckProblems.Add(SkippableProblem());
        no.Choices.Enqueue(0);
        no.YesNo.Enqueue(false);
        var stopped = await no.CreateImport().RunAsync(
            no.Campaign, () => no.StillCurrent, null, no.Cancellation.Token);
        Require(stopped.AddedMission is null && no.Campaign.Missions.Count == 0
            && stopped.Status.Contains("not left out")
            && no.Calls.SequenceEqual(new[] { "map-check-project" })
            && no.Installs.Count == 0 && no.MapsCalls == 0,
            "Answering No to the leave-out question did not stop cleanly.");
    }

    private static async Task CheckBlockingProblemStopsAsync(string root)
    {
        var f = NewFixture(root, "blocking");
        f.CheckProblems.Add(new JsonObject
        {
            ["code"] = "details", ["message"] = "The title is missing.",
            ["field"] = "pack_title", ["asset_id"] = null, ["skippable"] = false
        });
        var result = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);
        Require(result.AddedMission is null && f.Campaign.Missions.Count == 0
            && result.Status.Contains("can't be left out")
            && result.DetailLines.Contains("The title is missing.")
            && f.Calls.SequenceEqual(new[] { "map-check-project" })
            && f.Installs.Count == 0 && f.Questions.Count == 0,
            "A non-skippable problem did not stop the import with its problems listed.");
    }

    private static async Task CheckExportedPackAsync(string root)
    {
        // A correct exported pack is game-checked, hashed and installed.
        var f = NewFixture(root, "exported-ok");
        f.ExportedPackFile = WritePackZip(
            Path.Combine(Folder(root, "exported-ok-packs"), "ridge-1.0.0.mw3pack"), "ridge", "1.0.0");
        f.Choices.Enqueue(1);              // use an exported pack
        f.YesNo.Enqueue(true);             // install
        f.Maps.Enqueue(Library());
        f.Maps.Enqueue(Library(InstalledRidge(f)));
        var result = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);
        Require(result.AddedMission is not null && f.Campaign.Missions.Count == 1
            && f.ImportChecks.SequenceEqual(new[] { f.ExportedPackFile })
            && f.Installs.Count == 1 && f.Installs[0].Archive == f.ExportedPackFile
            && f.Installs[0].Sha256 == PackExports.HashArchive(f.ExportedPackFile)
            && !f.Calls.Contains("map-build-pack"),
            "The exported pack was not game-checked, hashed and installed instead of built.");

        // A pack whose pack.json id is another pack's is refused.
        var wrong = NewFixture(root, "exported-wrong");
        wrong.WrongPackFile = WritePackZip(
            Path.Combine(Folder(root, "exported-wrong-packs"), "other-1.0.0.mw3pack"), "other", "1.0.0");
        wrong.ExportedPackFile = wrong.WrongPackFile;
        wrong.Choices.Enqueue(1);
        var refused = await wrong.CreateImport().RunAsync(
            wrong.Campaign, () => wrong.StillCurrent, null, wrong.Cancellation.Token);
        Require(refused.AddedMission is null && wrong.Campaign.Missions.Count == 0
            && refused.Status.Contains("not this map project's pack id")
            && refused.Status.Contains("'other'")
            && wrong.ImportChecks.Count == 0 && wrong.Installs.Count == 0,
            "A pack with a wrong pack.json id was not refused before the game check.");

        // A file that is no .mw3pack is refused too.
        var notPack = NewFixture(root, "exported-notpack");
        var textFile = Path.Combine(Folder(root, "exported-notpack-packs"), "notes.zip");
        File.WriteAllText(textFile, "not a pack");
        notPack.ExportedPackFile = textFile;
        notPack.Choices.Enqueue(1);
        var stopped = await notPack.CreateImport().RunAsync(
            notPack.Campaign, () => notPack.StillCurrent, null, notPack.Cancellation.Token);
        Require(stopped.AddedMission is null && stopped.Status.Contains("not an .mw3pack")
            && notPack.ImportChecks.Count == 0 && notPack.Installs.Count == 0,
            "A non-.mw3pack file was not refused.");
    }

    // A .mw3pack swapped between the manifest read, the game check and the install hash is
    // refused instead of installed.
    private static async Task CheckSwappedExportedPackAsync(string root)
    {
        var f = NewFixture(root, "exported-swapped");
        f.ExportedPackFile = WritePackZip(
            Path.Combine(Folder(root, "exported-swapped-packs"), "ridge-1.0.0.mw3pack"),
            "ridge", "1.0.0");
        f.SwapDuringCheck = true;
        f.Choices.Enqueue(1);              // use an exported pack
        await ExpectAsync<InvalidDataException>(() => f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token),
            "A pack swapped during the game check was not refused.");
        Require(f.ImportChecks.Count == 1 && f.Installs.Count == 0
            && f.Campaign.Missions.Count == 0,
            "A swapped pack was installed or added to the campaign.");
    }

    private static async Task CheckCancelAtEachStepAsync(string root)
    {
        // Cancel during the project check: nothing is built or installed.
        var duringCheck = NewFixture(root, "cancel-check");
        duringCheck.CancelDuringCheck = true;
        duringCheck.Choices.Enqueue(0);
        await ExpectAsync<OperationCanceledException>(() => duringCheck.CreateImport().RunAsync(
            duringCheck.Campaign, () => duringCheck.StillCurrent, null, duringCheck.Cancellation.Token),
            "Cancel during the check did not surface.");
        Require(duringCheck.Campaign.Missions.Count == 0 && duringCheck.Installs.Count == 0
            && duringCheck.Calls.SequenceEqual(new[] { "map-check-project" }),
            "A cancel during the check still built or installed.");

        // Cancel during the build.
        var duringBuild = NewFixture(root, "cancel-build");
        duringBuild.CancelDuringBuild = true;
        duringBuild.Choices.Enqueue(0);
        await ExpectAsync<OperationCanceledException>(() => duringBuild.CreateImport().RunAsync(
            duringBuild.Campaign, () => duringBuild.StillCurrent, null, duringBuild.Cancellation.Token),
            "Cancel during the build did not surface.");
        Require(duringBuild.Campaign.Missions.Count == 0 && duringBuild.Installs.Count == 0
            && duringBuild.Calls.Contains("map-build-pack"),
            "A cancel during the build still installed or added.");

        // Cancel while the installer writes, reported as a cancelled result: installed, not added,
        // and the map list is refreshed.
        var duringInstall = NewFixture(root, "cancel-install-result");
        duringInstall.InstallMode = "cancelled-result";
        duringInstall.Choices.Enqueue(0);
        duringInstall.YesNo.Enqueue(true);
        duringInstall.Maps.Enqueue(Library());
        duringInstall.Maps.Enqueue(Library(InstalledRidge(duringInstall)));
        var result = await duringInstall.CreateImport().RunAsync(
            duringInstall.Campaign, () => duringInstall.StillCurrent, null, duringInstall.Cancellation.Token);
        Require(result.InstalledNotAdded && result.AddedMission is null
            && duringInstall.Campaign.Missions.Count == 0
            && result.Status.Contains("installed, not added")
            && duringInstall.Installs.Count == 1 && duringInstall.MapsCalls == 2
            && result.RefreshedMaps!.Packs.Count == 1,
            "A cancel after the install did not say installed-not-added or refresh the maps.");

        // Cancel racing the installer, which still landed: the library says so, so it is
        // reported installed, not added instead of pretending nothing happened.
        var raced = NewFixture(root, "cancel-install-raced");
        raced.InstallMode = "throw-cancel";
        raced.Choices.Enqueue(0);
        raced.YesNo.Enqueue(true);
        raced.Maps.Enqueue(Library());
        raced.Maps.Enqueue(Library(InstalledRidge(raced)));   // the probe: the install landed
        raced.Maps.Enqueue(Library(InstalledRidge(raced)));   // the refresh
        var racedResult = await raced.CreateImport().RunAsync(
            raced.Campaign, () => raced.StillCurrent, null, raced.Cancellation.Token);
        Require(racedResult.InstalledNotAdded && racedResult.AddedMission is null
            && raced.Campaign.Missions.Count == 0 && raced.Installs.Count == 1 && raced.MapsCalls == 2
            && racedResult.Status.Contains("installed, not added"),
            "A cancel racing a landed install was not reported as installed, not added.");

        // Cancel racing the installer when nothing landed: a plain cancel, nothing added.
        var missed = NewFixture(root, "cancel-install-missed");
        missed.InstallMode = "throw-cancel";
        missed.Choices.Enqueue(0);
        missed.YesNo.Enqueue(true);
        missed.Maps.Enqueue(Library());
        missed.Maps.Enqueue(Library());                      // the probe finds no such pack
        await ExpectAsync<OperationCanceledException>(() => missed.CreateImport().RunAsync(
            missed.Campaign, () => missed.StillCurrent, null, missed.Cancellation.Token),
            "A cancel that installed nothing did not surface as a cancel.");
        Require(missed.Campaign.Missions.Count == 0, "A cancelled import still added a mission.");

        // The damaged copy of the same pack was there before, and nothing landed: a plain cancel.
        var damaged = NewFixture(root, "cancel-install-damaged");
        damaged.InstallMode = "throw-cancel";
        damaged.Choices.Enqueue(0);
        damaged.YesNo.Enqueue(true);
        damaged.Maps.Enqueue(Library(BrokenRidge(damaged)));
        damaged.Maps.Enqueue(Library(BrokenRidge(damaged)));
        await ExpectAsync<OperationCanceledException>(() => damaged.CreateImport().RunAsync(
            damaged.Campaign, () => damaged.StillCurrent, null, damaged.Cancellation.Token),
            "The damaged copy from before counted as a completed install.");

        // The map list can't be read after the cancelled install: the install is still reported.
        var unreadable = NewFixture(root, "cancel-install-unreadable");
        unreadable.InstallMode = "cancelled-result";
        unreadable.Choices.Enqueue(0);
        unreadable.YesNo.Enqueue(true);
        unreadable.Maps.Enqueue(Library());
        unreadable.FailRefresh = true;
        var unreadableResult = await unreadable.CreateImport().RunAsync(
            unreadable.Campaign, () => unreadable.StillCurrent, null,
            unreadable.Cancellation.Token);
        Require(unreadableResult.InstalledNotAdded && unreadableResult.RefreshedMaps is null
            && unreadableResult.DetailLines.Any(line => line.Contains("no list today"))
            && unreadableResult.TechnicalLines.Any(line => line.Contains("Installed at: ")),
            "A failed refresh hid the completed install.");

        // Cancel during the refresh after a completed install: installed, not added.
        var duringRefresh = NewFixture(root, "cancel-refresh");
        duringRefresh.CancelDuringRefresh = true;
        duringRefresh.Choices.Enqueue(0);
        duringRefresh.YesNo.Enqueue(true);
        duringRefresh.Maps.Enqueue(Library());
        duringRefresh.Maps.Enqueue(Library(InstalledRidge(duringRefresh))); // the refresh
        var refreshResult = await duringRefresh.CreateImport().RunAsync(
            duringRefresh.Campaign, () => duringRefresh.StillCurrent, null,
            duringRefresh.Cancellation.Token);
        Require(refreshResult.InstalledNotAdded && refreshResult.AddedMission is null
            && duringRefresh.Campaign.Missions.Count == 0 && duringRefresh.Installs.Count == 1
            && refreshResult.Status.Contains("installed, not added")
            && refreshResult.RefreshedMaps!.Packs.Count == 1,
            "A cancel during the post-install refresh did not refresh and report.");
    }

    // Cancelling while the same pack is already installed (install skipped) is a plain cancel,
    // not "installed, not added": this operation never installed anything.
    private static async Task CheckCancelWithoutInstallAttemptAsync(string root)
    {
        var f = NewFixture(root, "cancel-skipped-install");
        f.Choices.Enqueue(0);                          // build
        f.Maps.Enqueue(Library(InstalledRidge(f)));    // same usable bytes: install skipped
        f.CancelDuringRefresh = true;                  // the post-skip refresh is cancelled
        f.Maps.Enqueue(Library(InstalledRidge(f)));
        await ExpectAsync<OperationCanceledException>(() => f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token),
            "A cancel on the skipped-install path did not surface as a plain cancel.");
        Require(f.Campaign.Missions.Count == 0 && f.Installs.Count == 0 && f.MapsCalls == 2,
            "A cancel on the skipped-install path installed or added something.");
    }

    // A cancel that lands while the mission-choice question is open must not add the mission,
    // but an already completed install is still reported installed-not-added.
    private static async Task CheckCancelAtMissionChoiceAsync(string root)
    {
        var f = NewFixture(root, "cancel-at-choice");
        f.Choices.Enqueue(0);                          // build
        f.YesNo.Enqueue(true);                         // install
        f.Maps.Enqueue(Library());
        f.Maps.Enqueue(Library(TwoMissionRidge(f)));   // the refresh
        f.CancelDuringMissionChoice = true;
        f.Choices.Enqueue(1);                          // a valid choice, then cancel
        f.Maps.Enqueue(Library(TwoMissionRidge(f)));   // the probe in the cancel handler
        var result = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);
        Require(result.InstalledNotAdded && result.AddedMission is null
            && f.Campaign.Missions.Count == 0 && f.Installs.Count == 1,
            "A cancel at the mission choice still added the mission.");

        // Closing the question without an answer is no cancel of the operation, but the pack is
        // installed all the same.
        var closed = NewFixture(root, "choice-closed");
        closed.Choices.Enqueue(0);                     // build
        closed.YesNo.Enqueue(true);                    // install
        closed.Maps.Enqueue(Library());
        closed.Maps.Enqueue(Library(TwoMissionRidge(closed)));
        closed.Choices.Enqueue(-1);
        var closedResult = await closed.CreateImport().RunAsync(
            closed.Campaign, () => closed.StillCurrent, null, closed.Cancellation.Token);
        Require(closedResult.InstalledNotAdded && closedResult.AddedMission is null
            && closedResult.RefreshedMaps!.Packs.Count == 1
            && closedResult.Status.Contains("installed, not added")
            && closed.Campaign.Missions.Count == 0,
            "Closing the mission question hid the completed install.");
    }

    private static async Task CheckReplacedProjectAsync(string root)
    {
        // The project is replaced while the operation runs: nothing is written to it.
        var f = NewFixture(root, "replaced");
        f.ReplaceDuringInstall = true;       // the open project changes after the install
        f.Choices.Enqueue(0);                 // build
        f.YesNo.Enqueue(true);               // install
        f.Maps.Enqueue(Library());
        f.Maps.Enqueue(Library(TwoMissionRidge(f)));
        var result = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);
        Require(result.AddedMission is null && f.Campaign.Missions.Count == 0
            && result.Status.Contains("closed or replaced")
            && f.Installs.Count == 1 && result.RefreshedMaps is not null,
            "A project replaced during the import was still written to.");
    }

    private static async Task CheckPackAfterInstallAsync(string root)
    {
        // The pack is missing from the refreshed list: say so, add nothing.
        var missing = NewFixture(root, "after-missing");
        missing.Choices.Enqueue(0);
        missing.YesNo.Enqueue(true);
        missing.Maps.Enqueue(Library());
        missing.Maps.Enqueue(Library());
        var missingResult = await missing.CreateImport().RunAsync(
            missing.Campaign, () => missing.StillCurrent, null, missing.Cancellation.Token);
        Require(missingResult.AddedMission is null && missing.Campaign.Missions.Count == 0
            && missingResult.Status.Contains("not listed")
            && missingResult.RefreshedMaps is not null && missing.Installs.Count == 1,
            "A pack missing after the install was not reported.");

        // Another program replaced the pack with other content under the same id and version.
        var swapped = NewFixture(root, "after-swapped");
        swapped.Choices.Enqueue(0);
        swapped.YesNo.Enqueue(true);
        swapped.Maps.Enqueue(Library());
        swapped.Maps.Enqueue(Library(PackWithOneMission("ridge", "1.0.0", "fp-other")));
        var swappedResult = await swapped.CreateImport().RunAsync(
            swapped.Campaign, () => swapped.StillCurrent, null, swapped.Cancellation.Token);
        Require(swappedResult.AddedMission is null && swapped.Campaign.Missions.Count == 0
            && swappedResult.Status.Contains("replaced meanwhile"),
            "A mission of another pack with the same id was added.");

        // The pack is listed but unusable: its problem is shown, nothing is added.
        var unusable = NewFixture(root, "after-unusable");
        unusable.Choices.Enqueue(0);
        unusable.YesNo.Enqueue(true);
        unusable.Maps.Enqueue(Library());
        unusable.Maps.Enqueue(Library(new CampaignMap(
            "ridge", "Ridge", "1.0.0", PackJsonFingerprint("ridge", "1.0.0"),
            false, "missing ridge.gs", new List<CampaignMapMission>())));
        var unusableResult = await unusable.CreateImport().RunAsync(
            unusable.Campaign, () => unusable.StillCurrent, null, unusable.Cancellation.Token);
        Require(unusableResult.AddedMission is null && unusable.Campaign.Missions.Count == 0
            && unusableResult.Status.Contains("missing ridge.gs"),
            "An unusable pack after the install did not show its problem.");

        // Several missions: the choice decides which one is added.
        var several = NewFixture(root, "after-several");
        several.Choices.Enqueue(0);          // build
        several.YesNo.Enqueue(true);         // install
        several.Maps.Enqueue(Library());
        several.Maps.Enqueue(Library(TwoMissionRidge(several)));
        several.Choices.Enqueue(1);         // second mission
        var severalResult = await several.CreateImport().RunAsync(
            several.Campaign, () => several.StillCurrent, null, several.Cancellation.Token);
        Require(severalResult.AddedMission is { World: "ridge", MissionNumber: 2 }
            && several.Campaign.Missions.Count == 1
            && several.ChoiceQuestions.Count == 2
            && several.ChoiceQuestions[0].Sentence.Contains("Changes made since that export")
            && several.ChoiceQuestions[1].Title.Contains("Choose the mission")
            && several.ChoiceQuestions[1].Sentence == "The pack has more than one mission."
            && several.ChoiceQuestions[1].Options.SequenceEqual(new[] { "Mission 1", "Mission 2" }),
            "A pack with several missions did not offer the explained choice or added the wrong one.");
    }

    private static async Task CheckSamePackAlreadyInstalledAsync(string root)
    {
        var f = NewFixture(root, "already");
        f.Choices.Enqueue(0);                // build
        f.Maps.Enqueue(Library(InstalledRidge(f)));   // same version and bytes installed
        f.Maps.Enqueue(Library(InstalledRidge(f)));   // the refresh after the skipped install
        var result = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);
        Require(result.AddedMission is not null && f.Installs.Count == 0
            && f.Questions.Count == 0 && f.MapsCalls == 2
            && result.DetailLines.Any(line => line.Contains("already installed")
                && line.Contains("same bytes")),
            "An already installed identical pack did not skip the install and say so.");
    }

    // An installed pack with the same bytes but a damaged payload is not "the same bytes":
    // the flow must offer to replace it instead of failing later.
    private static async Task CheckBrokenInstalledPackAsync(string root)
    {
        var f = NewFixture(root, "already-broken");
        f.Choices.Enqueue(0);                          // build
        f.YesNo.Enqueue(true);                         // install over the broken one
        f.Maps.Enqueue(Library(BrokenRidge(f)));       // same version and fingerprint, unusable
        f.Maps.Enqueue(Library(InstalledRidge(f)));    // the refresh after the install
        var result = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);
        Require(result.AddedMission is not null && f.Installs.Count == 1
            && f.Questions.Count == 1
            && f.Questions[0].Message.Contains("replaces the installed version"),
            "A damaged installed pack did not prompt a reinstall.");
    }

    // Opening a map project with duplicate asset ids dirties it; the repair is written only
    // after the modder agrees, and a No stops without touching the files.
    private static async Task CheckDirtyMapProjectAsync(string root)
    {
        var no = NewFixture(root, "dirty-no");
        MakeDirtyMap(no);
        var projectPath = Path.Combine(no.MapFolder, "project.json");
        var before = File.ReadAllBytes(projectPath);
        no.YesNo.Enqueue(false);                       // do not save the repairs
        var stopped = await no.CreateImport().RunAsync(
            no.Campaign, () => no.StillCurrent, null, no.Cancellation.Token);
        Require(stopped.AddedMission is null && no.Campaign.Missions.Count == 0
            && stopped.Status.Contains("not saved")
            && no.Questions.Count == 1
            && no.Questions[0].Message.Contains("duplicate asset_id")
            && File.ReadAllBytes(projectPath).SequenceEqual(before)
            && no.Calls.Count == 0 && no.Installs.Count == 0,
            "Answering No to saving a dirty map project still wrote or checked it.");

        var yes = NewFixture(root, "dirty-yes");
        MakeDirtyMap(yes);
        var yesPath = Path.Combine(yes.MapFolder, "project.json");
        var yesBefore = File.ReadAllBytes(yesPath);
        yes.YesNo.Enqueue(true);                       // save the repairs
        yes.Choices.Enqueue(0);                        // build
        yes.YesNo.Enqueue(true);                       // install
        yes.Maps.Enqueue(Library());
        yes.Maps.Enqueue(Library(InstalledRidge(yes)));
        var result = await yes.CreateImport().RunAsync(
            yes.Campaign, () => yes.StillCurrent, null, yes.Cancellation.Token);
        Require(result.AddedMission is not null
            && yes.Questions[0].Message.Contains("duplicate asset_id")
            && !File.ReadAllBytes(yesPath).SequenceEqual(yesBefore)
            && yes.Calls.Contains("map-check-project"),
            "Answering Yes did not save the opening repairs before checking.");
    }

    private static async Task CheckReplaceQuestionAsync(string root)
    {
        // A different version is installed: the question says it replaces version X with Y.
        var f = NewFixture(root, "replace-no");
        f.Choices.Enqueue(0);
        f.YesNo.Enqueue(false);             // do not install
        f.Maps.Enqueue(Library(PackWithOneMission("ridge", "0.9.0", "fp-old")));
        var stopped = await f.CreateImport().RunAsync(
            f.Campaign, () => f.StillCurrent, null, f.Cancellation.Token);
        Require(stopped.AddedMission is null && f.Campaign.Missions.Count == 0
            && stopped.Status.Contains("Not installed")
            && f.Installs.Count == 0 && f.MapsCalls == 1
            && f.Questions.Count == 1
            && f.Questions[0].Message.Contains("ridge")
            && f.Questions[0].Message.Contains("1.0.0")
            && f.Questions[0].Message.Contains("replaces the installed version 0.9.0"),
            "The replace question did not name the pack, the new version and the replaced one.");

        // Answering Yes installs and adds.
        var yes = NewFixture(root, "replace-yes");
        yes.Choices.Enqueue(0);
        yes.YesNo.Enqueue(true);
        yes.Maps.Enqueue(Library(PackWithOneMission("ridge", "0.9.0", "fp-old")));
        yes.Maps.Enqueue(Library(InstalledRidge(yes)));
        var added = await yes.CreateImport().RunAsync(
            yes.Campaign, () => yes.StillCurrent, null, yes.Cancellation.Token);
        Require(added.AddedMission is not null && yes.Installs.Count == 1
            && yes.Questions[0].Message.Contains("replaces the installed version 0.9.0"),
            "Answering Yes to the replace question did not install and add.");
    }

    // ----- fixture -----

    private sealed class Fixture
    {
        public string Root = null!;
        public string Stock = null!;
        public string LibraryRoot = null!;
        public string ModsRoot = null!;
        public string Cache = null!;
        public ModStudioLayout Layout = null!;
        public LauncherInputs Inputs = null!;
        public CampaignProject Campaign = null!;
        public MapProject Map = null!;
        public string MapFolder = null!;
        public MapBridge Bridge = null!;
        public MapExports? Exports;
        public readonly List<string> Calls = new();
        public readonly List<string> FactoryChecks = new();
        public readonly List<string> ImportChecks = new();
        public readonly List<ExportRun> Installs = new();
        public readonly Queue<CampaignMapLibrary> Maps = new();
        public int MapsCalls;
        public bool CancelDuringCheck;
        public bool CancelDuringBuild;
        public bool CancelDuringRefresh;
        public bool FailRefresh;
        public bool ReplaceDuringInstall;
        public bool SwapDuringCheck;
        public bool CancelDuringMissionChoice;
        public string InstallMode = "ok";
        public string? BuiltArchive;
        public bool BuildSawSkip;
        public readonly JsonArray CheckProblems = new();
        public readonly JsonArray NotInGame = new();
        public string PackId = "ridge";
        public string PackVersion = "1.0.0";
        public string ExportedPackFile = null!;
        public string WrongPackFile = null!;
        public readonly Queue<int> Choices = new();
        public readonly Queue<bool> YesNo = new();
        public readonly List<(string Title, string Message)> Questions = new();
        public readonly List<(string Title, string Sentence, IReadOnlyList<string> Options)>
            ChoiceQuestions = new();
        public bool StillCurrent = true;
        public CancellationTokenSource Cancellation = new();

        public CampaignMapImport CreateImport()
        {
            var import = new CampaignMapImport(Layout, Root, () => Inputs)
            {
                PickMapProjectFolder = _ => MapFolder,
                PickExportedPack = _ => ExportedPackFile,
                AskChoice = (title, sentence, options) =>
                {
                    ChoiceQuestions.Add((title, sentence, options));
                    if (CancelDuringMissionChoice && ChoiceQuestions.Count == 2)
                        Cancellation.Cancel();
                    return Choices.Count > 0 ? Choices.Dequeue() : -1;
                },
                AskYesNo = (title, message) =>
                {
                    Questions.Add((title, message));
                    return YesNo.Count > 0 ? YesNo.Dequeue() : false;
                },
                OpenMapProject = folder => Map = MapProject.Open(folder, Layout.InstallRoot),
                CreateExports = map =>
                {
                    Exports = new MapExports(map, Bridge, () => Inputs,
                        () => new MapToolFolders(Stock, Root, Cache),
                        (archive, _, _) =>
                        {
                            FactoryChecks.Add(archive);
                            return Task.CompletedTask;
                        });
                    return Exports;
                },
                SaveMap = map => { map.Save(); return true; },
                CheckPack = (archive, _, _) =>
                {
                    ImportChecks.Add(archive);
                    if (SwapDuringCheck && archive == ExportedPackFile)
                        WritePackZip(archive, "other", "9.9.9");
                    return Task.CompletedTask;
                },
                ResolveInputsAndLibrary = () => (Inputs, ModsRoot),
                ListMaps = (_, _, token) =>
                {
                    MapsCalls++;
                    token.ThrowIfCancellationRequested();
                    if (FailRefresh && MapsCalls >= 2)
                        throw new IOException("There is no list today.");
                    if (CancelDuringRefresh && MapsCalls >= 2 && token.CanBeCanceled)
                    {
                        Cancellation.Cancel();
                        throw new OperationCanceledException(token);
                    }
                    return Task.FromResult(Maps.Dequeue());
                },
                InstallOnly = (run, _, _, token) =>
                {
                    Installs.Add(run);
                    if (ReplaceDuringInstall) StillCurrent = false;
                    if (InstallMode == "throw-cancel")
                    {
                        Cancellation.Cancel();
                        throw new OperationCanceledException(token);
                    }
                    bool cancelled = InstallMode == "cancelled-result";
                    if (cancelled) Cancellation.Cancel();
                    return Task.FromResult(new InstallAndTestResult(
                        new PackManifest
                        {
                            Id = PackId,
                            Version = PackVersion,
                            DirectoryPath = Path.Combine(ModsRoot, PackId)
                        },
                        false, cancelled,
                        "Pack installed at " + Path.Combine(ModsRoot, PackId) + ".",
                        null, null));
                },
            };
            return import;
        }
    }

    /// <summary>A map whose export runs with made-up tools, for checks of the Map section.</summary>
    internal static (MapProject Map, Func<MapProject, MapExports> CreateExports) ExportableMap(
        string root)
    {
        var fixture = NewFixture(root, "exportable");
        return (fixture.Map, fixture.CreateImport().CreateExports);
    }

    private static Fixture NewFixture(string root, string name)
    {
        var f = new Fixture
        {
            Root = Folder(root, name),
            Stock = Folder(root, name + "-stock"),
            LibraryRoot = Folder(root, name + "-library"),
            Cache = Folder(root, name + "-cache"),
        };
        f.ModsRoot = PackLibrary.ModsRoot(f.LibraryRoot, GameCatalog.Mw3);
        f.Layout = FakeLayout(Folder(root, name + "-app"));
        f.Inputs = new LauncherInputs(
            new LauncherSettings { GamePath = f.Stock, PackFolder = f.LibraryRoot },
            f.Stock, Path.Combine(f.Root, "mw3.exe"));
        f.MapFolder = Path.Combine(f.Root, "map");
        f.Map = MapProject.Create(f.MapFolder, MapProject.NewDocument("ridge", "Ridge", "c1"));
        f.Campaign = CampaignProject.Create(Path.Combine(f.Root, "campaign"), "camp_" + name, "Camp");
        f.Bridge = new MapBridge("bridge.py", (arguments, _, token) =>
        {
            var command = arguments[3];
            f.Calls.Add(command);
            switch (command)
            {
                case "map-check-project":
                    token.ThrowIfCancellationRequested();
                    if (f.CancelDuringCheck)
                    {
                        f.Cancellation.Cancel();
                        return Task.FromCanceled<JsonObject>(token);
                    }
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["pack_id"] = f.PackId,
                        ["title"] = "Ridge",
                        ["version"] = f.PackVersion,
                        ["instant_action"] = true,
                        ["missions"] = new JsonArray(
                            new JsonObject { ["world"] = f.PackId, ["number"] = 1 }),
                        ["problems"] = (JsonArray)f.CheckProblems.DeepClone()!,
                        ["not_in_game"] = (JsonArray)f.NotInGame.DeepClone()!
                    });
                case "map-prepare":
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["base"] = "c1",
                        ["caches"] = new JsonObject
                        {
                            ["c1_recon"] = MakeFolder(f.Cache, "c1_recon")
                        }
                    });
                case "map-extract-assets":
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["base"] = "c1",
                        ["terrain"] = MakeFile(f.Cache, "terrain.json"),
                        ["objects"] = MakeFile(f.Cache, "objects.json"),
                        // Map tools that also read the game's own buildings must name their file.
                        ["scenery"] = MakeFile(f.Cache, "scenery.json"),
                        ["textures"] = MakeFolder(f.Cache, "textures"),
                        ["missing_textures"] = new JsonArray()
                    });
                case "map-build-pack":
                    f.BuildSawSkip = arguments.Contains("--skip-unsupported");
                    token.ThrowIfCancellationRequested();
                    if (f.CancelDuringBuild)
                    {
                        f.Cancellation.Cancel();
                        return Task.FromCanceled<JsonObject>(token);
                    }
                    var output = ArgValue(arguments, "--output")!;
                    var built = Path.Combine(output, $"{f.PackId}-{f.PackVersion}.mw3pack");
                    WritePackZip(built, f.PackId, f.PackVersion);
                    f.BuiltArchive = built;
                    return Task.FromResult(new JsonObject
                    {
                        ["archive"] = built,
                        ["sha256"] = PackExports.HashArchive(built),
                        ["ok"] = true,
                        ["pack_id"] = f.PackId,
                        ["title"] = "Ridge",
                        ["version"] = f.PackVersion,
                        ["instant_action"] = true,
                        ["missions"] = new JsonArray(
                            new JsonObject { ["world"] = f.PackId, ["number"] = 1 }),
                        ["left_out"] = new JsonArray(),
                        ["not_in_game"] = new JsonArray()
                    });
                default:
                    throw new Exception("Unexpected map command: " + command);
            }
        });
        return f;
    }

    private static JsonObject SkippableProblem() => new()
    {
        ["code"] = "object_type",
        ["message"] = "tripod_1: the game can't place 'tripod' on c1 yet.",
        ["field"] = "assets",
        ["asset_id"] = "tripod_1",
        ["skippable"] = true
    };

    private static CampaignMap InstalledRidge(Fixture f) =>
        PackWithOneMission(f.PackId, f.PackVersion, PackJsonFingerprint(f.PackId, f.PackVersion));

    // Same id, version and fingerprint as the built pack, but a damaged payload.
    private static CampaignMap BrokenRidge(Fixture f)
    {
        var missions = new List<CampaignMapMission>();
        var map = new CampaignMap(f.PackId, "Ridge", f.PackVersion,
            PackJsonFingerprint(f.PackId, f.PackVersion), false, "missing payload file",
            missions.AsReadOnly());
        missions.Add(new CampaignMapMission(map, f.PackId, 1));
        return map;
    }

    // Overwrites the map project's project.json with duplicate asset ids, so opening it
    // renames them in memory and marks the project dirty.
    private static void MakeDirtyMap(Fixture f)
    {
        var document = MapProject.NewDocument(f.PackId, "Ridge", "c1");
        document["assets"] = new JsonArray(
            new JsonObject { ["asset_id"] = "prop_1", ["asset_type"] = "prop" },
            new JsonObject { ["asset_id"] = "prop_1", ["asset_type"] = "prop" });
        File.WriteAllText(Path.Combine(f.MapFolder, "project.json"), document.ToJsonString());
    }

    private static CampaignMap PackWithOneMission(string id, string version, string fingerprint)
    {
        var missions = new List<CampaignMapMission>();
        var map = new CampaignMap(id, id, version, fingerprint, true, null, missions.AsReadOnly());
        missions.Add(new CampaignMapMission(map, id, 1));
        return map;
    }

    private static CampaignMap TwoMissionRidge(Fixture f)
    {
        var missions = new List<CampaignMapMission>();
        var map = new CampaignMap(f.PackId, "Ridge", f.PackVersion,
            PackJsonFingerprint(f.PackId, f.PackVersion), true, null, missions.AsReadOnly());
        missions.Add(new CampaignMapMission(map, f.PackId, 1));
        missions.Add(new CampaignMapMission(map, f.PackId, 2));
        return map;
    }

    private static CampaignMapLibrary Library(params CampaignMap[] packs) =>
        new(false, false, true, packs);

    // ----- pack archives and helpers -----

    private static string PackJson(string id, string version) =>
        "{\"schema_version\":3,\"game_id\":\"mw3\",\"id\":\"" + id + "\",\"name\":\"" + id
        + "\",\"version\":\"" + version
        + "\",\"author\":\"Tester\",\"description\":\"\",\"gameplay\":{\"root\":\"mod\"}}";

    private static string PackJsonFingerprint(string id, string version) =>
        Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(PackJson(id, version))))
            .ToLowerInvariant();

    private static string WritePackZip(string path, string id, string version)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        using var stream = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None);
        using var zip = new ZipArchive(stream, ZipArchiveMode.Create);
        var entry = zip.CreateEntry("pack.json");
        using var writer = new StreamWriter(entry.Open());
        writer.Write(PackJson(id, version));
        return path;
    }

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static string MakeFolder(string parent, string name) =>
        Directory.CreateDirectory(Path.Combine(parent, name)).FullName;

    private static string MakeFile(string folder, string name)
    {
        Directory.CreateDirectory(folder);
        var file = Path.Combine(folder, name);
        File.WriteAllText(file, name);
        return file;
    }

    private static string? ArgValue(IReadOnlyList<string> arguments, string flag)
    {
        for (int index = 0; index < arguments.Count - 1; index++)
        {
            if (arguments[index] == flag) return arguments[index + 1];
        }
        return null;
    }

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

    // A stand-in installer for the install-only checks; InstallAction stands in for the
    // transaction's writes, so a cancel there cannot be undone.
    private sealed class FakeInstaller : IStudioPackInstaller
    {
        public Action<List<string>>? RefreshAction;
        public Func<string, IProgress<PackInstallProgress>?, Task<PackManifest>>? InstallAction;

        public void Refresh(List<string> activePacks) => RefreshAction?.Invoke(activePacks);
        public IReadOnlyList<string> ActiveDirectories => Array.Empty<string>();

        public Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress) =>
            InstallAction is null
                ? throw new InvalidOperationException("No install action was set.")
                : InstallAction(archive, progress);
    }

    // The bridge clients only need the Python file to exist; these checks never start it.
    private static ModStudioLayout FakeLayout(string installFolder)
    {
        var python = Path.Combine(installFolder, "python.exe");
        File.WriteAllText(python, "never started");
        return new ModStudioLayout(installFolder, "tools", python, false);
    }
}
