using System.IO;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

internal static class DonorFeatureChecks
{
    public static int EnvironmentProbe(string[] arguments)
    {
        string actual = Environment.GetEnvironmentVariable(DonorImportFeature.EnvironmentVariable) ?? "unset";
        string geometry = arguments[Array.IndexOf(arguments, "--geometry-out") + 1];
        Console.WriteLine(new JsonObject { ["ok"] = true, ["lod"] = 0,
            ["geometry"] = geometry, ["objects"] = new JsonArray(new JsonObject {
                ["name"] = actual, ["material"] = "probe", ["triangles"] = 0 }) }.ToJsonString());
        return 0;
    }

    public static async Task<int> ProbeAsync()
    {
        bool enabled = DonorImportFeature.Enabled;
        string expected = enabled ? "1" : "0";
        // Resolution is process-local and stable even when something later changes its environment.
        Environment.SetEnvironmentVariable(DonorImportFeature.EnvironmentVariable, enabled ? "0" : "1");
        Require(DonorImportFeature.Enabled == enabled
            && DonorImportFeature.ChildEnvironment[DonorImportFeature.EnvironmentVariable] == expected,
            "Feature resolution changed after process initialization.");
        var executable = Environment.ProcessPath ?? throw new Exception("Missing check executable.");
        var processLayout = new ModStudioLayout(Path.GetTempPath(), Path.GetTempPath(), executable, IsInstalled: false);
        var inspection = await new BridgeClient(processLayout).InspectAsync(Path.GetFullPath("unused-project.json"), 0,
            Path.GetFullPath("unused-geometry.json"), enabled ? "__donor_env_1__" : "__donor_env_0__");
        Require(inspection.Objects.Single().Name == expected,
            "Production BridgeClient did not override the inherited flag.");
        string projectRoot = Path.Combine(Path.GetTempPath(), "DonorChoice-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(projectRoot);
        try
        {
            var layout = new ModStudioLayout(Path.Combine(projectRoot, "app"),
                Path.Combine(projectRoot, "tools"), "python.exe", IsInstalled: false);
            var options = new NewProjectOptions(ProjectKind.Mech, "donormech", NewProjectChoice.ImportDonor);
            string folder = Path.Combine(projectRoot, "pending");
            if (enabled) Require(options.Create(folder, layout).IsPending,
                "Enabled Import donor did not create a pending project.");
            else
            {
                Expect<InvalidOperationException>(() => options.Create(folder, layout));
                Require(!Directory.Exists(folder), "Disabled Import donor wrote project files.");
            }
        }
        finally { Directory.Delete(projectRoot, recursive: true); }
        var calls = new List<IReadOnlyList<string>>();
        int resolutions = 0;
        string request = Path.GetFullPath("machine request.json");
        string runtime = Path.GetFullPath("machine runtime.exe");
        string stock = Path.GetFullPath("machine stock");
        var bridge = new BridgeClient("bridge.py", (arguments, _, _) =>
        {
            calls.Add(arguments);
            return Task.FromResult(new JsonObject
            {
                ["ok"] = false, ["context"] = arguments[3], ["message"] = "unavailable"
            });
        }, () =>
        {
            resolutions++;
            return new LauncherInputs(new LauncherSettings(), stock, runtime);
        });
        if (enabled)
        {
            Expect<ArgumentException>(() => bridge.ImportDonorAsync(@"\\server\share\request.json"));
            Expect<IOException>(() => bridge.ImportDonorAsync(@"\\?\C:\request.json"));
            foreach (string invalid in new[] { "relative/blender.exe", @"\\server\share\blender.exe" })
                Expect<ArgumentException>(() => bridge.ImportDonorAsync(request, invalid));
        }
        foreach (var operation in new Func<Task<JsonObject>>[]
        {
            () => bridge.ImportDonorAsync(request), () => bridge.ReadControllerAsync(request),
            () => bridge.SuggestDonorAsync(request), () => bridge.FitDonorAsync(request),
            () => bridge.PrepareExportAsync(request)
        })
        {
            try { await operation(); throw new Exception("Unavailable donor operation returned success."); }
            catch (BridgeException) when (enabled) { }
            catch (InvalidOperationException) when (!enabled) { }
        }
        Require(calls.Count == (enabled ? 5 : 0) && resolutions == (enabled ? 3 : 0),
            "Disabled command reached a child, or machine inputs were resolved for the wrong operation.");
        foreach (var arguments in calls)
        {
            Require(arguments[4] == "--request" && arguments[5] == request,
                "Donor request path was not passed as a CLI argument.");
            bool needsStock = arguments[3]
                is "mw3-read-controller" or "donor-suggest" or "prepare-export";
            Require(arguments.Contains("--runtime") == needsStock
                && arguments.Contains("--install") == needsStock && !arguments.Contains("--blender"),
                "Donor machine arguments were missing or Blender was required unnecessarily.");
            if (needsStock)
                Require(arguments[7] == runtime && arguments[9] == stock,
                    "Donor command used a project or launcher install path instead of resolved inputs.");
        }
        Console.WriteLine(new JsonObject { ["ok"] = true, ["enabled"] = enabled,
            ["child_flag"] = expected, ["calls"] = calls.Count }.ToJsonString());
        return 0;
    }

    public static async Task ProcessesAsync()
    {
        Require(!DonorImportFeature.DefaultEnabled, "P01 must remain compiled off.");
        bool resolved = DonorImportFeature.Enabled;
        var executable = Environment.ProcessPath ?? throw new Exception("Missing check executable.");
        var client = new ContentToolClient(executable);
        string? inherited = Environment.GetEnvironmentVariable(DonorImportFeature.EnvironmentVariable);
        foreach (var value in new string?[] { null, "0", "1", "true" })
        {
            var result = await client.RunAsync(["--donor-contract-probe"], timeout: TimeSpan.FromSeconds(15),
                environment: new Dictionary<string, string?> { [DonorImportFeature.EnvironmentVariable] = value });
            Require(result["enabled"]!.GetValue<bool>() == (value == "1")
                && result["child_flag"]!.GetValue<string>() == (value == "1" ? "1" : "0"),
                "Child process did not receive its explicit environment override.");
            Require(Environment.GetEnvironmentVariable(DonorImportFeature.EnvironmentVariable) == inherited,
                "Child environment override changed the parent process.");
        }
        // ContentToolClient starts children in the executable folder, which CI places outside the
        // checkout (--artifacts-path). Pass the checkout so the probe discovers the same Mod Tools.
        await client.RunAsync(["--donor-window-probe", Directory.GetCurrentDirectory()], timeout: TimeSpan.FromSeconds(30),
            environment: new Dictionary<string, string?> { [DonorImportFeature.EnvironmentVariable] = "1" });
        try
        {
            Environment.SetEnvironmentVariable(DonorImportFeature.EnvironmentVariable, resolved ? "0" : "1");
            string root = Path.GetTempPath();
            var layout = new ModStudioLayout(root, root, executable, IsInstalled: false);
            var inspection = await new BridgeClient(layout).InspectAsync(Path.Combine(root, "unused-project.json"), 0,
                Path.Combine(root, "unused-geometry.json"), resolved ? "__donor_env_1__" : "__donor_env_0__");
            Require(inspection.Objects.Single().Name == (resolved ? "1" : "0"),
                "Production BridgeClient did not override the inherited flag.");
        }
        finally { Environment.SetEnvironmentVariable(DonorImportFeature.EnvironmentVariable, inherited); }
    }

    public static async Task<int> WindowProbeAsync(string checkout)
    {
        Directory.SetCurrentDirectory(checkout);
        string root = Path.Combine(Path.GetTempPath(), "DonorWindow-" + Guid.NewGuid().ToString("N"));
        var application = await WpfTestApplication.StartAsync();
        try
        {
            await application.RunAsync("Enabled donor UI", _ => WindowAsync(root), TimeSpan.FromSeconds(25));
            Console.WriteLine("{\"ok\":true}");
            return 0;
        }
        catch (Exception error)
        {
            // The parent reads exactly one JSON object from stdout. Without this, a failure here
            // leaves stdout empty and the parent reports a JSON parse error instead of the cause.
            var diagnostic = new JsonObject { ["code"] = "window_probe_failed", ["message"] = error.ToString() };
            Console.WriteLine(new JsonObject { ["ok"] = false, ["diagnostics"] = new JsonArray(diagnostic) }
                .ToJsonString());
            return 1;
        }
        finally { application.Shutdown(); if (Directory.Exists(root)) Directory.Delete(root, recursive: true); }
    }

    public static async Task WindowAsync(string root)
    {
        var dialog = new NewProjectWindow();
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        try
        {
            Require(dialog.ChoicePicker.SelectedItem == dialog.EmptyChoice,
                "The example is still the default New project choice.");
            Require(dialog.ImportDonorChoice.IsEnabled == DonorImportFeature.Enabled
                && dialog.ImportDonorChoice.Visibility == (DonorImportFeature.Enabled
                    ? Visibility.Visible : Visibility.Collapsed), "Import donor visibility does not follow the guard.");
            var layout = ModStudioLayout.Discover(Directory.GetCurrentDirectory(), () => Environment.ProcessPath);
            var empty = new NewProjectOptions(ProjectKind.Mech, "emptymech", NewProjectChoice.Empty)
                .Create(Path.Combine(root, "empty-choice"), layout);
            Require(empty.IsPending, "Empty choice did not create a pending mech.");
            var example = new NewProjectOptions(ProjectKind.Mech, "examplemech", NewProjectChoice.HatamotoExample)
                .Create(Path.Combine(root, "example-choice"), layout);
            Require(!example.IsPending && example.Project["model"]!.GetValue<string>() == "examplemech",
                "Named example did not create an active project with the chosen model.");
            var importOptions = new NewProjectOptions(ProjectKind.Mech, "donormech", NewProjectChoice.ImportDonor);
            string importFolder = Path.Combine(root, "import-choice");
            if (DonorImportFeature.Enabled) Require(importOptions.Create(importFolder, layout).IsPending,
                "Import donor did not create pending storage.");
            else
            {
                Expect<InvalidOperationException>(() => importOptions.Create(importFolder, layout));
                Require(!Directory.Exists(importFolder), "Blocked Import donor still created files.");
            }
            Expect<NotSupportedException>(() =>
                new NewProjectOptions(ProjectKind.Map, "map", NewProjectChoice.Empty).Create(importFolder, layout));

            var editor = window.MechEditor;
            editor.Layout = layout;
            int bridgeCalls = 0;
            editor.CreateBridge = _ => { bridgeCalls++; throw new Exception("Pending project constructed a bridge."); };
            await editor.UseProjectAsync(empty);
            Require(!editor.ConvertButton.IsEnabled && !editor.ExportButton.IsEnabled
                && !editor.InstallButton.IsEnabled && !editor.ImportButton.IsEnabled,
                "Pending project enabled a converter action.");
            editor.ModelEditor.Text = "savedpending";
            Require(editor.SaveProject() && MechProject.Open(empty.Folder).Fit!["model"]!.GetValue<string>() == "savedpending",
                "Pending UI could not save model settings.");
            void Refused(string operation)
            {
                Require(editor.Status.Text.Contains("Confirm a donor fit before converting, exporting or installing")
                    && bridgeCalls == 0, operation + " did not refuse at the pending guard.");
            }
            editor.Status.Text = "not refused";
            editor.ConvertButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            await System.Windows.Threading.Dispatcher.Yield(System.Windows.Threading.DispatcherPriority.ApplicationIdle);
            Refused("Convert");
            editor.Status.Text = "not refused";
            await editor.ExportCurrentAsync();
            Refused("Export");
            editor.AcceptCheckedExport(new ExportRun("forged", "forged.mw3pack", "forged"));
            editor.Status.Text = "not refused";
            await editor.InstallCurrentAsync();
            Refused("Install");
            editor.Status.Text = "not refused";
            await editor.InspectSourceAsync(Path.Combine(root, "unused.glb"), 0, true);
            Refused("Import LOD");
            var bridge = new BridgeClient("bridge.py", (_, _, _) => throw new Exception("Pending conversion reached bridge."));
            var conversions = new ConversionRuns(empty, bridge, new ModStudioSettings());
            try { await conversions.ConvertAsync(); throw new Exception("Pending conversion was admitted."); }
            catch (InvalidOperationException) { }
            Expect<InvalidOperationException>(() => new ExportSource(empty, conversions).Stage(root));
            Require(editor.CheckedExport is null && !editor.IsBusy
                && !Directory.Exists(Path.Combine(empty.Folder, "build")),
                "Pending command bypassed button admission or wrote build output.");
        }
        finally { dialog.Close(); window.Close(); }
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static void Expect<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { return; }
        throw new Exception($"Expected {typeof(T).Name}.");
    }
}
