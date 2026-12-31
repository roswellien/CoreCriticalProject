using System.IO;
using System.Text.Json.Nodes;
using System.Windows;
using CoreCriticalModStudio;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

/// <summary>
/// Asset-free checks for P03 ordinary-file donor import: default-off guard,
/// Blender 5.2.2 preflight before spawn, immutable donor/import-### runs,
/// preview & report rendering, reopen restoration, and changed-choice invalidation.
/// </summary>
internal static class DonorFileImportChecks
{
    public const string ProbeArgument = "--donor-file-import-probe";

    public static async Task RunAsync(string root)
    {
        // In the default-off parent process, all donor file import paths must stay blocked.
        Require(!DonorImportFeature.DefaultEnabled, "DefaultEnabled must remain false in P03.");
        var disabledProject = MechProject.CreatePending(Path.Combine(root, "disabled-proj"), "disabledmech");
        var settings = new ModStudioSettings(Path.Combine(root, "settings-disabled.json"));
        int bridgeCalls = 0;
        var fakeBridge = new BridgeClient("bridge.py", (_, _, _) =>
        {
            bridgeCalls++;
            throw new Exception("Disabled donor import reached the bridge.");
        });
        try
        {
            await DonorImportFlow.ImportAsync(disabledProject, fakeBridge, settings,
                new DonorImportOptions(Path.Combine(root, "unused.stl")));
            throw new Exception("Disabled donor import was admitted.");
        }
        catch (InvalidOperationException) { }
        Require(bridgeCalls == 0 && !Directory.Exists(Path.Combine(disabledProject.Folder, "donor")),
            "Disabled donor import created files or called the bridge.");

        // Verify explicit CORE_CRITICAL_STUDIO_DONOR_IMPORT=0 stays blocked in an isolated child process.
        var executable = Environment.ProcessPath ?? throw new Exception("Missing check executable.");
        var client = new ContentToolClient(executable);
        var disabledChildResult = await client.RunAsync(
            [ProbeArgument, "guard-off:" + Directory.GetCurrentDirectory()],
            timeout: TimeSpan.FromSeconds(30),
            environment: new Dictionary<string, string?>
            {
                [DonorImportFeature.EnvironmentVariable] = "0"
            });
        Require(disabledChildResult["ok"]?.GetValue<bool>() == true,
            "Explicit CORE_CRITICAL_STUDIO_DONOR_IMPORT=0 probe failed.");

        // Run the full enabled flow in an isolated child process with CORE_CRITICAL_STUDIO_DONOR_IMPORT=1.
        var result = await client.RunAsync(
            [ProbeArgument, Directory.GetCurrentDirectory()],
            timeout: TimeSpan.FromSeconds(90),
            environment: new Dictionary<string, string?>
            {
                [DonorImportFeature.EnvironmentVariable] = "1"
            });
        Require(result["ok"]?.GetValue<bool>() == true, "Enabled donor file import probe failed.");
    }

    public static async Task<int> ProbeAsync(string argument)
    {
        if (argument.StartsWith("guard-off:", StringComparison.Ordinal))
        {
            return await RunGuardOffProbeAsync(argument["guard-off:".Length..]);
        }

        string checkout = argument;
        Directory.SetCurrentDirectory(checkout);
        string root = Path.Combine(Path.GetTempPath(), "DonorFileImport-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var application = await WpfTestApplication.StartAsync();
        try
        {
            await application.RunAsync("Enabled donor file import",
                _ => RunEnabledWpfAsync(root, checkout), TimeSpan.FromSeconds(80));
            Console.WriteLine("{\"ok\":true}");
            return 0;
        }
        catch (Exception error)
        {
            var diagnostic = new JsonObject
            {
                ["code"] = "donor_file_import_probe_failed",
                ["message"] = error.ToString()
            };
            Console.WriteLine(new JsonObject
            {
                ["ok"] = false,
                ["diagnostics"] = new JsonArray(diagnostic)
            }.ToJsonString());
            return 1;
        }
        finally
        {
            application.Shutdown();
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    private static async Task<int> RunGuardOffProbeAsync(string checkout)
    {
        Directory.SetCurrentDirectory(checkout);
        string root = Path.Combine(Path.GetTempPath(), "DonorFileImportOff-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            Require(!DonorImportFeature.Enabled, "Guard-off probe expected DonorImportFeature.Enabled == false.");
            var project = MechProject.CreatePending(Path.Combine(root, "off-proj"), "offmech");
            var settings = new ModStudioSettings(Path.Combine(root, "settings-off.json"));
            int bridgeCalls = 0;
            var fakeBridge = new BridgeClient("bridge.py", (_, _, _) =>
            {
                bridgeCalls++;
                throw new Exception("Guard-off donor import reached bridge.");
            });
            try
            {
                await DonorImportFlow.ImportAsync(project, fakeBridge, settings,
                    new DonorImportOptions(Path.Combine(root, "unused.stl")));
                throw new Exception("Guard-off donor import was admitted.");
            }
            catch (InvalidOperationException) { }
            Require(bridgeCalls == 0 && !Directory.Exists(Path.Combine(project.Folder, "donor")),
                "Guard-off donor import created files or called the bridge.");
            Console.WriteLine("{\"ok\":true}");
            return 0;
        }
        catch (Exception error)
        {
            var diagnostic = new JsonObject
            {
                ["code"] = "donor_file_import_guard_off_failed",
                ["message"] = error.ToString()
            };
            Console.WriteLine(new JsonObject
            {
                ["ok"] = false,
                ["diagnostics"] = new JsonArray(diagnostic)
            }.ToJsonString());
            return 1;
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    private static async Task RunEnabledWpfAsync(string root, string checkout)
    {
        Require(DonorImportFeature.Enabled, "Child probe must run with donor import enabled.");
        // Use normal Discover(checkout) native Python resolver (never Environment.ProcessPath).
        var layout = ModStudioLayout.Discover(checkout);
        Require(!layout.IsInstalled, "Checkout discovery must preserve source-mode behavior.");
        Require(!Path.GetFullPath(layout.PythonExecutable).Equals(
            Path.GetFullPath(Environment.ProcessPath!), StringComparison.OrdinalIgnoreCase),
            "Discovered Python executable must not resolve to ModStudioChecks.exe.");
        var fixtures = Path.Combine(checkout, "tests", "fixtures", "donor-import", "files");
        var settings = new ModStudioSettings(Path.Combine(root, "settings.json"));

        // 1. Preflight Blender check MUST fail BEFORE spawning the bridge for .blend, .fbx and blender_smart_project.
        var preflightProject = MechProject.CreatePending(Path.Combine(root, "preflight"), "preflightmech", layout.InstallRoot);
        int preflightCalls = 0;
        var countingBridge = new BridgeClient("bridge.py", (_, _, _) =>
        {
            preflightCalls++;
            throw new Exception("Bridge should not be called when Blender is missing.");
        });
        foreach (var opt in new[]
        {
            new DonorImportOptions(Path.Combine(root, "model.blend")),
            new DonorImportOptions(Path.Combine(root, "model.fbx")),
            new DonorImportOptions(Path.Combine(fixtures, "plain.stl"), null, "blender_smart_project")
        })
        {
            try
            {
                await DonorImportFlow.ImportAsync(preflightProject, countingBridge, settings, opt);
                throw new Exception($"Missing Blender did not block {opt.SourcePath}.");
            }
            catch (InvalidOperationException error)
            {
                Require(error.Message.Contains("Set Blender"), "Preflight error must point to File > Set Blenderâ€¦");
            }
        }
        Require(preflightCalls == 0, "Missing Blender spawned the bridge.");

        // 2. End-to-end WPF flow: pending project -> import islands.stl -> preview + report -> reopen -> reimport with changed colour.
        var projectFolder = Path.Combine(root, "stl-mech");
        var project = MechProject.CreatePending(projectFolder, "stlmech", layout.InstallRoot);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        try
        {
            var editor = window.MechEditor;
            editor.Layout = layout;
            editor.StudioSettings = settings;
            await editor.UseProjectAsync(project);

            Require(editor.ImportDonorButton.Visibility == Visibility.Visible && editor.ImportDonorButton.IsEnabled,
                "Enabled pending project must show and enable Import donorâ€¦");
            Require(!editor.ConvertButton.IsEnabled && !editor.ExportButton.IsEnabled
                && !editor.InstallButton.IsEnabled && !editor.ImportButton.IsEnabled,
                "Pending project must keep converter actions disabled.");

            await editor.ImportDonorAsync(new DonorImportOptions(
                Path.Combine(fixtures, "islands.stl"),
                PlainColor: [0.35, 0.42, 0.32],
                UvGeneration: "box"));

            Require(editor.DonorSummary is not null, "Donor import summary was not populated.");
            Require(editor.DonorSummary!.RunId == "import-001", "Expected immutable run import-001.");
            Require(editor.DonorSummary.IslandCount == 2 && editor.DonorSummary.TriangleCount == 4,
                "STL islands/triangle counts were not preserved.");
            Require(editor.Rows(0).Count == 2, "Preview object list did not load both STL islands.");
            Require(editor.Details.Text.Contains("Plain colour fallback") && editor.Details.Text.Contains("no_skeleton"),
                "Import report did not display plain colour and omissions.");
            Require(project.IsPending && !File.Exists(Path.Combine(projectFolder, "project.json")),
                "Donor import must never falsely activate the converter project.");
            Require(!editor.ConvertButton.IsEnabled && !editor.ExportButton.IsEnabled,
                "Converter must stay disabled after donor import.");

            var run1ImportFile = Path.Combine(projectFolder, "donor", "import-001", "donor-import.json");
            var run1Bytes = File.ReadAllBytes(run1ImportFile);

            // Reopen the pending project and confirm preview + report restore without calling the bridge.
            editor.CreateBridge = _ => throw new Exception("Reopening imported preview should not invoke the bridge.");
            var reopened = MechProject.Open(projectFolder, layout.InstallRoot);
            await editor.UseProjectAsync(reopened);
            Require(editor.DonorSummary is not null && editor.DonorSummary!.RunId == "import-001"
                && editor.Rows(0).Count == 2,
                "Reopening pending project did not restore the imported preview.");

            // Seed fake downstream fit mappings, then reimport with a different plain colour.
            // Confirm import-002 is created, downstream mappings are invalidated, and import-001 is unchanged.
            reopened.Fit!["joint_mappings"] = new JsonObject { ["pelvis"] = "pelvis" };
            reopened.Save();
            editor.CreateBridge = tools => new BridgeClient(tools);
            await editor.ImportDonorAsync(new DonorImportOptions(
                Path.Combine(fixtures, "islands.stl"),
                PlainColor: [0.62, 0.56, 0.44],
                UvGeneration: "box"));
            Require(editor.DonorSummary!.RunId == "import-002", "Reimport did not allocate import-002.");
            Require(!reopened.Fit.ContainsKey("joint_mappings") && reopened.Fit["accepted"] is null,
                "Changed import choices did not invalidate downstream fit state.");
            Require(File.ReadAllBytes(run1ImportFile).SequenceEqual(run1Bytes),
                "Prior immutable run import-001 was modified by reimport.");

            var fitFilePath = Path.Combine(projectFolder, "fit.json");
            var run2ImportFile = Path.Combine(projectFolder, "donor", "import-002", "donor-import.json");
            var fitBytesBeforeFailures = File.ReadAllBytes(fitFilePath);
            var run2BytesBeforeFailures = File.ReadAllBytes(run2ImportFile);
            var prevFitRefJson = reopened.Fit["donor_import"]!.ToJsonString();

            // 2a. Failed import (real bridge rejecting missing glTF sidecar) preserves reference, preview & files.
            var orphanGltf = Path.Combine(root, "orphan.gltf");
            File.Copy(Path.Combine(fixtures, "rigid.gltf"), orphanGltf);
            await editor.ImportDonorAsync(new DonorImportOptions(orphanGltf));
            Require(editor.DonorSummary!.RunId == "import-002" && editor.Rows(0).Count == 2,
                "Failed import overwrote current preview or summary.");
            Require(reopened.Fit["donor_import"]!.ToJsonString() == prevFitRefJson,
                "Failed import mutated in-memory fit donor_import.");
            Require(File.ReadAllBytes(fitFilePath).SequenceEqual(fitBytesBeforeFailures),
                "Failed import modified fit.json on disk.");
            Require(File.ReadAllBytes(run2ImportFile).SequenceEqual(run2BytesBeforeFailures),
                "Failed import modified prior immutable run import-002.");

            // 2b. Timed-out import (bridge throws OperationCanceledException without caller cancel -> TimeoutException)
            // preserves current reference, preview & files.
            editor.CreateBridge = tools => new BridgeClient(tools.BridgePath,
                (_, _, _) => throw new OperationCanceledException("Simulated bridge timeout."));
            await editor.ImportDonorAsync(new DonorImportOptions(Path.Combine(fixtures, "plain.stl")));
            Require(editor.DonorSummary!.RunId == "import-002" && editor.Rows(0).Count == 2,
                "Timed-out import overwrote current preview or summary.");
            Require(reopened.Fit["donor_import"]!.ToJsonString() == prevFitRefJson
                && File.ReadAllBytes(fitFilePath).SequenceEqual(fitBytesBeforeFailures),
                "Timed-out import modified fit.json or in-memory selection.");

            // 2c. Canceled import preserves current reference, preview & files.
            using (var cts = new CancellationTokenSource())
            {
                cts.Cancel();
                try
                {
                    await DonorImportFlow.ImportAsync(reopened, new BridgeClient(layout), settings,
                        new DonorImportOptions(Path.Combine(fixtures, "plain.stl")), cts.Token);
                    throw new Exception("Canceled import unexpectedly succeeded.");
                }
                catch (OperationCanceledException) { }
            }
            Require(reopened.Fit["donor_import"]!.ToJsonString() == prevFitRefJson
                && File.ReadAllBytes(fitFilePath).SequenceEqual(fitBytesBeforeFailures),
                "Canceled import modified fit.json or in-memory selection.");

            // 2d. Corrupt candidate returned by bridge MUST fail validation BEFORE fit.json or in-memory Fit changes.
            var corruptBridge = new BridgeClient(layout.BridgePath, (args, _, _) =>
            {
                int reqIdx = args.ToList().IndexOf("--request") + 1;
                var reqDoc = JsonNode.Parse(File.ReadAllText(args[reqIdx]))!.AsObject();
                var outDir = reqDoc["output"]!.GetValue<string>();
                Directory.CreateDirectory(outDir);
                var badGlb = Path.Combine(outDir, "exterior.glb");
                File.WriteAllBytes(badGlb, [1, 2, 3, 4]);
                var badImport = Path.Combine(outDir, "donor-import.json");
                File.WriteAllText(badImport, new JsonObject
                {
                    ["version"] = 1,
                    ["run"] = Path.GetFileName(outDir),
                    ["source_kind"] = "file",
                    ["basis"] = new JsonObject
                    {
                        ["forward"] = "-Z", ["up"] = "+Y",
                        ["storage"] = "row-major", ["vectors"] = "column", ["units"] = 1.0
                    },
                    ["exterior"] = new JsonObject
                    {
                        ["path"] = "exterior.glb",
                        ["sha256"] = new string('0', 64),
                        ["bytes"] = 4
                    },
                    ["cockpit"] = null,
                    ["skeleton"] = null,
                    ["textures"] = new JsonObject(),
                    ["sockets"] = new JsonObject(),
                    ["inputs"] = new JsonObject(),
                    ["tools"] = new JsonArray(),
                    ["omissions"] = new JsonObject()
                }.ToJsonString());
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = true,
                    ["import"] = badImport,
                    ["exterior"] = badGlb,
                    ["skeleton"] = null,
                    ["cockpit"] = null
                });
            });
            try
            {
                await DonorImportFlow.ImportAsync(reopened, corruptBridge, settings,
                    new DonorImportOptions(Path.Combine(fixtures, "plain.stl")));
                throw new Exception("Corrupt candidate passed validation.");
            }
            catch (InvalidDataException) { }
            Require(reopened.Fit["donor_import"]!.ToJsonString() == prevFitRefJson
                && File.ReadAllBytes(fitFilePath).SequenceEqual(fitBytesBeforeFailures),
                "Corrupt candidate mutated Fit or fit.json before validation.");

            // 2e. External edit protection on fit.json: if fit.json changed on disk before Save(),
            // ImportAsync must fail and restore in-memory Fit selection.
            var extEditFolder = Path.Combine(root, "ext-edit-mech");
            var extProject = MechProject.CreatePending(extEditFolder, "extmech", layout.InstallRoot);
            await DonorImportFlow.ImportAsync(extProject, new BridgeClient(layout), settings,
                new DonorImportOptions(Path.Combine(fixtures, "plain.stl")));
            var extPrevRef = extProject.Fit!["donor_import"]!.ToJsonString();
            var extFitPath = Path.Combine(extEditFolder, "fit.json");
            File.WriteAllText(extFitPath, File.ReadAllText(extFitPath) + "\n");
            try
            {
                await DonorImportFlow.ImportAsync(extProject, new BridgeClient(layout), settings,
                    new DonorImportOptions(Path.Combine(fixtures, "islands.stl")));
                throw new Exception("External edit to fit.json did not block save.");
            }
            catch (IOException) { }
            Require(extProject.Fit["donor_import"]!.ToJsonString() == extPrevRef,
                "Failed save on external edit did not restore previous in-memory Fit selection.");

            editor.CreateBridge = tools => new BridgeClient(tools);

            // 3. Import skinned.gltf and verify rig/joints/sockets are reported.
            var skinnedFolder = Path.Combine(root, "skinned-mech");
            var skinnedProject = MechProject.CreatePending(skinnedFolder, "skinmech", layout.InstallRoot);
            await editor.UseProjectAsync(skinnedProject);
            await editor.ImportDonorAsync(new DonorImportOptions(Path.Combine(fixtures, "skinned.gltf")));
            Require(editor.DonorSummary is not null && editor.DonorSummary!.HasRig
                && editor.DonorSummary.JointCount == 2 && editor.DonorSummary.SocketCount == 1,
                "Skinned glTF rig joints and weapon socket were not reported.");

            // 3a. LoadExisting must verify exterior.glb digest & length separately.
            var skinnedRunDir = Path.Combine(skinnedFolder, "donor", "import-001");
            var skinnedGlbPath = Path.Combine(skinnedRunDir, "exterior.glb");
            var origGlbBytes = File.ReadAllBytes(skinnedGlbPath);
            // Same-length 1-byte flip -> digest mismatch.
            var flippedGlb = (byte[])origGlbBytes.Clone();
            flippedGlb[^1] ^= 0xFF;
            File.WriteAllBytes(skinnedGlbPath, flippedGlb);
            try
            {
                DonorImportFlow.LoadExisting(skinnedProject);
                throw new Exception("LoadExisting did not reject exterior.glb digest corruption.");
            }
            catch (InvalidDataException) { }
            // Length mismatch -> length check fails before reading.
            byte[] extendedGlb = [.. origGlbBytes, 0x00];
            File.WriteAllBytes(skinnedGlbPath, extendedGlb);
            try
            {
                DonorImportFlow.LoadExisting(skinnedProject);
                throw new Exception("LoadExisting did not reject exterior.glb length corruption.");
            }
            catch (InvalidDataException) { }
            File.WriteAllBytes(skinnedGlbPath, origGlbBytes);

            // 3b. LoadExisting must verify skeleton.json digest, length & presence separately.
            var skinnedSkelPath = Path.Combine(skinnedRunDir, "skeleton.json");
            var origSkelBytes = File.ReadAllBytes(skinnedSkelPath);
            var flippedSkel = (byte[])origSkelBytes.Clone();
            flippedSkel[0] = (byte)(flippedSkel[0] == (byte)' ' ? '\t' : ' ');
            File.WriteAllBytes(skinnedSkelPath, flippedSkel);
            try
            {
                DonorImportFlow.LoadExisting(skinnedProject);
                throw new Exception("LoadExisting did not reject skeleton.json digest corruption.");
            }
            catch (InvalidDataException) { }
            byte[] extendedSkel = [.. origSkelBytes, (byte)'\n'];
            File.WriteAllBytes(skinnedSkelPath, extendedSkel);
            try
            {
                DonorImportFlow.LoadExisting(skinnedProject);
                throw new Exception("LoadExisting did not reject skeleton.json length corruption.");
            }
            catch (InvalidDataException) { }
            File.Delete(skinnedSkelPath);
            try
            {
                DonorImportFlow.LoadExisting(skinnedProject);
                throw new Exception("LoadExisting did not reject missing skeleton.json.");
            }
            catch (FileNotFoundException) { }
            File.WriteAllBytes(skinnedSkelPath, origSkelBytes);
            Require(DonorImportFlow.LoadExisting(skinnedProject)?.Summary.JointCount == 2,
                "Restored skinned run failed to reload cleanly.");

            // The persisted world-space preview must include node transforms and instances.
            var transformedInputs = Path.Combine(root, "transformed-inputs");
            Directory.CreateDirectory(transformedInputs);
            File.Copy(Path.Combine(fixtures, "rigid.bin"), Path.Combine(transformedInputs, "rigid.bin"));
            var transformedDoc = JsonNode.Parse(File.ReadAllText(Path.Combine(fixtures, "rigid.gltf")))!.AsObject();
            transformedDoc["nodes"]![0]!["translation"] = new JsonArray(10, 20, 30);
            transformedDoc["nodes"]!.AsArray().Add(new JsonObject
            {
                ["name"] = "SecondTorso", ["mesh"] = 0, ["translation"] = new JsonArray(-10, 0, 0)
            });
            transformedDoc["scenes"]![0]!["nodes"]!.AsArray().Add(3);
            var transformedFile = Path.Combine(transformedInputs, "transformed.gltf");
            File.WriteAllText(transformedFile, transformedDoc.ToJsonString());
            var transformedProject = MechProject.CreatePending(Path.Combine(root, "transformed-project"), "transform", layout.InstallRoot);
            await editor.UseProjectAsync(transformedProject);
            await editor.ImportDonorAsync(new DonorImportOptions(transformedFile));
            var torsoPosition = editor.Rows(0).Single(row => row.Name == "Torso").Geometry[0].Positions![0];
            var instancePosition = editor.Rows(0).Single(row => row.Name == "SecondTorso").Geometry[0].Positions![0];
            Require(torsoPosition == new System.Numerics.Vector3(10, 20, 32)
                && instancePosition == new System.Numerics.Vector3(-10, 0, 2),
                "Preview lost the source transform or mesh instance.");
            var previewFile = Path.Combine(transformedProject.Folder, "donor", "import-001", "preview.json");
            var previewBytes = File.ReadAllBytes(previewFile);
            previewBytes[^1] ^= 1;
            File.WriteAllBytes(previewFile, previewBytes);
            try
            {
                DonorImportFlow.LoadExisting(transformedProject);
                throw new Exception("Corrupted persisted preview was accepted.");
            }
            catch (InvalidDataException) { }

            // 4. Verify DonorImportWindow blocks missing Blender for .blend before closing.
            var dialog = new DonorImportWindow(settings);
            try
            {
                dialog.SourcePathBox.Text = Path.Combine(root, "needs-blender.blend");
                Require(dialog.BlenderHint.Text.Contains("Set Blender"),
                    "DonorImportWindow did not warn about missing Blender 5.2.2.");
            }
            finally { dialog.Close(); }
        }
        finally { window.Close(); }
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }
}
