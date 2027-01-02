using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncherTests;

/// <summary>Real Windows child processes exercise discovery, ownership and session completion.</summary>
public static class NativeSessionChecks
{
    private static ProcessStartInfo Command(string executable, string root, int restarts, int finalExit,
        string role, string writeDirectory, string readyFile)
    {
        var start = new ProcessStartInfo(executable) { UseShellExecute = false, CreateNoWindow = true };
        foreach (var argument in new[] { "--native-session-fixture", root, restarts.ToString(), finalExit.ToString(), role })
            start.ArgumentList.Add(argument);
        if (role != "missing-write-dir")
        {
            start.ArgumentList.Add("--write-dir");
            start.ArgumentList.Add(writeDirectory);
        }
        if (role != "modular-follow")
        {
            start.ArgumentList.Add("--ready-file");
            start.ArgumentList.Add(readyFile);
        }
        return start;
    }

    // The same executable starts its replacement before returning 93, just like restart_into.
    // Each process waits for the test to release it; a lost observer cannot accidentally pass
    // because the replacement happened to finish before the assertion.
    public static async Task<int> RunFixture(string[] arguments)
    {
        var root = arguments[1];
        var remaining = int.Parse(arguments[2]);
        var finalExit = int.Parse(arguments[3]);
        var role = arguments[4];
        string Option(string name, string fallback)
        {
            var index = Array.IndexOf(arguments, name);
            return index >= 0 ? arguments[index + 1] : fallback;
        }
        var write = Option("--write-dir", Path.Combine(root, "write profile"));
        var ready = Option("--ready-file", Path.Combine(root, "unique session", "native-ready"));
        Directory.CreateDirectory(Path.Combine(root, "started"));
        File.WriteAllText(Path.Combine(root, "started", Environment.ProcessId.ToString()), role);
        Console.WriteLine("Native session fixture PID " + Environment.ProcessId);
        await WaitUntil(() => File.Exists(Path.Combine(root, "release-" + Environment.ProcessId)),
            "Fixture was not released", TimeSpan.FromSeconds(30));
        if (File.Exists(Path.Combine(root, "cleanup"))) return 0;
        if (remaining == 0) return finalExit;

        var executable = Environment.ProcessPath!;
        var nextRole = role == "modular-follow" ? role : "replacement";
        if (role == "wrong-ready") ready += "-other-session";
        if (role == "wrong-write") write += "-other-profile";
        if (role == "wrong-executable") executable = Path.Combine(root, "other-install", Path.GetFileName(executable));
        var start = Command(executable, root, remaining - 1, finalExit, nextRole, write, ready);
        if (role == "missing-ready")
        {
            start.ArgumentList.RemoveAt(start.ArgumentList.Count - 1);
            start.ArgumentList.RemoveAt(start.ArgumentList.Count - 1);
            // Keep the fixture's positional inputs, but make the option fail exact-token matching.
            start.ArgumentList.Add("--other-ready-file");
            start.ArgumentList.Add(ready);
        }
        using var child = Process.Start(start)!;
        await WaitUntil(() => File.Exists(Path.Combine(root, "started", child.Id.ToString())),
            "Replacement did not start");
        return NativeGameSession.StartedAgainExitCode;
    }

    private static async Task WaitUntil(Func<bool> condition, string failure, TimeSpan? timeout = null)
    {
        var clock = Stopwatch.StartNew();
        while (!condition())
        {
            if (clock.Elapsed > (timeout ?? TimeSpan.FromSeconds(15))) throw new Exception(failure);
            await Task.Delay(25);
        }
    }

    public static async Task Run(string only = null)
    {
        var cases = new[]
        {
            (Name: "clean", Restarts: 0, FinalExit: 0, Expected: 0, Followed: 0, Missing: false),
            (Name: "failure", Restarts: 0, FinalExit: 7, Expected: 7, Followed: 0, Missing: false),
            (Name: "exit-93", Restarts: 0, FinalExit: 93, Expected: 0, Followed: 0, Missing: true),
            (Name: "follow", Restarts: 1, FinalExit: 0, Expected: 0, Followed: 1, Missing: false),
            (Name: "modular-follow", Restarts: 1, FinalExit: 0, Expected: 0, Followed: 1, Missing: false),
            (Name: "missing-write-dir", Restarts: 0, FinalExit: 93, Expected: 0, Followed: 0, Missing: true),
            (Name: "executable-identity", Restarts: 1, FinalExit: 0, Expected: 0, Followed: 1, Missing: false),
            (Name: "runner-gate", Restarts: 3, FinalExit: 0, Expected: 0, Followed: 3, Missing: false),
            (Name: "final-failure", Restarts: 1, FinalExit: 7, Expected: 7, Followed: 1, Missing: false),
            (Name: "inherited-output", Restarts: 1, FinalExit: 7, Expected: 7, Followed: 1, Missing: false),
            (Name: "chain", Restarts: 3, FinalExit: 0, Expected: 0, Followed: 3, Missing: false),
            (Name: "readiness", Restarts: 0, FinalExit: 0, Expected: 0, Followed: 0, Missing: false),
            (Name: "readiness-cancel", Restarts: 0, FinalExit: 0, Expected: 0, Followed: 0, Missing: false),
            (Name: "readiness-disposed", Restarts: 0, FinalExit: 0, Expected: 0, Followed: 0, Missing: false),
            (Name: "wrong-ready", Restarts: 1, FinalExit: 0, Expected: 0, Followed: 0, Missing: true),
            (Name: "wrong-write", Restarts: 1, FinalExit: 0, Expected: 0, Followed: 0, Missing: true),
            (Name: "wrong-executable", Restarts: 1, FinalExit: 0, Expected: 0, Followed: 0, Missing: true),
            (Name: "missing-ready", Restarts: 1, FinalExit: 0, Expected: 0, Followed: 0, Missing: true),
            (Name: "wrong-parent", Restarts: 0, FinalExit: 93, Expected: 0, Followed: 0, Missing: true)
        };
        if (only != null && !cases.Any(row => row.Name == only))
            throw new ArgumentException("Unknown native session case: " + only);
        foreach (var row in cases.Where(row => only == null || row.Name == only))
        {
            var root = Path.Combine(Path.GetTempPath(), "MW3-native-session-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            Directory.CreateDirectory(Path.Combine(root, "started"));
            var write = Path.Combine(root, "write profile");
            var ready = Path.Combine(root, "unique session", "native-ready");
            if (row.Name == "readiness")
            {
                Directory.CreateDirectory(Path.GetDirectoryName(ready)!);
                foreach (var path in new[] { ready, ready + ".menu", ready + ".status" })
                {
                    File.WriteAllText(path, "old process status");
                    File.SetLastWriteTimeUtc(path, DateTime.UtcNow.AddMinutes(-1));
                }
            }
            if (row.Name == "wrong-executable")
            {
                var other = Directory.CreateDirectory(Path.Combine(root, "other-install")).FullName;
                foreach (var file in Directory.GetFiles(AppContext.BaseDirectory))
                    File.Copy(file, Path.Combine(other, Path.GetFileName(file)));
            }
            var logs = new ConcurrentQueue<string>();
            var followed = new ConcurrentQueue<int>();
            var missing = false;
            var command = Command(Environment.ProcessPath!, root, row.Restarts, row.FinalExit, row.Name, write, ready);
            if (row.Name == "inherited-output")
            {
                command.RedirectStandardOutput = true;
                command.RedirectStandardError = true;
            }
            using var initial = Process.Start(command)!;
            if (row.Name == "inherited-output")
            {
                initial.OutputDataReceived += (_, line) => { if (line.Data != null) logs.Enqueue(line.Data); };
                initial.ErrorDataReceived += (_, line) => { if (line.Data != null) logs.Enqueue(line.Data); };
                initial.BeginOutputReadLine();
                initial.BeginErrorReadLine();
            }
            Process sibling = null;
            Task<int> completion = null;
            NativeGameRunner runner = null;
            try
            {
                await WaitUntil(() => File.Exists(Path.Combine(root, "started", initial.Id.ToString())), "Initial process did not start");
                if (row.Name == "wrong-parent")
                {
                    // Same executable, profile and marker, but started by this test, not the game.
                    sibling = Process.Start(Command(Environment.ProcessPath!, root, 0, 0, "sibling", write, ready));
                    await WaitUntil(() => File.Exists(Path.Combine(root, "started", sibling.Id.ToString())), "Sibling did not start");
                }
                if (row.Name == "executable-identity")
                    // Simulate a lexical launch alias: identity must come from the live handle.
                    initial.StartInfo.FileName = Path.Combine(root, "launch-alias.exe");
                if (row.Name == "runner-gate")
                {
                    runner = new NativeGameRunner(root, root);
                    var gate = GameUpdateGate.Acquire(root);
                    void Log(string line)
                    {
                        logs.Enqueue(line);
                        const string prefix = "Following restarted MW3-RE PID ";
                        if (line.StartsWith(prefix)) followed.Enqueue(int.Parse(line[prefix.Length..].TrimEnd('.')));
                    }
                    // Exercise the production session owner with real processes, without the
                    // unrelated game-install/planner prerequisites of Launch.
                    typeof(NativeGameRunner).GetMethod("ObserveSession", BindingFlags.Instance | BindingFlags.NonPublic)!
                        .Invoke(runner, new object[] { initial, ready, (Action<string>)Log, gate, null, root });
                    completion = runner.LastSessionCompletion;
                    Assert(completion != null && !completion.IsCompleted, "runner-gate: initial session was not tracked");
                    AssertGateHeld(root);
                }
                else
                    completion = NativeGameSession.WaitForCompletionAsync(initial, logs.Enqueue,
                        process => followed.Enqueue(process.Id), () => missing = true);
                if (row.Name == "readiness")
                {
                    var frames = 0;
                    var readiness = NativeGameRunner.ObserveReadinessAsync(initial, ready, logs.Enqueue,
                        _ => Interlocked.Increment(ref frames));
                    await Task.Delay(250);
                    Assert(frames == 0 && !readiness.IsCompleted && !logs.Any(line => line.Contains("old process status")),
                        "readiness: stale restart markers claimed progress, first frame or menu");
                    File.WriteAllText(ready, "");
                    await WaitUntil(() => frames == 1, "readiness: fresh first frame was missed");
                    File.WriteAllText(ready + ".menu", "");
                    await readiness.WaitAsync(TimeSpan.FromSeconds(3));
                }
                if (row.Name is "readiness-cancel" or "readiness-disposed")
                {
                    using var cancellation = new CancellationTokenSource();
                    using var observed = Process.GetProcessById(initial.Id);
                    var frames = 0;
                    if (row.Name == "readiness-disposed") observed.Dispose();
                    var readiness = NativeGameRunner.ObserveReadinessAsync(observed, ready, logs.Enqueue,
                        _ => Interlocked.Increment(ref frames), cancellation.Token);
                    cancellation.Cancel();
                    await readiness.WaitAsync(TimeSpan.FromSeconds(2));
                    Directory.CreateDirectory(Path.GetDirectoryName(ready)!);
                    File.WriteAllText(ready, "");
                    File.WriteAllText(ready + ".status", "next process status");
                    File.WriteAllText(ready + ".menu", "");
                    await Task.Delay(200);
                    Assert(frames == 0 && logs.IsEmpty, row.Name + ": observer did not stop quietly before new markers");
                }
                var closeClock = Stopwatch.StartNew();
                File.WriteAllText(Path.Combine(root, "release-" + initial.Id), "");
                for (var index = 0; index < row.Followed; index++)
                {
                    await WaitUntil(() => followed.Count > index || completion.IsCompleted, "Replacement was not followed");
                    Assert(followed.Count > index, row.Name + ": session ended before following replacement");
                    Assert(!completion.IsCompleted, row.Name + ": session completed while the replacement was alive");
                    if (runner != null)
                    {
                        Assert(ReferenceEquals(completion, runner.LastSessionCompletion), "runner-gate: completion task changed");
                        AssertGateHeld(root);
                    }
                    // The observer owns this handle; the test only releases the controlled fixture.
                    File.WriteAllText(Path.Combine(root, "release-" + followed.ToArray()[index]), "");
                }
                await WaitUntil(() => completion.IsCompleted || followed.Count > row.Followed, "Session did not finish");
                Assert(followed.Count == row.Followed, row.Name + ": attached to an unrelated process");
                var exit = await completion.WaitAsync(TimeSpan.FromSeconds(15));
                Assert(exit == row.Expected, row.Name + $": expected exit {row.Expected}, got {exit}");
                Assert(followed.Count == row.Followed, row.Name + ": attached to an unrelated process");
                Assert(missing == row.Missing, row.Name + ": incorrect missing-replacement outcome");
                if (row.Name == "missing-write-dir")
                {
                    Assert(closeClock.Elapsed < TimeSpan.FromSeconds(2), "missing-write-dir: discovery waited instead of skipping");
                    Assert(logs.Any(line => line.Contains("no --write-dir")) && !logs.Any(line => line.Contains("within 5 seconds")),
                        "missing-write-dir: misleading discovery log");
                }
                if (runner != null)
                {
                    using var releasedGate = GameUpdateGate.Acquire(root);
                    Assert(!runner.LastRestartReplacementMissing, "runner-gate: followed replacement reported missing");
                    Assert(!logs.Any(line => line.Contains("Native readiness observation ended")), "runner-gate: noisy observer teardown");
                }
                if (row.Missing)
                    Assert(logs.Any(line => line.Contains("closing the session normally")), row.Name + ": missing quiet-close log");
                if (row.Name.StartsWith("wrong-") || row.Name == "missing-ready")
                {
                    Assert(Directory.GetFiles(Path.Combine(root, "started")).Length == 2,
                        row.Name + ": unrelated fixture was not actually running");
                }
                Console.WriteLine("PASS native session: " + row.Name);
            }
            finally
            {
                // Only our fixtures see these files. Release all of them even after a failed
                // assertion; never enumerate or terminate other mw3.exe processes.
                File.WriteAllText(Path.Combine(root, "cleanup"), "");
                foreach (var file in Directory.GetFiles(Path.Combine(root, "started")))
                    File.WriteAllText(Path.Combine(root, "release-" + Path.GetFileName(file)), "");
                if (completion != null) try { await completion.WaitAsync(TimeSpan.FromSeconds(15)); } catch { }
                await initial.WaitForExitAsync();
                if (sibling != null) { await sibling.WaitForExitAsync(); sibling.Dispose(); }
                foreach (var file in Directory.GetFiles(Path.Combine(root, "started")))
                {
                    try
                    {
                        using var fixture = Process.GetProcessById(int.Parse(Path.GetFileName(file)));
                        await fixture.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(5));
                    }
                    catch (ArgumentException) { } // Already closed.
                }
                Directory.Delete(root, true);
            }
        }
    }

    // PLAY's guard (NativeGameSession.RunningGames): a game on a save folder under the profiles folder is
    // found while it runs, whoever started it; a content report and a game on another folder are not; and
    // neither is found once it has ended.
    public static async Task RunRunningGames()
    {
        var root = Path.Combine(Path.GetTempPath(), "MW3-running-games-" + Guid.NewGuid().ToString("N"));
        // root stands for the launcher's data folder, so NativeGameRunner.Launch sees the same profiles.
        var profiles = NativeGameRunner.ProfilesRoot(root);
        Directory.CreateDirectory(Path.Combine(root, "started"));
        var game = Command(Environment.ProcessPath!, root, 0, 0, "running-game",
            Path.Combine(profiles, "native-preview"), Path.Combine(root, "session", "native-ready"));
        // Nine arguments, as the fixture entry accepts: the ready file's pair swapped for the report's flag.
        var report = Command(Environment.ProcessPath!, root, 0, 0, "running-report",
            Path.Combine(profiles, "native-preview"), Path.Combine(root, "session", "native-ready"));
        report.ArgumentList.RemoveAt(report.ArgumentList.Count - 1);
        report.ArgumentList.RemoveAt(report.ArgumentList.Count - 1);
        report.ArgumentList.Add("--content-report");
        report.ArgumentList.Add("json");
        using var gameProcess = Process.Start(game)!;
        using var reportProcess = Process.Start(report)!;
        try
        {
            await WaitUntil(() => File.Exists(Path.Combine(root, "started", gameProcess.Id.ToString())) &&
                File.Exists(Path.Combine(root, "started", reportProcess.Id.ToString())), "Running-game fixtures did not start");
            var running = NativeGameSession.RunningGames(profiles);
            Assert(running.Contains(gameProcess.Id), "running games: the game under the profiles folder was not found");
            Assert(!running.Contains(reportProcess.Id), "running games: a content report was taken for a game");
            Assert(!NativeGameSession.RunningGames(Path.Combine(root, "other")).Contains(gameProcess.Id),
                "running games: a game on another folder was found");
            Assert(NativeGameSession.AnyIsGame([gameProcess]), "open game: the running game doesn't count");
            await CheckReadingOnly();
            // Every launch is refused while it runs, before anything of the launch is made.
            var refused = false;
            try { new NativeGameRunner(AppContext.BaseDirectory, root).Launch(new LauncherSettings(), Array.Empty<string>()); }
            catch (InvalidOperationException error) { refused = error.Message.Contains("still running"); }
            Assert(refused, "running games: Launch did not refuse while a game was running");
            Assert(!Directory.Exists(Path.Combine(root, "sessions")), "running games: a refused launch made a session folder");
        }
        finally
        {
            foreach (var process in new[] { gameProcess, reportProcess })
                File.WriteAllText(Path.Combine(root, "release-" + process.Id), "");
            await gameProcess.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(15));
            await reportProcess.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(15));
        }
        try
        {
            Assert(!NativeGameSession.RunningGames(profiles).Contains(gameProcess.Id), "running games: an ended game was still found");
        }
        finally { Directory.Delete(root, true); }
    }

    // The Mod Studio runs the game program to read a mech. That must not count as an open game.
    private static async Task CheckReadingOnly()
    {
        // cmd keeps its command line and waits for its input, so it stands for the game program here.
        // Its copy has a name of its own: a real game open beside the tests must not change the answer.
        var folder = Directory.CreateTempSubdirectory("MW3-open-game-").FullName;
        var program = Path.Combine(folder, "open-game-" + Guid.NewGuid().ToString("N") + ".exe");
        File.Copy(Path.Combine(Environment.SystemDirectory, "cmd.exe"), program);
        try
        {
            await CheckCounted(program, false, "--export-mech-donor", "folder");
            await CheckCounted(program, false, "--inventory-mech-source", "folder");
            await CheckCounted(program, false, "--check-mech-source", "folder");
            await CheckCounted(program, false, "--check-stock-shares", "folder");
            await CheckCounted(program, false, "--check-mod", "folder");
            await CheckCounted(program, false, "--content-report", "--install");
            await CheckCounted(program, true, "--install", "folder");
            await CheckCounted(program, true, "--mod", "--check-mod");
            await CheckCounted(program, true, "--check-mod", "");
        }
        finally { Directory.Delete(folder, true); }
    }

    private static async Task CheckCounted(string program, bool isGame, params string[] arguments)
    {
        var start = new ProcessStartInfo(program)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true
        };
        foreach (var argument in arguments) start.ArgumentList.Add(argument);
        using var process = Process.Start(start)!;
        var shown = string.Join(" ", arguments);
        try
        {
            Assert(NativeGameSession.AnyIsGame([process]) == isGame, "open game: wrong answer for " + shown);
            // What pack changes ask before they start.
            Assert(PackEntryTicks.AnyGameRunning([Path.GetFileNameWithoutExtension(program)]) == isGame,
                "pack change: wrong answer for " + shown);
        }
        finally
        {
            process.StandardInput.Close();
            await process.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(15));
        }
        Assert(!NativeGameSession.AnyIsGame([process]), "open game: an ended process still counts: " + shown);
    }

    private static void AssertGateHeld(string root)
    {
        try { using var unexpected = GameUpdateGate.Acquire(root); }
        catch (InvalidOperationException) { return; }
        throw new Exception("runner-gate: update gate released while the session was alive");
    }

    private static void Assert(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }
}
