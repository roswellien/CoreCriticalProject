using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

internal static class DonorExportChecks
{
    public static async Task<int> ExportEvidenceAsync(string[] arguments)
    {
        if (arguments.Length != 5) throw new ArgumentException("Expected project, runtime, stock and Python paths.");
        var inputs = new LauncherInputs(new LauncherSettings(), Path.GetFullPath(arguments[3]), Path.GetFullPath(arguments[2]));
        var project = MechProject.Open(Path.GetFullPath(arguments[1]));
        string repository = FindRepository();
        var client = new ContentToolClient(arguments[4]);
        var bridge = new BridgeClient(Path.Combine(repository, "games", "mw3", "mod-tools", "studio_bridge.py"),
            (command, timeout, cancellation) => client.RunAsync(command, cancellation, timeout, DonorImportFeature.ChildEnvironment), () => inputs);
        var conversions = new ConversionRuns(project, bridge, new ModStudioSettings(Path.Combine(project.Folder, "..", "evidence-machine-settings.json")));
        var exports = new PackExports(new ExportSource(project, conversions), bridge, null!, project.Folder,
            () => inputs, new Acknowledgement(true));
        var result = await exports.ExportAsync();
        Console.WriteLine(new JsonObject { ["ok"] = true, ["archive"] = result.Archive,
            ["sha256"] = result.Sha256, ["development"] = result.LocalModStudioDevelopment }.ToJsonString());
        return 0;
    }

    private sealed class Acknowledgement(bool accepted, Action? after = null) : IDonorExportAcknowledgement
    {
        public Task<bool> AcknowledgeAsync(DonorExportPreparation preparation, CancellationToken cancellation)
        {
            after?.Invoke();
            return Task.FromResult(accepted);
        }
    }

    public static async Task<int> RunAsync(string root)
    {
        if (!DonorImportFeature.Enabled) throw new InvalidOperationException("Run with the donor test opt-in.");
        int passed = 0, failed = 0;
        foreach (var test in new[] { "complete", "missing-rights", "cancel-rights", "changed-input", "changed-role", "changed-output", "duplicate", "payload-report", "runtime-capability", "staging-failures", "locked-input", "pinned-swap" })
        {
            try
            {
                await RunCaseAsync(root, test);
                passed++;
                Console.WriteLine("PASS donor export " + test);
            }
            catch (Exception error)
            {
                failed++;
                Console.WriteLine("FAIL donor export " + test + ": " + error);
            }
        }
        Console.WriteLine($"Donor export: {passed} passed, {failed} failed, 0 skipped.");
        return failed == 0 ? 0 : 1;
    }

    private static async Task RunCaseAsync(string root, string test)
    {
        string repository = FindRepository();
        string testRoot = Path.Combine(root, test);
        string folder = Path.Combine(testRoot, "project");
        var start = new ProcessStartInfo("python") { UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true, WorkingDirectory = repository };
        foreach (var argument in new[] { "-B", Path.Combine(repository, "games", "mw3", "mod-tools", "tests", "authored_donor_export.py"), folder })
            start.ArgumentList.Add(argument);
        using (var process = Process.Start(start)!)
        {
            var stdout = process.StandardOutput.ReadToEndAsync();
            var stderr = process.StandardError.ReadToEndAsync();
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(60));
            try { await process.WaitForExitAsync(timeout.Token); }
            catch { process.Kill(entireProcessTree: true); await process.WaitForExitAsync(); throw; }
            if (process.ExitCode != 0) throw new Exception(await stdout + await stderr);
        }
        var project = MechProject.Open(folder);
        var inputs = new LauncherInputs(new LauncherSettings(), Path.Combine(testRoot, "install"), Path.Combine(testRoot, "mw3.exe"));
        var order = new List<string>();
        string bridgePath = Path.Combine(repository, "games", "mw3", "mod-tools", "studio_bridge.py");
        var bridge = new BridgeClient(bridgePath, (arguments, _, _) =>
        {
            string operation = arguments[3];
            order.Add(operation);
            string Value(string flag) => arguments[Array.IndexOf(arguments.ToArray(), flag) + 1];
            if (operation == "prepare-export")
            {
                if (test == "runtime-capability")
                    return Task.FromResult(new JsonObject { ["ok"] = false, ["context"] = "prepare-export",
                        ["message"] = "Runtime is missing the inventory-mech-source capability. Select a supporting runtime." });
                var request = DonorExportPreparation.Read(Value("--request"));
                string output = request["output"]!.GetValue<string>();
                CopyTree(Path.Combine(folder, "build", "prepare-001"), output);
                string reportPath = Path.Combine(output, "prepare-export-report.json");
                var report = DonorExportPreparation.Read(reportPath);
                report["run"] = Path.GetFileName(output);
                if (test is "changed-role" or "duplicate")
                {
                    var outputs = report["outputs"]!.AsObject();
                    var first = outputs.First();
                    if (test == "changed-role") first.Value!["role"] = "unchecked";
                    else outputs["duplicate"] = first.Value!.DeepClone();
                }
                File.WriteAllText(reportPath, report.ToJsonString());
                if (test == "changed-output") File.AppendAllText(Path.Combine(output, "source", "payload", "LICENSE.txt"), "changed");
                if (test == "payload-report") File.WriteAllText(Path.Combine(output, "source", "payload", "cockpit-report.json"), "{}");
                return Task.FromResult(new JsonObject { ["ok"] = true,
                    ["prepared_source"] = Path.Combine(output, "source"), ["report"] = reportPath,
                    ["inventory"] = Path.Combine(output, "stock-inventory.json"),
                    ["provenance"] = Path.Combine(output, "source", "donor-provenance.json") });
            }
            if (operation == "build-pack")
            {
                string source = Value("--source"), output = Value("--output");
                Require(File.Exists(Path.Combine(source, "donor-provenance.json")), "Staging dropped provenance.");
                Require(arguments.Contains("--local-mod-studio"), "Development build context missing.");
                Directory.CreateDirectory(output);
                string archive = Path.Combine(output, "authored.mw3pack");
                ZipFile.CreateFromDirectory(Path.Combine(source, "payload"), archive);
                return Task.FromResult(new JsonObject { ["ok"] = true, ["archive"] = archive });
            }
            Require(operation == "check-pack" && arguments.Contains("--local-mod-studio"), "Unexpected bridge check.");
            return Task.FromResult(new JsonObject { ["ok"] = true, ["pack"] = Value("--pack"), ["message"] = "authored check" });
        }, () => inputs);
        var conversions = new ConversionRuns(project, bridge, new ModStudioSettings(Path.Combine(testRoot, "machine-settings.json")));
        if (test is "staging-failures" or "locked-input" or "pinned-swap")
        {
            var prepared = await DonorExportPreparation.PrepareAsync(project, conversions, bridge, inputs, CancellationToken.None);
            var before = ExportSource.Inventory(prepared.SourceDirectory);
            if (test == "staging-failures")
            {
                int writes = before.Count(item => !item.Value.IsDirectory);
                for (int boundary = 1; boundary <= writes; boundary++)
                {
                    int stopped = boundary, observed = 0;
                    var hooks = new ProjectFileAccess.FileAccessHooks { AfterTempWriteBeforePublish = (_, _) =>
                    {
                        if (++observed == stopped) throw new IOException("Injected staging write failure.");
                    }};
                    bool refused = false;
                    try { ExportSource.StagePreparedDevelopment(prepared.Development, inputs, hooks: hooks); }
                    catch (IOException) { refused = true; }
                    Require(refused && observed == stopped, "Staging did not stop at write " + stopped);
                    ExportSource.RequireSameInventory(before, ExportSource.Inventory(prepared.SourceDirectory), "Staging failure changed preparation.");
                }
                using var cancellation = new CancellationTokenSource();
                cancellation.Cancel();
                bool cancelled = false;
                try { ExportSource.StagePreparedDevelopment(prepared.Development, inputs, cancellation.Token); }
                catch (OperationCanceledException) { cancelled = true; }
                Require(cancelled, "Staging ignored cancellation.");
                Console.WriteLine("PASS donor staging boundaries: " + writes + " writes and cancellation");
            }
            else if (test == "locked-input")
            {
                string locked = Path.Combine(prepared.SourceDirectory, "payload", "LICENSE.txt");
                using var guard = new FileStream(locked, FileMode.Open, FileAccess.ReadWrite, FileShare.None);
                bool refused = false;
                try { ExportSource.StagePreparedDevelopment(prepared.Development, inputs); }
                catch (IOException) { refused = true; }
                Require(refused, "Staging accepted an exclusively locked input.");
            }
            else
            {
                bool blocked = false;
                var hooks = new ProjectFileAccess.FileAccessHooks { AfterTempWriteBeforePublish = (destination, _) =>
                {
                    string parent = Path.GetDirectoryName(destination)!;
                    try { Directory.Move(parent, parent + "-replaced"); }
                    catch (IOException) { blocked = true; }
                    catch (UnauthorizedAccessException) { blocked = true; }
                    if (!blocked) throw new Exception("A pinned staging directory could be replaced before a junction swap.");
                    throw new IOException("Stopped after the denied directory swap.");
                }};
                try { ExportSource.StagePreparedDevelopment(prepared.Development, inputs, hooks: hooks); }
                catch (IOException) { }
                Require(blocked, "The directory replacement probe did not reach the pinned copy.");
            }
            Require(!Directory.GetFiles(folder, "*.mw3pack", SearchOption.AllDirectories).Any(), "A staging-only check created an archive.");
            return;
        }
        IDonorExportAcknowledgement? acknowledgement = test == "missing-rights" ? null :
            new Acknowledgement(test != "cancel-rights", () =>
            {
                order.Add("acknowledge");
                if (test == "changed-input") File.AppendAllText(Path.Combine(folder, "loadout.json"), " ");
            });
        var exports = new PackExports(new ExportSource(project, conversions), bridge, null!, testRoot,
            () => inputs, acknowledgement);
        Exception? refusal = null;
        ExportRun? result = null;
        try { result = await exports.ExportAsync(); }
        catch (Exception error) when (error is InvalidDataException or IOException or OperationCanceledException or BridgeException) { refusal = error; }
        if (test == "complete")
        {
            Require(refusal is null && result is not null, "Complete export refused: " + refusal);
            Require(order.SequenceEqual(new[] { "prepare-export", "acknowledge", "build-pack", "check-pack" }), "Preparation/build/check order changed.");
            Require(!Directory.Exists(Path.Combine(folder, "source")), "Export created authored source/.");
            using var archive = ZipFile.OpenRead(result!.Archive);
            Require(archive.Entries.All(entry => !entry.FullName.Contains("provenance") && !entry.FullName.EndsWith("-report.json")), "Build metadata entered archive.");
            Require(result.LocalModStudioDevelopment && result.RequireDevelopment(inputs) is not null, "Checked archive evidence missing.");
        }
        else
        {
            Require(refusal is not null && exports.CheckedExport is null, "Invalid donor export was accepted.");
            Require(!order.Contains("build-pack") && !Directory.GetFiles(folder, "*.mw3pack", SearchOption.AllDirectories).Any(), "Refusal created an archive.");
            if (test == "missing-rights") Require(refusal!.Message.Contains("rights acknowledgement"), "Missing rights component was not identified.");
        }
    }

    private static void CopyTree(string source, string destination)
    {
        Directory.CreateDirectory(destination);
        foreach (string path in Directory.GetDirectories(source, "*", SearchOption.AllDirectories))
            Directory.CreateDirectory(Path.Combine(destination, Path.GetRelativePath(source, path)));
        foreach (string path in Directory.GetFiles(source, "*", SearchOption.AllDirectories))
            File.Copy(path, Path.Combine(destination, Path.GetRelativePath(source, path)));
    }
    private static void Require(bool condition, string message) { if (!condition) throw new Exception(message); }
    private static string FindRepository()
    {
        for (var folder = new DirectoryInfo(AppContext.BaseDirectory); folder is not null; folder = folder.Parent)
            if (File.Exists(Path.Combine(folder.FullName, "games", "mw3", "mod-tools", "studio_bridge.py"))) return folder.FullName;
        throw new DirectoryNotFoundException("Run donor checks from this checkout's built executable.");
    }
}
