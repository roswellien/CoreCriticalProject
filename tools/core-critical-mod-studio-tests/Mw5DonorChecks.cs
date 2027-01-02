using System;
using System.Buffers.Binary;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Numerics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio;
using CoreCriticalModStudio.Core;
using CUE4Parse.Compression;
using CUE4Parse.UE4.Objects.Core.Math;
using MW3RemasterLauncher.Core;

/// <summary>
/// Asset-free P04 checks for MW5 donor import:
/// - Default-off refusal before any reads or output creation
/// - Pure bounded pak v11 index preflight validator table & offline codec refusals
/// - Top-directory-only 256-pak / 1024-file upfront bounds & receipt/read-only refusals
/// - Mw5NeutralGlb writer boundary tables without huge allocations
/// - Authored fixtures/mw5/dependencies.json graph checks & neutral-authored.gltf check
/// - Isolated CORE_CRITICAL_STUDIO_DONOR_IMPORT=1 child probe exercising real
///   Mw5NeutralGlb.Write -> Python bridge donor-import (source_kind=mw5) ->
///   pending project -> DonorImportFlow.LoadExisting, reopen, cockpit tamper refusal,
///   and DonorImportWindow control checks (without Show/ShowDialog/GPU)
/// - Optional machine-only --mw5-real branch (NOT part of default asset-free suite)
/// </summary>
internal static class Mw5DonorChecks
{
    public const string ProbeArgument = "--mw5-check-probe";
    public const string RealArgument = "--mw5-real";

    // Valid 1x1 RGBA PNGs (no external image library required).
    private static readonly byte[] Raw1PxAlbedoPng = Convert.FromBase64String(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==");

    private static readonly byte[] Raw1PxNormalPng = Convert.FromBase64String(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNg+M/wHwAEAQH/5g0N1QAAAABJRU5ErkJggg==");

    public static async Task RunAsync(string root)
    {
        // 1. Default-off parent process refusals (before any reads or output creation).
        CheckDefaultOffRefusals(root);

        // 2. Pure provider pak v11 preflight validator tables & offline codec refusal.
        CheckPakV11PreflightValidatorTable();
        CheckOfflineCodecRefusals();
        Mw5ReviewChecks.Run();
        foreach (var rotation in new[] { Quaternion.Identity,
            Quaternion.CreateFromAxisAngle(Vector3.UnitX, MathF.PI / 2),
            Quaternion.CreateFromAxisAngle(Vector3.UnitY, MathF.PI / 2),
            Quaternion.CreateFromAxisAngle(Vector3.UnitZ, MathF.PI / 2),
            Quaternion.CreateFromYawPitchRoll(0.37f, 0.63f, -0.21f) })
        {
            var source = new FQuat(rotation.X, rotation.Y, rotation.Z, rotation.W);
            foreach (var vector in new[] { Vector3.UnitX, Vector3.UnitY, Vector3.UnitZ, new Vector3(2, -3, 7) })
            {
                var sourceRotated = source.RotateVector(new FVector(vector.X, vector.Y, vector.Z));
                var expected = Mw5NeutralGlb.ConvertUePoint(sourceRotated.X, sourceRotated.Y, sourceRotated.Z);
                var actual = Vector3.Transform(Mw5NeutralGlb.ConvertUePoint(vector.X, vector.Y, vector.Z),
                    Mw5NeutralGlb.ConvertUeQuat(source.X, source.Y, source.Z, source.W));
                Require(Vector3.Distance(expected, actual) < 1e-6f,
                    "Neutral rotations must commute with CUE's original Unreal point rotation.");
            }
        }
        var scaledRest = Mw5DonorExtractor.ConvertRestJoint("authored", -1,
            new FVector(100, 200, 300), FQuat.Identity, new FVector(2, 3, 4));
        Require(scaledRest.LocalPosition == new Vector3(1, 3, 2)
            && scaledRest.LocalScale == new Vector3(2, 4, 3), "Source bone scale/TRS must survive conversion.");
        ExpectThrows<InvalidDataException>(() => Mw5NeutralGlb.ConvertUeScale(0, 1, 1),
            "Invalid source scale must not become unit scale.");
        ExpectThrows<InvalidDataException>(() => Mw5NeutralGlb.ConvertUeQuat(0, 0, 0, 0),
            "Invalid source rotation must not become identity.");
        ExpectThrows<InvalidDataException>(() => Mw5NeutralGlb.ConvertUeNormal(float.NaN, 0, 0),
            "Invalid source normal must not be fabricated.");
        for (int index = 1; index <= 20; index++)
        {
            var world = Mw5NeutralGlb.ComposeLocalMatrix(new Vector3(index, 2, 3),
                Quaternion.CreateFromYawPitchRoll(index * 0.13f, 0.3f, 0.7f), new Vector3(1.2f, 0.7f, 1.3f));
            var inverse = Mw5NeutralGlb.InvertAffineRest(world);
            Require(inverse.M14 == 0 && inverse.M24 == 0 && inverse.M34 == 0 && inverse.M44 == 1,
                "Inverse binds must retain the exact affine homogeneous coordinates.");
            Require(Vector3.Distance(Vector3.Transform(Vector3.Transform(Vector3.One, world), inverse),
                Vector3.One) < 1e-4f, "Affine canonicalization changed the rest transform.");
        }
        Mw5DonorExtractor.RequireAllocationBudget(32L * 1024 * 1024, 192L * 1024 * 1024);
        // The shipped Nova cockpit exceeded the former 512 MiB allocation cap.
        Mw5DonorExtractor.RequireAllocationBudget(504_105_379, 50_331_648);
        const long allocationLimit = 1024L * 1024 * 1024;
        foreach (var (retained, temporary) in new[]
        {
            (allocationLimit, 0L), (0L, allocationLimit),
            (allocationLimit - 1, 1L), (allocationLimit / 2, allocationLimit / 2)
        })
            Mw5DonorExtractor.RequireAllocationBudget(retained, temporary);
        foreach (var (retained, temporary) in new[]
        {
            (allocationLimit + 1, 0L), (0L, allocationLimit + 1),
            (allocationLimit, 1L), (1L, allocationLimit),
            (-1L, 0L), (0L, -1L), (long.MaxValue, long.MaxValue)
        })
            ExpectThrows<InvalidDataException>(() => Mw5DonorExtractor.RequireAllocationBudget(
                retained, temporary), "Retained plus temporary allocations must stay within 1 GiB.");
        Require(Mw5DonorExtractor.SelectVisualTag("Authored.Energy.Beam.Long",
            ["Authored", "Authored.Energy.Beam", "Authored.Energy"]) == 1,
            "Weapon visuals must choose the closest declared parent gameplay tag.");
        Require(Mw5DonorExtractor.SelectVisualTag("Authored.Energy.BeamExtra",
            ["Authored.Energy.Beam"]) == -1,
            "Gameplay tag matching must respect component boundaries.");
        ExpectThrows<InvalidDataException>(() => Mw5DonorExtractor.SelectVisualTag("Authored.Energy",
            ["Authored", "AUTHORED"]), "Duplicate equally specific visual tags must fail.");
        CheckTopDirectoryPakBounds(Path.Combine(root, "pak-bounds"));
        CheckReceiptAndReadOnlySnapshot(Path.Combine(root, "receipt-checks"));

        // 3. Mw5NeutralGlb writer boundary tables (including O(1)-memory oversized counts).
        CheckNeutralGlbWriterBoundaries(Path.Combine(root, "glb-bounds"));

        // 4. Authored fixtures/mw5/dependencies.json and neutral-authored.gltf checks.
        var checkout = Directory.GetCurrentDirectory();
        CheckAuthoredMw5Fixtures(checkout);
        Mw5DonorCatalog.RequireMatchingBuild(new string('a', 64), new string('a', 64));
        ExpectThrows<InvalidOperationException>(() => Mw5DonorCatalog.RequireMatchingBuild(
            new string('a', 64), new string('b', 64)), "A changed mounted build must reject its old selection.");
        var ordered = Mw5DonorExtractor.ResolveDependencyOrder("root", value => value,
            value => value == "root" ? ["parent", "shared"]
                : value == "parent" ? ["shared"] : Array.Empty<string>());
        Require(ordered.SequenceEqual(new[] { "shared", "parent", "root" }),
            "Material dependencies must be unique and parent-first.");
        ExpectThrows<InvalidDataException>(() => Mw5DonorExtractor.ResolveDependencyOrder(0,
            value => value.ToString(), value => new[] { value + 1 }), "Unbounded parent chains must stop.");
        ExpectThrows<InvalidDataException>(() => Mw5DonorExtractor.ResolveDependencyOrder("root",
            value => value, value => value == "root" ? Enumerable.Repeat("leaf", 4097) : []),
            "Repeated dependency edges must still be bounded.");

        // 5. Enabled child probe with explicit CORE_CRITICAL_STUDIO_DONOR_IMPORT=1.
        var executable = Environment.ProcessPath ?? throw new Exception("Missing check executable.");
        var client = new ContentToolClient(executable);
        var result = await client.RunAsync(
            [ProbeArgument, checkout],
            timeout: TimeSpan.FromSeconds(90),
            environment: new Dictionary<string, string?>
            {
                [DonorImportFeature.EnvironmentVariable] = "1"
            });
        Require(result["ok"]?.GetValue<bool>() == true,
            $"Enabled MW5 donor check probe failed: {result.ToJsonString()}");
    }

    public static async Task<int> ProbeAsync(string checkout)
    {
        Directory.SetCurrentDirectory(checkout);
        var root = Path.Combine(Path.GetTempPath(), "Mw5DonorProbe-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var application = await WpfTestApplication.StartAsync();
        try
        {
            CheckReceiptAndReadOnlySnapshot(Path.Combine(root, "enabled-receipt"));
            Mw5ReviewChecks.RunEnabledProvider(Path.Combine(root, "enabled-provider"));
            await application.RunAsync("Enabled MW5 donor import",
                _ => RunEnabledWpfAsync(root, checkout), TimeSpan.FromSeconds(80));
            Console.WriteLine("{\"ok\":true}");
            return 0;
        }
        catch (Exception error)
        {
            var diagnostic = new JsonObject
            {
                ["code"] = "mw5_donor_probe_failed",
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
            if (Directory.Exists(root))
                Directory.Delete(root, recursive: true);
        }
    }

    public static async Task<int> RunRealAsync(string requestPath)
    {
        try
        {
            DonorImportFeature.RequireEnabled();
            if (string.IsNullOrWhiteSpace(requestPath) || !Path.IsPathRooted(requestPath) || !File.Exists(requestPath))
                throw new FileNotFoundException($"--mw5-real requires an existing absolute request JSON path: {requestPath}");

            var req = JsonNode.Parse(File.ReadAllText(requestPath))?.AsObject()
                ?? throw new InvalidDataException("Request JSON must be an object.");

            string ReadRequired(params string[] keys)
            {
                foreach (var k in keys)
                {
                    var v = req[k]?.GetValue<string>();
                    if (!string.IsNullOrWhiteSpace(v))
                        return v;
                }
                throw new InvalidDataException($"Missing required request field: {string.Join("/", keys)}");
            }

            string? ReadOptional(params string[] keys)
            {
                foreach (var k in keys)
                {
                    var v = req[k]?.GetValue<string>();
                    if (!string.IsNullOrWhiteSpace(v))
                        return v;
                }
                return null;
            }

            var installRoot = ReadRequired("installroot", "installRoot", "install_root");
            var chassis = ReadRequired("chassis");
            var requestedVariant = ReadOptional("variant");
            var includeCockpit = req["includeCockpit"]?.GetValue<bool>()
                ?? req["include_cockpit"]?.GetValue<bool>()
                ?? false;
            var outputProject = ReadRequired("outputproject", "outputProject", "output_project");
            var checkout = ReadRequired("checkout");

            if (!Path.IsPathRooted(outputProject) || !Path.IsPathRooted(checkout))
                throw new ArgumentException("outputproject and checkout must be absolute paths.");

            // Guard check #1: BEFORE catalog open.
            CheckRealRunGuards(checkout);

            var install = DonorInstallDiscovery.Validate(installRoot);
            Mw5DonorVariant selectedVariant;
            string freshBuildId;
            string selectionMode;
            int totalVariants;

            using (var catalog = Mw5DonorCatalog.Open(install))
            {
                totalVariants = catalog.Variants.Count;
                if (totalVariants == 0)
                    throw new InvalidOperationException("MW5 catalog returned zero variants.");

                if (req["inspectCatalog"]?.GetValue<bool>() == true)
                {
                    var query = ReadRequired("query");
                    if (query.Length > 256) throw new ArgumentException("Catalog query exceeds 256 characters.");
                    var terms = query.Split('|', StringSplitOptions.RemoveEmptyEntries).Take(8).ToArray();
                    bool Matches(string value) => terms.Any(term => value.Contains(term, StringComparison.OrdinalIgnoreCase));
                    var members = catalog.Provider.Files.Values.Select(file => file.Path).Where(Matches).ToArray();
                    Console.WriteLine(new JsonObject
                    {
                        ["ok"] = true, ["diagnosticOnly"] = true, ["catalogVariantCount"] = totalVariants,
                        ["matchingVariants"] = new JsonArray(catalog.Variants.Where(value => Matches(value.Id))
                            .Take(256).Select(value => (JsonNode?)JsonValue.Create(value.Id)).ToArray()),
                        ["matchingMdaPaths"] = new JsonArray(members.Where(path => path.EndsWith("_MDA.uasset", StringComparison.OrdinalIgnoreCase))
                            .Take(256).Select(path => (JsonNode?)JsonValue.Create(path)).ToArray()),
                        ["matchingCockpitPaths"] = new JsonArray(members.Where(path => path.Contains("Cockpit", StringComparison.OrdinalIgnoreCase)
                                && path.EndsWith(".uasset", StringComparison.OrdinalIgnoreCase))
                            .Take(40).Select(path => (JsonNode?)JsonValue.Create(path)).ToArray()),
                        ["matchingMemberCount"] = members.Length,
                        ["chassis"] = new JsonArray(catalog.Variants.Select(value => value.Chassis).Distinct()
                            .OrderBy(value => value).Select(value => (JsonNode?)JsonValue.Create(value)).ToArray())
                    }.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
                    return 0;
                }

                var matchingChassis = catalog.Variants
                    .Where(v => string.Equals(v.Chassis, chassis, StringComparison.OrdinalIgnoreCase))
                    .OrderBy(v => v.Variant, StringComparer.OrdinalIgnoreCase)
                    .ThenBy(v => v.Id, StringComparer.OrdinalIgnoreCase)
                    .ToList();

                if (matchingChassis.Count == 0)
                    throw new KeyNotFoundException($"No MW5 catalog variants found for chassis '{chassis}'.");

                if (!string.IsNullOrWhiteSpace(requestedVariant))
                {
                    selectedVariant = matchingChassis.FirstOrDefault(v =>
                        string.Equals(v.Variant, requestedVariant, StringComparison.OrdinalIgnoreCase) ||
                        string.Equals(v.Id, requestedVariant, StringComparison.OrdinalIgnoreCase))
                        ?? throw new KeyNotFoundException(
                            $"Requested variant '{requestedVariant}' not found for chassis '{chassis}'.");
                    selectionMode = "exact";
                }
                else
                {
                    selectedVariant = matchingChassis[0];
                    selectionMode = "deterministic_first";
                }

                freshBuildId = catalog.BuildId;
            }

            Directory.SetCurrentDirectory(checkout);
            var layout = ModStudioLayout.Discover(checkout);
            var bridge = new BridgeClient(layout);
            var settingsPath = Path.Combine(
                Path.GetDirectoryName(Path.TrimEndingDirectorySeparator(Path.GetFullPath(outputProject)))!,
                Path.GetFileName(Path.TrimEndingDirectorySeparator(Path.GetFullPath(outputProject))) + ".settings.json");
            var settings = new ModStudioSettings(settingsPath);

            var modelId = new string(
                $"{selectedVariant.Chassis}_{selectedVariant.Variant}"
                    .ToLowerInvariant()
                    .Select(c => (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ? c : '_')
                    .ToArray());
            if (string.IsNullOrWhiteSpace(modelId))
                modelId = "mw5_donor";
            if (modelId.Length > 15)
                modelId = modelId[..15];

            // Qualification retains all derived data under local/p04. Use a separate
            // authored application root for project creation; the actual import uses
            // the source bridge and the same install-overlap guard as the UI.
            var evidenceRoot = Path.Combine(Path.GetFullPath(checkout), "local", "p04");
            var fullOutput = Path.GetFullPath(outputProject);
            if (!fullOutput.StartsWith(evidenceRoot + Path.DirectorySeparatorChar,
                StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Real MW5 qualification output must stay under local/p04.");
            var applicationRoot = Path.Combine(evidenceRoot, "qualification-application");
            var project = Directory.Exists(fullOutput)
                ? MechProject.Open(fullOutput, applicationRoot)
                : MechProject.CreatePending(fullOutput, modelId, applicationRoot);
            var selection = new Mw5DonorSelection(install.Root, selectedVariant.Id, freshBuildId, includeCockpit);

            // Guard check #2: AGAIN immediately before extraction.
            CheckRealRunGuards(checkout);

            // Explicit local diagnostics preserve neutral intermediates for inspecting
            // a shared importer refusal. This branch never counts as UI-flow acceptance.
            var diagnosticDirectory = ReadOptional("diagnosticDirectory");
            if (diagnosticDirectory is not null)
            {
                var diagnosticFull = Path.GetFullPath(diagnosticDirectory);
                if (!diagnosticFull.StartsWith(evidenceRoot + Path.DirectorySeparatorChar,
                    StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException("Diagnostic extraction must stay under local/p04.");
                var neutral = Mw5DonorExtractor.Extract(selection, diagnosticFull);
                Console.WriteLine(new JsonObject
                {
                    ["ok"] = true, ["diagnosticOnly"] = true, ["neutral"] = neutral
                }.ToJsonString());
                return 0;
            }

            var uiOptions = await SelectRealUiAsync(settings, selection, selectedVariant);
            CheckRealRunGuards(checkout);
            await DonorImportFlow.ImportAsync(project, bridge, settings, uiOptions);
            var loaded = DonorImportFlow.LoadExisting(project)
                ?? throw new InvalidOperationException("DonorImportFlow.LoadExisting returned null after import.");
            Require((loaded.Summary.CockpitPath is not null) == includeCockpit,
                "Saved import did not preserve the UI cockpit choice.");
            Require(loaded.PreviewParts.Count > 0 && loaded.PreviewParts.Any(part => part.Geometry.Count > 0),
                "The real UI flow did not load preview geometry.");

            var runDir = Path.Combine(project.Folder, "donor", loaded.Summary.RunId);
            var evidence = new JsonObject
            {
                ["ok"] = true,
                ["headlessUiSelection"] = true,
                ["selection"] = new JsonObject
                {
                    ["chassis"] = selectedVariant.Chassis,
                    ["variant"] = selectedVariant.Variant,
                    ["variantId"] = selectedVariant.Id,
                    ["selectionMode"] = selectionMode,
                    ["includeCockpit"] = includeCockpit,
                    ["buildId"] = freshBuildId,
                    ["catalogVariantCount"] = totalVariants
                },
                ["counts"] = new JsonObject
                {
                    ["triangles"] = loaded.Summary.TriangleCount,
                    ["islands"] = loaded.Summary.IslandCount,
                    ["joints"] = loaded.Summary.JointCount,
                    ["sockets"] = loaded.Summary.SocketCount,
                    ["hasRig"] = loaded.Summary.HasRig
                },
                ["runPaths"] = new JsonObject
                {
                    ["outputProject"] = project.Folder,
                    ["fitJson"] = Path.Combine(project.Folder, "fit.json"),
                    ["runId"] = loaded.Summary.RunId,
                    ["donorImportJson"] = Path.Combine(runDir, "donor-import.json"),
                    ["exteriorGlb"] = Path.Combine(runDir, "exterior.glb"),
                    ["cockpitGlb"] = File.Exists(Path.Combine(runDir, "cockpit.glb"))
                        ? Path.Combine(runDir, "cockpit.glb")
                        : null,
                    ["skeletonJson"] = File.Exists(Path.Combine(runDir, "skeleton.json"))
                        ? Path.Combine(runDir, "skeleton.json")
                        : null
                },
                ["report"] = loaded.Summary.FormatReport()
            };
            evidence["winding"] = new JsonObject
            {
                ["exterior"] = Mw5ReviewChecks.WindingEvidence(loaded.Summary.ExteriorPath),
                ["cockpit"] = loaded.Summary.CockpitPath is null ? null
                    : Mw5ReviewChecks.WindingEvidence(loaded.Summary.CockpitPath)
            };
            evidence["markers"] = Mw5ReviewChecks.CheckSavedMarkers(
                loaded.Summary.ExteriorPath, loaded.Summary.ImportFilePath);
            evidence["basis"] = loaded.Summary.BasisDescription;

            Console.WriteLine(evidence.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
            return 0;
        }
        catch (Exception ex)
        {
            Console.WriteLine(new JsonObject
            {
                ["ok"] = false,
                ["error"] = ex.GetType().Name,
                ["message"] = ex.Message
            }.ToJsonString());
            return 1;
        }
    }

    private static async Task<DonorImportOptions> SelectRealUiAsync(
        ModStudioSettings settings, Mw5DonorSelection expected, Mw5DonorVariant variant)
    {
        var application = await WpfTestApplication.StartAsync();
        DonorImportOptions? selected = null;
        try
        {
            await application.RunAsync("Real MW5 folder/search/selection controls", async _ =>
            {
                var dialog = new DonorImportWindow(settings) { PickMw5Folder = () => expected.InstallRoot };
                async Task WaitForAsync(Func<bool> ready)
                {
                    var timer = Stopwatch.StartNew();
                    while (!ready())
                    {
                        if (timer.Elapsed > TimeSpan.FromSeconds(80))
                            throw new TimeoutException("MW5 UI did not finish: " + dialog.ErrorMessage.Text
                                + " / " + dialog.Mw5StatusText.Text);
                        await Task.Delay(50);
                    }
                }
                try
                {
                    dialog.SourceKindPicker.SelectedItem = dialog.SourceKindPicker.Items
                        .OfType<ComboBoxItem>().Single(item => Equals(item.Tag, "mw5"));
                    await WaitForAsync(() => !dialog.Mw5StatusText.Text.StartsWith("Searching", StringComparison.Ordinal));
                    dialog.BrowseMw5FolderButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                    await WaitForAsync(() => dialog.Mw5VariantList.Items.Count > 0
                        || !string.IsNullOrEmpty(dialog.ErrorMessage.Text));
                    Require(string.IsNullOrEmpty(dialog.ErrorMessage.Text), dialog.ErrorMessage.Text);
                    dialog.Mw5SearchBox.Text = variant.Variant;
                    var item = dialog.Mw5VariantList.Items.Cast<object>().Single(candidate =>
                        candidate.GetType().GetProperty("Variant")?.GetValue(candidate) is Mw5DonorVariant value
                        && value.Id == expected.VariantId);
                    dialog.Mw5VariantList.SelectedItem = item;
                    Require(!expected.IncludeCockpit || dialog.IncludeCockpitCheckBox.IsEnabled,
                        "The selected real variant did not offer its cockpit.");
                    dialog.IncludeCockpitCheckBox.IsChecked = expected.IncludeCockpit;
                    await WaitForAsync(() => dialog.ImportConfirmButton.IsEnabled
                        && !dialog.Mw5ThumbnailStatus.Text.StartsWith("Loading", StringComparison.Ordinal));
                    Require(variant.ThumbnailPath is null || dialog.Mw5ThumbnailImage.Source is not null,
                        "The selected real thumbnail failed: " + dialog.Mw5ThumbnailStatus.Text);
                    try { dialog.ImportConfirmButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent)); }
                    catch (InvalidOperationException) when (dialog.Options is not null)
                    {
                        // A never-shown Window cannot set DialogResult. Its actual
                        // confirm handler has already produced the options for Flow.
                    }
                    selected = dialog.Options ?? throw new Exception("UI confirmation produced no options.");
                    Require(selected.Mw5Selection == expected,
                        "Real folder/search/variant/cockpit controls changed the selected build identity.");
                }
                finally { dialog.Close(); }
            }, TimeSpan.FromSeconds(100));
        }
        finally { application.Shutdown(); }
        return selected ?? throw new Exception("Real UI selection did not complete.");
    }

    private static void CheckRealRunGuards(string checkout)
    {
        if (Process.GetProcessesByName("mw3").Length > 0)
            throw new InvalidOperationException("Guard blocked: mw3 process is running.");

        var pausePath = Path.Combine(checkout, "local", "p04", "pause");
        if (File.Exists(pausePath) || Directory.Exists(pausePath))
            throw new InvalidOperationException($"Guard blocked: pause marker exists at '{pausePath}'.");
        var sharedPause = Path.Combine(Path.GetDirectoryName(Path.GetFullPath(checkout))!, ".studio-pause");
        if (File.Exists(sharedPause) || Directory.Exists(sharedPause))
            throw new InvalidOperationException("Guard blocked: shared Studio pause marker exists.");
    }

    private static void CheckDefaultOffRefusals(string root)
    {
        Require(!DonorImportFeature.DefaultEnabled, "DonorImportFeature.DefaultEnabled must remain false.");
        Require(!DonorImportFeature.Enabled, "Default parent process must keep DonorImportFeature.Enabled == false.");

        var fakeRoot = Path.Combine(root, "never-read-install");
        var fakePaks = Path.Combine(fakeRoot, "MW5Mercs", "Content", "Paks");
        var fakeInstall = new DonorInstall(fakeRoot, fakePaks, DonorStore.Manual, "Authored install");

        ExpectThrows<InvalidOperationException>(
            () => Mw5DonorCatalog.Open(fakeInstall),
            "Default-off Mw5DonorCatalog.Open must refuse before reading disk.");

        ExpectThrows<InvalidOperationException>(
            () => _ = new Mw5PackageProvider(fakeInstall),
            "Default-off Mw5PackageProvider must refuse before reading disk.");

        var neverOutput = Path.Combine(root, "never-created-output");
        var fakeSelection = new Mw5DonorSelection(fakeRoot, "Game/Mechs/Generic/MDA.uasset", new string('a', 64), false);
        ExpectThrows<InvalidOperationException>(
            () => Mw5DonorExtractor.Extract(fakeSelection, neverOutput),
            "Default-off Mw5DonorExtractor.Extract must refuse before reading or creating output.");
        Require(!Directory.Exists(neverOutput),
            "Default-off Mw5DonorExtractor.Extract created output directory.");

        var disabledProject = MechProject.CreatePending(Path.Combine(root, "disabled-mw5-proj"), "disabledmw5");
        var settings = new ModStudioSettings(Path.Combine(root, "settings-disabled-mw5.json"));
        var bridgeCalls = 0;
        var fakeBridge = new BridgeClient("bridge.py", (_, _, _) =>
        {
            bridgeCalls++;
            throw new Exception("Disabled MW5 import reached bridge.");
        });
        ExpectThrows<InvalidOperationException>(
            () => DonorImportFlow.ImportAsync(disabledProject, fakeBridge, settings, new DonorImportOptions(fakeSelection.InstallRoot, Mw5Selection: fakeSelection)).GetAwaiter().GetResult(),
            "Default-off DonorImportFlow.ImportAsync(Mw5DonorSelection) must refuse.");
        Require(bridgeCalls == 0 && !Directory.Exists(Path.Combine(disabledProject.Folder, "donor")),
            "Disabled MW5 DonorImportFlow created files or invoked the bridge.");
    }

    private static void CheckPakV11PreflightValidatorTable()
    {
        CompressionMethod[] methods =
        [
            CompressionMethod.None,
            CompressionMethod.LZ4,
            CompressionMethod.Zstd
        ];

        // 1. Valid minimal index with: uncompressed entry, 1-block compressed entry,
        //    2-block compressed entry, and deletion sentinel (int.MinValue).
        var validEncoded = new MemoryStream();
        var offUncomp = (int)validEncoded.Position;
        WriteEncodedEntry(validEncoded, methodIndex: 0, encrypted: false, offset: 0, uncompressedSize: 128, compressedSize: 128, blockCount: 0, blockLengths: null);
        var offComp1 = (int)validEncoded.Position;
        WriteEncodedEntry(validEncoded, methodIndex: 1, encrypted: false, offset: 1024, uncompressedSize: 512, compressedSize: 200, blockCount: 1, blockLengths: null);
        var offComp2 = (int)validEncoded.Position;
        WriteEncodedEntry(validEncoded, methodIndex: 2, encrypted: false, offset: 4096, uncompressedSize: 1024, compressedSize: 300, blockCount: 2, blockLengths: [120u, 180u]);

        var validDir = BuildDirectoryIndex(
        [
            ("Game/Mechs", [
                ("Body.uasset", offUncomp),
                ("Skin.uasset", offComp1),
                ("Weapon.uasset", offComp2),
                ("Deleted.uasset", int.MinValue)
            ])
        ]);
        var validPrimary = BuildPrimaryIndex(
            mountPoint: "../../../",
            fileCount: 4,
            hasPathHash: false,
            hasFullDirectory: true,
            dirOffset: 16384,
            dirSize: validDir.Length,
            encodedBytes: validEncoded.ToArray(),
            nonEncodedCount: 0);

        var summary = Mw5PackageProvider.ValidatePakV11Index(
            validPrimary, validDir, pakFileLength: 65536, methods, "valid.pak");
        Require(summary.PrimaryFileCount == 4 && summary.DirectoryCount == 1
            && summary.ReferencedEntryCount == 3 && summary.DeletedEntryCount == 1
            && summary.TotalBlockCount == 3,
            $"Unexpected valid pak v11 summary: {summary}");

        // 2. Malformed counts
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", fileCount: -1, false, true, 16384, validDir.Length, validEncoded.ToArray(), 0),
            validDir, 65536, methods, "neg-filecount.pak"), "Negative fileCount must fail.");

        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", fileCount: 500_001, false, true, 16384, validDir.Length, validEncoded.ToArray(), 0),
            validDir, 65536, methods, "huge-filecount.pak"), "Oversized fileCount must fail.");

        ExpectThrows<NotSupportedException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", fileCount: 4, false, true, 16384, validDir.Length, validEncoded.ToArray(), nonEncodedCount: 1),
            validDir, 65536, methods, "nonencoded.pak"), "Unsupported nonEncodedCount>0 must fail.");

        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", fileCount: 4, false, true, 16384, validDir.Length, validEncoded.ToArray(), nonEncodedCount: -1),
            validDir, 65536, methods, "neg-nonencoded.pak"), "Negative nonEncodedCount must fail.");

        // Cumulative dirFileCount > primaryFileCount
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", fileCount: 1, false, true, 16384, validDir.Length, validEncoded.ToArray(), 0),
            validDir, 65536, methods, "cumul-exceeds.pak"), "Cumulative directory files > primaryFileCount must fail.");

        // 3. Malformed offsets
        var negOffDir = BuildDirectoryIndex([("Game", [("Bad.uasset", -1)])]);
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 1, false, true, 16384, negOffDir.Length, validEncoded.ToArray(), 0),
            negOffDir, 65536, methods, "neg-encoded-off.pak"), "Negative encodedOffset != int.MinValue must fail.");

        var oobOffDir = BuildDirectoryIndex([("Game", [("Oob.uasset", validEncoded.ToArray().Length)])]);
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 1, false, true, 16384, oobOffDir.Length, validEncoded.ToArray(), 0),
            oobOffDir, 65536, methods, "oob-encoded-off.pak"), "encodedOffset >= encodedLength must fail.");

        // Pak extent exceeded by member header + payload
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            validPrimary, validDir, pakFileLength: 4096 + 57 + 4 + 32 + 299, methods, "pak-extent.pak"),
            "Entry exceeding pak extent must fail.");

        // 4. Encrypted flag (bit 22) must stop even when unselected
        var encBuf = new MemoryStream();
        WriteEncodedEntry(encBuf, methodIndex: 0, encrypted: true, offset: 0, uncompressedSize: 64, compressedSize: 64, blockCount: 0, blockLengths: null);
        var encDir = BuildDirectoryIndex([("Game", [("Secret.uasset", 0)])]);
        ExpectThrows<NotSupportedException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 1, false, true, 16384, encDir.Length, encBuf.ToArray(), 0),
            encDir, 65536, methods, "encrypted.pak"), "Encrypted entry bit 22 must stop.");

        // 5. Invalid method/block combinations
        var noneWithBlocks = new MemoryStream();
        WriteEncodedEntry(noneWithBlocks, methodIndex: 0, encrypted: false, offset: 0, uncompressedSize: 64, compressedSize: 64, blockCount: 1, blockLengths: null);
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 1, false, true, 16384, encDir.Length, noneWithBlocks.ToArray(), 0),
            encDir, 65536, methods, "none-blocks.pak"), "Method None with blocks must fail.");

        var compZeroBlocks = new MemoryStream();
        WriteEncodedEntry(compZeroBlocks, methodIndex: 1, encrypted: false, offset: 0, uncompressedSize: 64, compressedSize: 32, blockCount: 0, blockLengths: null);
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 1, false, true, 16384, encDir.Length, compZeroBlocks.ToArray(), 0),
            encDir, 65536, methods, "comp-zero-blocks.pak"), "Compressed entry with 0 blocks must fail.");

        var compZeroChunk = new MemoryStream();
        WriteEncodedEntry(compZeroChunk, methodIndex: 1, encrypted: false, offset: 0, uncompressedSize: 64, compressedSize: 32, blockCount: 2, blockLengths: [32u, 0u]);
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 1, false, true, 16384, encDir.Length, compZeroChunk.ToArray(), 0),
            encDir, 65536, methods, "zero-chunk.pak"), "Compressed entry with zero-length chunk must fail.");

        var badMethod = new MemoryStream();
        WriteEncodedEntry(badMethod, methodIndex: 9, encrypted: false, offset: 0, uncompressedSize: 64, compressedSize: 32, blockCount: 1, blockLengths: null);
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 1, false, true, 16384, encDir.Length, badMethod.ToArray(), 0),
            encDir, 65536, methods, "bad-method.pak"), "Out-of-range method index must fail.");

        // Single-entry blockCount > 16384
        var tooManyBlocks = new MemoryStream();
        WriteEncodedEntry(tooManyBlocks, methodIndex: 1, encrypted: false, offset: 0, uncompressedSize: 64, compressedSize: 16385, blockCount: 16385, blockLengths: Enumerable.Repeat(1u, 16385).ToArray());
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 1, false, true, 16384, encDir.Length, tooManyBlocks.ToArray(), 0),
            encDir, 10_000_000, methods, "too-many-blocks.pak"), "blockCount > 16384 must fail.");

        // Aggregate blockCount > 500_000 across 32 entries sharing a 16000-block encoded record
        var bigBlockEntry = new MemoryStream();
        WriteEncodedEntry(bigBlockEntry, methodIndex: 1, encrypted: false, offset: 0, uncompressedSize: 16000, compressedSize: 16000, blockCount: 16000, blockLengths: Enumerable.Repeat(1u, 16000).ToArray());
        var aggFiles = Enumerable.Range(0, 32).Select(i => ($"File_{i}.uasset", 0)).ToArray();
        var aggDir = BuildDirectoryIndex([("Game", aggFiles)]);
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 32, false, true, 1_000_000, aggDir.Length, bigBlockEntry.ToArray(), 0),
            aggDir, 10_000_000, methods, "agg-blocks.pak"), "Aggregate blockCount > 500000 must fail.");

        // 6. Short / truncated records and trailing bytes
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            validPrimary.AsSpan(0, validPrimary.Length - 2), validDir, 65536, methods, "short-primary.pak"),
            "Truncated primary index must fail.");

        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            [.. validPrimary, 0x00], validDir, 65536, methods, "trailing-primary.pak"),
            "Trailing primary bytes must fail.");

        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            validPrimary, validDir.AsSpan(0, validDir.Length - 1), 65536, methods, "short-dir.pak"),
            "Truncated directory index must fail.");

        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            validPrimary, [.. validDir, 0x00], 65536, methods, "trailing-dir.pak"),
            "Trailing directory bytes must fail.");

        // 7. Duplicate case & escape paths
        var dupCaseDir = BuildDirectoryIndex([("Game", [("Body.uasset", offUncomp), ("body.uasset", offUncomp)])]);
        ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
            BuildPrimaryIndex("../../../", 2, false, true, 16384, dupCaseDir.Length, validEncoded.ToArray(), 0),
            dupCaseDir, 65536, methods, "dup-case.pak"), "Duplicate case-insensitive path must fail.");

        foreach (var badDir in new[] { "../escape", "Game/../escape", "Game\\Sub", "C:/Game" })
        {
            var escDir = BuildDirectoryIndex([(badDir, [("Body.uasset", offUncomp)])]);
            ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
                BuildPrimaryIndex("../../../", 1, false, true, 16384, escDir.Length, validEncoded.ToArray(), 0),
                escDir, 65536, methods, "escape-dir.pak"), $"Escape directory '{badDir}' must fail.");
        }

        foreach (var badFile in new[] { "..", "sub/file.uasset", "sub\\file.uasset", "" })
        {
            var escFileDir = BuildDirectoryIndex([("Game", [(badFile, offUncomp)])]);
            ExpectThrows<InvalidDataException>(() => Mw5PackageProvider.ValidatePakV11Index(
                BuildPrimaryIndex("../../../", 1, false, true, 16384, escFileDir.Length, validEncoded.ToArray(), 0),
                escFileDir, 65536, methods, "escape-file.pak"), $"Unsafe file name '{badFile}' must fail.");
        }
    }

    private static void CheckOfflineCodecRefusals()
    {
        foreach (var okCodec in new[] { CompressionMethod.None, CompressionMethod.Gzip, CompressionMethod.LZ4, CompressionMethod.Zstd })
            Mw5PackageProvider.ValidateCompressionMethod(okCodec, "Game/Mechs/Body.uasset");

        ExpectThrows<NotSupportedException>(
            () => Mw5PackageProvider.ValidateCompressionMethod(CompressionMethod.Oodle, "Game/Mechs/Body.uasset"),
            "Offline Oodle codec must be refused.");

        ExpectThrows<NotSupportedException>(
            () => Mw5PackageProvider.ValidateCompressionMethod(CompressionMethod.Zlib, "Game/Mechs/Body.uasset"),
            "Offline Zlib codec must be refused.");
    }

    private static void CheckTopDirectoryPakBounds(string root)
    {
        // Top-directory-only enumeration ignores nested subdirectories.
        var nestedRoot = Path.Combine(root, "nested");
        var nestedPaks = Path.Combine(nestedRoot, "MW5Mercs", "Content", "Paks");
        var nestedSub = Path.Combine(nestedPaks, "Mods");
        Directory.CreateDirectory(nestedSub);
        File.WriteAllBytes(Path.Combine(nestedPaks, "base.pak"), []);
        File.WriteAllBytes(Path.Combine(nestedSub, "mod_ignored.pak"), []);
        var found = Mw5PackageProvider.EnumerateQualifiedPakPaths(nestedRoot, nestedPaks, CancellationToken.None);
        Require(found.Count == 1 && Path.GetFileName(found[0]) == "base.pak",
            "Pak enumeration must inspect top directory only.");

        // IoStore container (.utoc) refused.
        var ioRoot = Path.Combine(root, "iostore");
        var ioPaks = Path.Combine(ioRoot, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(ioPaks);
        File.WriteAllBytes(Path.Combine(ioPaks, "global.utoc"), []);
        ExpectThrows<NotSupportedException>(
            () => Mw5PackageProvider.EnumerateQualifiedPakPaths(ioRoot, ioPaks, CancellationToken.None),
            "IoStore .utoc layout must be refused.");

        // >256 .pak files refused.
        var overPakRoot = Path.Combine(root, "over-256-paks");
        var overPakDir = Path.Combine(overPakRoot, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(overPakDir);
        for (var i = 0; i < 257; i++)
            File.WriteAllBytes(Path.Combine(overPakDir, $"p{i:D3}.pak"), []);
        ExpectThrows<InvalidDataException>(
            () => Mw5PackageProvider.EnumerateQualifiedPakPaths(overPakRoot, overPakDir, CancellationToken.None),
            "More than 256 .pak files must be refused.");

        // >1024 files in pak dir refused.
        var overFileRoot = Path.Combine(root, "over-1024-files");
        var overFileDir = Path.Combine(overFileRoot, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(overFileDir);
        for (var i = 0; i < 1025; i++)
            File.WriteAllBytes(Path.Combine(overFileDir, $"f{i:D4}.txt"), []);
        ExpectThrows<InvalidDataException>(
            () => Mw5PackageProvider.EnumerateQualifiedPakPaths(overFileRoot, overFileDir, CancellationToken.None),
            "More than 1024 files in pak directory must be refused.");
    }

    private static void CheckReceiptAndReadOnlySnapshot(string root)
    {
        // Verify a read-only install directory is never mutated on refused open.
        var installRoot = Path.Combine(root, "wrong-ue-install");
        var paksDir = Path.Combine(installRoot, "MW5Mercs", "Content", "Paks");
        var binDir = Path.Combine(installRoot, "MW5Mercs", "Binaries", "Win64");
        Directory.CreateDirectory(paksDir);
        Directory.CreateDirectory(binDir);
        var receiptPath = Path.Combine(binDir, "MechWarrior-Win64-Shipping.target");
        File.WriteAllText(receiptPath, """{"Version":{"MajorVersion":4,"MinorVersion":27,"PatchVersion":0}}""");
        Mw5DiscoveryChecks.WriteSyntheticUnrealPak(Path.Combine(paksDir, "stub.pak"), 11);

        var beforeSnapshot = SnapshotDirectory(installRoot);
        var install = new DonorInstall(installRoot, paksDir, DonorStore.Manual, "Authored install");
        if (DonorImportFeature.Enabled)
            ExpectThrows<NotSupportedException>(() => _ = new Mw5PackageProvider(install),
                "Enabled provider must reject the actual UE4.27 receipt before pak decode.");
        else
            ExpectThrows<InvalidOperationException>(() => _ = new Mw5PackageProvider(install), "Disabled provider must fail.");
        var afterSnapshot = SnapshotDirectory(installRoot);
        Require(beforeSnapshot.SequenceEqual(afterSnapshot), "Refused provider open mutated donor install files.");
    }

    private static void CheckNeutralGlbWriterBoundaries(string root)
    {
        Directory.CreateDirectory(root);

        Mw5NeutralVertex MakeVert(float x, float y, float z, ushort j0 = 0, float w0 = 1f) =>
            new(new Vector3(x, y, z), Vector3.UnitZ, Vector2.Zero, j0, 0, 0, 0, w0, 0, 0, 0);

        Mw5NeutralPrimitive ValidPrim(int matIdx = 0, ushort j0 = 0, float w0 = 1f) =>
            new("tri", matIdx, [MakeVert(0, 0, 0, j0, w0), MakeVert(1, 0, 0, j0, w0), MakeVert(0, 1, 0, j0, w0)], [0u, 1u, 2u]);

        Mw5NeutralMaterial ValidMat() =>
            new("mat_hull", "slot_hull", "MI_Hull", null, null, [], null, []);

        Mw5NeutralJoint ValidJoint(string name, int parent) =>
            new(name, parent, Vector3.Zero, Quaternion.Identity, Vector3.One);

        var sharedImagePath = Path.Combine(root, "shared-images.glb");
        var sharedImages = Mw5NeutralGlb.Write(new Mw5NeutralScene(
            "shared_images", [ValidJoint("root", -1)], [], [ValidMat()],
            [new Mw5NeutralImage("first", "mat_hull", "other", "MaskA", Raw1PxAlbedoPng),
             new Mw5NeutralImage("second", "mat_hull", "other", "MaskB", Raw1PxAlbedoPng.ToArray())],
            [ValidPrim()], []), sharedImagePath);
        var sharedBytes = File.ReadAllBytes(sharedImagePath);
        var jsonLength = BinaryPrimitives.ReadInt32LittleEndian(sharedBytes.AsSpan(12, 4));
        var sharedDoc = JsonNode.Parse(sharedBytes.AsSpan(20, jsonLength))!.AsObject();
        Require(sharedDoc["images"]![0]!["bufferView"]!.GetValue<int>()
            == sharedDoc["images"]![1]!["bufferView"]!.GetValue<int>(),
            "Identical PNG bytes must share one BIN view without merging image ownership.");
        Require(sharedImages.TextureBindings.Count == 2
            && sharedImages.TextureBindings[0].Image != sharedImages.TextureBindings[1].Image,
            "Shared pixels must retain distinct material-parameter bindings.");

        var caseIdx = 0;
        void ExpectGlbRefusal(string label, Mw5NeutralScene scene)
        {
            var outPath = Path.Combine(root, $"bad_{++caseIdx}_{label}.glb");
            ExpectThrows<InvalidDataException>(() => Mw5NeutralGlb.Write(scene, outPath),
                $"Mw5NeutralGlb.Write accepted invalid scene: {label}");
            Require(!File.Exists(outPath), $"Refused Mw5NeutralGlb.Write left file behind: {label}");
        }

        // Joint cycle
        ExpectGlbRefusal("joint-cycle", new Mw5NeutralScene(
            "cycle",
            [ValidJoint("a", 1), ValidJoint("b", 0)],
            [], [ValidMat()], [], [ValidPrim()], []));

        // Self-parent joint
        ExpectGlbRefusal("self-parent", new Mw5NeutralScene(
            "self",
            [ValidJoint("a", 0)],
            [], [ValidMat()], [], [ValidPrim()], []));

        // Missing / out-of-range parent joint
        ExpectGlbRefusal("missing-parent", new Mw5NeutralScene(
            "missing_parent",
            [ValidJoint("a", 5)],
            [], [ValidMat()], [], [ValidPrim()], []));

        // Non-finite geometry (position, normal, UV, joint transform)
        ExpectGlbRefusal("nan-pos", new Mw5NeutralScene(
            "nan_pos",
            [ValidJoint("root", -1)],
            [], [ValidMat()], [],
            [new Mw5NeutralPrimitive("p", 0, [MakeVert(float.NaN, 0, 0), MakeVert(1, 0, 0), MakeVert(0, 1, 0)], [0u, 1u, 2u])],
            []));

        ExpectGlbRefusal("inf-normal", new Mw5NeutralScene(
            "inf_norm",
            [ValidJoint("root", -1)],
            [], [ValidMat()], [],
            [new Mw5NeutralPrimitive("p", 0,
                [new Mw5NeutralVertex(Vector3.Zero, new Vector3(float.PositiveInfinity, 0, 0), Vector2.Zero, 0, 0, 0, 0, 1, 0, 0, 0),
                 MakeVert(1, 0, 0), MakeVert(0, 1, 0)], [0u, 1u, 2u])],
            []));

        // Non-finite skin weight & out-of-range joint index
        ExpectGlbRefusal("nan-weight", new Mw5NeutralScene(
            "nan_w",
            [ValidJoint("root", -1)],
            [], [ValidMat()], [], [ValidPrim(0, j0: 0, w0: float.NaN)], []));

        ExpectGlbRefusal("oob-joint-idx", new Mw5NeutralScene(
            "oob_j",
            [ValidJoint("root", -1)],
            [], [ValidMat()], [], [ValidPrim(0, j0: 4, w0: 1f)], []));

        // Material / image / socket / rigid mismatch
        ExpectGlbRefusal("oob-material", new Mw5NeutralScene(
            "oob_mat",
            [ValidJoint("root", -1)],
            [], [ValidMat()], [], [ValidPrim(matIdx: 3)], []));

        ExpectGlbRefusal("empty-image", new Mw5NeutralScene(
            "empty_img",
            [ValidJoint("root", -1)],
            [], [ValidMat()], [new Mw5NeutralImage("img", "mat_hull", "base-color", "BaseColor", [])],
            [ValidPrim()], []));

        ExpectGlbRefusal("oob-socket-parent", new Mw5NeutralScene(
            "oob_sock",
            [ValidJoint("root", -1)],
            [new Mw5NeutralSocket("sock", 9, Vector3.Zero, Quaternion.Identity, Vector3.One)],
            [ValidMat()], [], [ValidPrim()], []));

        // Oversized counts using O(1)-memory RepeatedCountList<T> (no huge allocations)
        ExpectGlbRefusal("oversized-joints", new Mw5NeutralScene(
            "big_joints",
            new RepeatedCountList<Mw5NeutralJoint>(Mw5NeutralGlb.MaxJoints + 1, ValidJoint("j", -1)),
            [], [ValidMat()], [], [ValidPrim()], []));

        ExpectGlbRefusal("oversized-sockets", new Mw5NeutralScene(
            "big_sockets",
            [ValidJoint("root", -1)],
            new RepeatedCountList<Mw5NeutralSocket>(Mw5NeutralGlb.MaxSockets + 1, new Mw5NeutralSocket("s", 0, Vector3.Zero, Quaternion.Identity, Vector3.One)),
            [ValidMat()], [], [ValidPrim()], []));

        ExpectGlbRefusal("oversized-images", new Mw5NeutralScene(
            "big_images",
            [ValidJoint("root", -1)],
            [], [ValidMat()],
            new RepeatedCountList<Mw5NeutralImage>(Mw5NeutralGlb.MaxImages + 1, new Mw5NeutralImage("i", "mat_hull", "other", "P", Raw1PxAlbedoPng)),
            [ValidPrim()], []));

        ExpectGlbRefusal("oversized-materials", new Mw5NeutralScene(
            "big_mats",
            [ValidJoint("root", -1)],
            [],
            new RepeatedCountList<Mw5NeutralMaterial>(Mw5NeutralGlb.MaxMaterials + 1, ValidMat()),
            [], [ValidPrim()], []));

        ExpectGlbRefusal("oversized-triangles", new Mw5NeutralScene(
            "big_tris",
            [ValidJoint("root", -1)],
            [], [ValidMat()], [],
            [new Mw5NeutralPrimitive("huge", 0, [MakeVert(0, 0, 0), MakeVert(1, 0, 0), MakeVert(0, 1, 0)],
                new RepeatedCountList<uint>((Mw5NeutralGlb.MaxTriangles + 1) * 3, 0u))],
            []));
    }

    private static void CheckAuthoredMw5Fixtures(string checkout)
    {
        var depsPath = Path.Combine(checkout, "tests", "fixtures", "donor-import", "mw5", "dependencies.json");
        Require(File.Exists(depsPath), $"Missing authored fixture: {depsPath}");
        var doc = JsonNode.Parse(File.ReadAllText(depsPath))!.AsObject();
        var variants = doc["variants"]!.AsArray();
        var assets = doc["assets"]!.AsObject();

        var variantById = new Dictionary<string, JsonObject>(StringComparer.OrdinalIgnoreCase);
        foreach (var node in variants)
        {
            var v = node!.AsObject();
            variantById[v["id"]!.GetValue<string>()] = v;
        }

        // Verify missing variant queries do not resolve.
        foreach (var missingQuery in doc["missing_variant_queries"]!.AsArray())
        {
            var q = missingQuery!.GetValue<string>();
            var catalogVariants = variantById.Values.Select(value => new Mw5DonorVariant(
                value["chassis"]!.GetValue<string>(), value["variant"]!.GetValue<string>(),
                value["id"]!.GetValue<string>(), false, null)).ToArray();
            ExpectThrows<KeyNotFoundException>(() => Mw5DonorCatalog.RequireVariant(catalogVariants, q),
                $"Missing variant query '{q}' unexpectedly resolved.");
        }

        // Validate every variant's dependency DAG against its declared expectation.
        foreach (var v in variantById.Values)
        {
            var rootAsset = v["root"]!.GetValue<string>();
            var expect = v["expect"]!.GetValue<string>();
            var status = ValidateDependencyGraph(rootAsset, assets);
            Require(status == expect,
                $"Variant '{v["id"]}' expected dependency status '{expect}', got '{status}'.");
        }

        var gltfPath = Path.Combine(checkout, "tests", "fixtures", "donor-import", "mw5", "neutral-authored.gltf");
        Require(File.Exists(gltfPath), $"Missing authored fixture: {gltfPath}");
        var gltf = JsonNode.Parse(File.ReadAllText(gltfPath))!.AsObject();
        Require(gltf["asset"]?["version"]?.GetValue<string>() == "2.0",
            "neutral-authored.gltf must be glTF 2.0.");
        Require(gltf["skins"]?.AsArray().Count == 1 && gltf["nodes"]?.AsArray().Count >= 5,
            "neutral-authored.gltf must contain authored joints, socket, skinned mesh, and rigid attachment.");
    }

    private static string ValidateDependencyGraph(string rootAsset, JsonObject assets)
    {
        try
        {
            Mw5DonorExtractor.ResolveDependencyOrder(rootAsset, id => id, id =>
                (assets[id] ?? throw new FileNotFoundException("Missing authored dependency: " + id))
                    ["dependencies"]!.AsArray().Select(dep => dep!.GetValue<string>()));
            return "valid";
        }
        catch (InvalidDataException error) when (error.Message.Contains("cycle", StringComparison.Ordinal))
        { return "cycle"; }
        catch (FileNotFoundException) { return "missing_dependency"; }
    }

    private static async Task RunEnabledWpfAsync(string root, string checkout)
    {
        Require(DonorImportFeature.Enabled, "Child probe must run with CORE_CRITICAL_STUDIO_DONOR_IMPORT=1.");

        var layout = ModStudioLayout.Discover(checkout);
        Require(!layout.IsInstalled, "Source-mode checkout discovery must stay unblocked when flag=1.");

        var settings = new ModStudioSettings(Path.Combine(root, "settings.json"));

        // 1. Instantiate actual DonorImportWindow (no Show/ShowDialog/graphics device)
        //    and verify P03 file default + MW5 picker/cockpit controls exist without starting real discovery.
        var dialog = new DonorImportWindow(settings);
        try
        {
            Require(dialog.SourcePathBox is not null
                && dialog.BlenderHint is not null
                && dialog.ImportConfirmButton is not null
                && dialog.ErrorMessage is not null,
                "Existing P03 DonorImportWindow controls must be preserved.");

            Require(dialog.SourceKindPicker.SelectedIndex == 0,
                "DonorImportWindow must default to file source mode.");
            Require(dialog.SourceKindPicker.Items.OfType<ComboBoxItem>().Any(item =>
                string.Equals(item.Tag as string, "mw5", StringComparison.Ordinal) && item.IsEnabled),
                "The enabled dialog must offer MW5 install mode.");
            Require(dialog.IncludeCockpitCheckBox is not null && !dialog.IncludeCockpitCheckBox.IsEnabled,
                "Cockpit choice must wait for an explicitly selected variant.");
        }
        finally
        {
            dialog.Close();
        }

        // A project inside a donor install must fail before even creating scratch files.
        var authoredInstall = Path.Combine(root, "overlap-install");
        var authoredPaks = Path.Combine(authoredInstall, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(authoredPaks);
        Mw5DiscoveryChecks.WriteSyntheticUnrealPak(Path.Combine(authoredPaks, "authored.pak"), 11);
        var overlapping = MechProject.CreatePending(Path.Combine(authoredInstall, "project"), "overlap");
        var overlapSnapshot = SnapshotDirectory(authoredInstall);
        var forbiddenBridge = new BridgeClient("unused.py", (_, _, _) =>
            throw new Exception("Install-overlap refusal reached the bridge."));
        try
        {
            await DonorImportFlow.ImportAsync(overlapping, forbiddenBridge, settings,
                new DonorImportOptions(authoredInstall, Mw5Selection:
                    new Mw5DonorSelection(authoredInstall, "authored", new string('a', 64), false)));
            throw new Exception("Project/install overlap was admitted.");
        }
        catch (InvalidOperationException error) when (error.Message ==
            "The project must be outside the read-only MW5 install.") { }
        Require(SnapshotDirectory(authoredInstall).SequenceEqual(overlapSnapshot),
            "Install overlap changed authored install files.");

        // 2. Write real authored exterior.glb + cockpit.glb via Mw5NeutralGlb.Write,
        //    send to actual Python bridge donor-import (source_kind="mw5"),
        //    attach to pending project, load via DonorImportFlow.LoadExisting,
        //    save/reopen, and verify cockpit tamper rejection preserves prior project.
        var neutralDir = Path.Combine(root, "mw5-neutral");
        Directory.CreateDirectory(neutralDir);

        var exteriorScene = BuildAuthoredExteriorScene();
        var exteriorGlbPath = Path.Combine(neutralDir, "exterior.glb");
        var exteriorResult = Mw5NeutralGlb.Write(exteriorScene, exteriorGlbPath);

        var cockpitScene = BuildAuthoredCockpitScene();
        var cockpitGlbPath = Path.Combine(neutralDir, "cockpit.glb");
        var cockpitResult = Mw5NeutralGlb.Write(cockpitScene, cockpitGlbPath);

        var neutralJsonPath = Path.Combine(neutralDir, "neutral.json");
        WriteAuthoredNeutralJson(neutralJsonPath, exteriorResult, cockpitResult);

        var projectFolder = Path.Combine(root, "mw5-authored-proj");
        var project = MechProject.CreatePending(projectFolder, "genericalpha", layout.InstallRoot);
        var runOutDir = Path.Combine(projectFolder, "donor", "import-001");
        var reqPath = Path.Combine(root, "mw5-bridge-request.json");
        File.WriteAllText(reqPath, new JsonObject
        {
            ["version"] = 1,
            ["source_kind"] = "mw5",
            ["input"] = neutralJsonPath,
            ["output"] = runOutDir
        }.ToJsonString());

        var bridge = new BridgeClient(layout);
        var response = await bridge.ImportDonorAsync(reqPath);
        Require(response["ok"]?.GetValue<bool>() == true,
            $"Python bridge MW5 donor-import failed: {response.ToJsonString()}");

        var importJsonPath = Path.Combine(runOutDir, "donor-import.json");
        Require(File.Exists(importJsonPath), "Bridge did not write donor-import.json.");
        var importBytes = File.ReadAllBytes(importJsonPath);
        var importSha = Convert.ToHexString(SHA256.HashData(importBytes)).ToLowerInvariant();

        project.Fit!["donor_import"] = new JsonObject
        {
            ["path"] = "donor/import-001/donor-import.json",
            ["sha256"] = importSha
        };
        project.Save();

        var loaded = DonorImportFlow.LoadExisting(project)
            ?? throw new Exception("DonorImportFlow.LoadExisting returned null for valid MW5 import.");

        Require(loaded.Summary.RunId == "import-001", "Expected run import-001.");
        Require(loaded.Summary.HasRig, "Authored MW5 exterior must report a rig.");
        Require(loaded.Summary.JointCount == 2, $"Expected 2 joints, got {loaded.Summary.JointCount}.");
        Require(loaded.Summary.SocketCount == 1, $"Expected 1 weapon socket, got {loaded.Summary.SocketCount}.");
        Require(loaded.Summary.TriangleCount >= 2, $"Expected >=2 triangles (skinned + rigid), got {loaded.Summary.TriangleCount}.");

        // Verify material/texture ownership and cockpit digest in donor-import.json.
        var importDoc = JsonNode.Parse(importBytes)!.AsObject();
        Require(importDoc["source_kind"]?.GetValue<string>() == "mw5", "source_kind must be mw5.");
        var cockpitNode = importDoc["cockpit"] as JsonObject;
        Require(cockpitNode is not null
            && cockpitNode["path"]?.GetValue<string>() == "cockpit.glb"
            && (cockpitNode["sha256"]?.GetValue<string>()?.Length ?? 0) == 64,
            "Cockpit report/digest must be recorded in donor-import.json.");
        var texturesObj = importDoc["textures"] as JsonObject;
        Require(texturesObj is not null && texturesObj.Count >= 2,
            "Material texture ownership (base-color + normal) must be recorded.");

        // The carried scalar/vector parameters must survive into the published
        // run's GLB material extras (the Python import injects the schema-checked
        // inventory values next to the raw texture parameters).
        var runExtBytes = File.ReadAllBytes(Path.Combine(runOutDir, "exterior.glb"));
        var runJsonLen = BinaryPrimitives.ReadInt32LittleEndian(runExtBytes.AsSpan(12, 4));
        var runGlb = JsonNode.Parse(runExtBytes.AsSpan(20, runJsonLen))!.AsObject();
        var hullExtras = runGlb["materials"]!.AsArray()
            .Single(m => m!["name"]!.GetValue<string>() == "mat_hull")!["extras"]!.AsObject();
        Require(hullExtras["vectorParameters"]!.AsArray()
                .Any(p => p!["name"]!.GetValue<string>() == "PrimaryColor"),
            "Carried vector parameter must survive into the published GLB material extras.");
        Require(hullExtras["scalarParameters"]!.AsArray()
                .Any(p => p!["name"]!.GetValue<string>() == "WearAmount"),
            "Carried scalar parameter must survive into the published GLB material extras.");

        // Save and reopen cleanly.
        var reopened = MechProject.Open(projectFolder, layout.InstallRoot);
        var reloaded = DonorImportFlow.LoadExisting(reopened)
            ?? throw new Exception("Reopened MW5 project failed LoadExisting.");
        Require(reloaded.Summary.JointCount == 2 && reloaded.Summary.SocketCount == 1
            && reloaded.Summary.TriangleCount == loaded.Summary.TriangleCount,
            "Reopened MW5 project did not preserve summary counts.");

        // Tamper cockpit.glb and confirm refusal while prior project files remain intact.
        var fitPath = Path.Combine(projectFolder, "fit.json");
        var fitBytesBefore = File.ReadAllBytes(fitPath);
        var extPath = Path.Combine(runOutDir, "exterior.glb");
        var extBytesBefore = File.ReadAllBytes(extPath);
        var runCockpitPath = Path.Combine(runOutDir, "cockpit.glb");
        var origCockpitBytes = File.ReadAllBytes(runCockpitPath);

        var tamperedCockpit = (byte[])origCockpitBytes.Clone();
        tamperedCockpit[^1] ^= 0xFF;
        File.WriteAllBytes(runCockpitPath, tamperedCockpit);

        ExpectThrows<InvalidDataException>(
            () => DonorImportFlow.LoadExisting(reopened),
            "Tampered cockpit.glb must be rejected by DonorImportFlow.LoadExisting.");

        Require(File.ReadAllBytes(fitPath).SequenceEqual(fitBytesBefore)
            && File.ReadAllBytes(importJsonPath).SequenceEqual(importBytes)
            && File.ReadAllBytes(extPath).SequenceEqual(extBytesBefore),
            "Cockpit tamper refusal must leave prior project files intact.");

        // Restore cockpit.glb and confirm clean reload again.
        File.WriteAllBytes(runCockpitPath, origCockpitBytes);
        Require(DonorImportFlow.LoadExisting(reopened) is not null,
            "Restored cockpit.glb failed clean reload.");
    }

    private static Mw5NeutralScene BuildAuthoredExteriorScene()
    {
        var joints = new[]
        {
            new Mw5NeutralJoint("pelvis", -1, Vector3.Zero, Quaternion.Identity, Vector3.One),
            new Mw5NeutralJoint("torso", 0, new Vector3(0f, 1f, 0f), Quaternion.Identity, Vector3.One)
        };
        var sockets = new[]
        {
            new Mw5NeutralSocket("weapon_socket_left", 1, new Vector3(-0.5f, 0.25f, 0f), Quaternion.Identity, Vector3.One)
        };
        var images = new[]
        {
            new Mw5NeutralImage("hull_albedo", "mat_hull", "base-color", "BaseColor", Raw1PxAlbedoPng),
            new Mw5NeutralImage("hull_normal", "mat_hull", "normal", "NormalMap", Raw1PxNormalPng)
        };
        var materials = new[]
        {
            new Mw5NeutralMaterial(
                "mat_hull",
                "slot_hull",
                "MI_AuthoredHull",
                BaseColorImageIndex: 0,
                NormalImageIndex: 1,
                TextureParameters:
                [
                    ("BaseColor", 0, "base-color"),
                    ("NormalMap", 1, "normal")
                ],
                Note: null,
                Parameters:
                [
                    new Mw5MaterialParameter("PrimaryColor", "vector", new[] { 0.1, 0.2, 0.3, 1.0 }),
                    new Mw5MaterialParameter("WearAmount", "scalar", new[] { 0.5 })
                ])
        };
        var skinnedPrims = new[]
        {
            new Mw5NeutralPrimitive(
                "body_mesh",
                MaterialIndex: 0,
                Vertices:
                [
                    new Mw5NeutralVertex(new Vector3(0, 0, 0), Vector3.UnitZ, new Vector2(0, 0), 0, 0, 0, 0, 1, 0, 0, 0),
                    new Mw5NeutralVertex(new Vector3(1, 0, 0), Vector3.UnitZ, new Vector2(1, 0), 1, 0, 0, 0, 1, 0, 0, 0),
                    new Mw5NeutralVertex(new Vector3(0, 1, 0), Vector3.UnitZ, new Vector2(0, 1), 1, 0, 0, 0, 1, 0, 0, 0)
                ],
                Indices: [0u, 1u, 2u])
        };
        var rigidAttachments = new[]
        {
            new Mw5RigidMeshAttachment(
                "rigid_pod",
                ParentJointIndex: 1,
                LocalPosition: new Vector3(0.5f, 0.25f, 0f),
                LocalRotation: Quaternion.Identity,
                LocalScale: Vector3.One,
                Primitives:
                [
                    new Mw5NeutralPrimitive(
                        "rigid_pod_mesh",
                        MaterialIndex: 0,
                        Vertices:
                        [
                            new Mw5NeutralVertex(new Vector3(0, 0, 0), Vector3.UnitZ, new Vector2(0, 0), 0, 0, 0, 0, 1, 0, 0, 0),
                            new Mw5NeutralVertex(new Vector3(0.5f, 0, 0), Vector3.UnitZ, new Vector2(1, 0), 0, 0, 0, 0, 1, 0, 0, 0),
                            new Mw5NeutralVertex(new Vector3(0, 0.5f, 0), Vector3.UnitZ, new Vector2(0, 1), 0, 0, 0, 0, 1, 0, 0, 0)
                        ],
                        Indices: [0u, 1u, 2u])
                ])
        };

        return new Mw5NeutralScene(
            "generic_alpha_v1",
            joints,
            sockets,
            materials,
            images,
            skinnedPrims,
            rigidAttachments);
    }

    private static Mw5NeutralScene BuildAuthoredCockpitScene()
    {
        var joints = new[]
        {
            new Mw5NeutralJoint("cockpit_root", -1, Vector3.Zero, Quaternion.Identity, Vector3.One)
        };
        var materials = new[]
        {
            new Mw5NeutralMaterial("mat_cockpit", "slot_cockpit", "MI_AuthoredCockpit", null, null, [], null, [])
        };
        var prims = new[]
        {
            new Mw5NeutralPrimitive(
                "cockpit_shell",
                MaterialIndex: 0,
                Vertices:
                [
                    new Mw5NeutralVertex(new Vector3(0, 0, 0), Vector3.UnitZ, new Vector2(0, 0), 0, 0, 0, 0, 1, 0, 0, 0),
                    new Mw5NeutralVertex(new Vector3(0.4f, 0, 0), Vector3.UnitZ, new Vector2(1, 0), 0, 0, 0, 0, 1, 0, 0, 0),
                    new Mw5NeutralVertex(new Vector3(0, 0.4f, 0), Vector3.UnitZ, new Vector2(0, 1), 0, 0, 0, 0, 1, 0, 0, 0)
                ],
                Indices: [0u, 1u, 2u])
        };

        return new Mw5NeutralScene("generic_alpha_v1_cockpit", joints, [], materials, [], prims, []);
    }

    private static void WriteAuthoredNeutralJson(
        string path,
        Mw5GlbWriteResult exterior,
        Mw5GlbWriteResult cockpit)
    {
        var extBindings = new JsonArray();
        foreach (var b in exterior.TextureBindings)
        {
            extBindings.Add(new JsonObject
            {
                ["image"] = b.Image,
                ["material"] = b.Material,
                ["role"] = b.Role
            });
        }

        var root = new JsonObject
        {
            ["version"] = 1,
            ["identity"] = new JsonObject
            {
                ["game"] = "mw5",
                ["build"] = "4.26.2 | generic_alpha/v1 | " + new string('a', 64),
                ["edition"] = null
            },
            ["exterior"] = new JsonObject
            {
                ["path"] = "exterior.glb",
                ["sha256"] = exterior.Sha256,
                ["bytes"] = exterior.Bytes
            },
            ["cockpit"] = new JsonObject
            {
                ["path"] = "cockpit.glb",
                ["sha256"] = cockpit.Sha256,
                ["bytes"] = cockpit.Bytes
            },
            ["indices"] = new JsonObject
            {
                ["pak_000_primary"] = new JsonObject
                {
                    ["path"] = "MW5Mercs/Content/Paks/authored.pak#primary",
                    ["sha256"] = new string('b', 64),
                    ["bytes"] = 64
                }
            },
            ["members"] = new JsonObject
            {
                ["member_0001"] = new JsonObject
                {
                    ["path"] = "Game/Mechs/GenericAlpha/Body.uasset",
                    ["sha256"] = new string('c', 64),
                    ["bytes"] = 128,
                    ["container"] = "pak_000",
                    ["index"] = "pak_000_primary"
                }
            },
            ["tools"] = new JsonArray
            {
                new JsonObject
                {
                    ["name"] = "core_critical_mod_studio",
                    ["version"] = "1.0.0",
                    ["sha256"] = new string('d', 64)
                }
            },
            ["omissions"] = new JsonObject
            {
                ["excluded_gameplay_fx"] = new JsonObject
                {
                    ["reason"] = "Gameplay stats and FX excluded.",
                    ["context"] = "authored_check"
                }
            },
            ["texture_bindings"] = new JsonObject
            {
                ["exterior"] = extBindings,
                ["cockpit"] = new JsonArray()
            },
            // Mirror what WriteNeutralInventory emits for the exterior scene's
            // mat_hull parameters, so the Python import can schema-check them.
            ["material_parameters"] = new JsonObject
            {
                ["exterior"] = new JsonObject
                {
                    ["mat_hull"] = new JsonObject
                    {
                        ["vector"] = new JsonArray
                        {
                            new JsonObject
                            {
                                ["name"] = "PrimaryColor",
                                ["value"] = new JsonArray(0.1, 0.2, 0.3, 1.0)
                            }
                        },
                        ["scalar"] = new JsonArray
                        {
                            new JsonObject
                            {
                                ["name"] = "WearAmount",
                                ["value"] = new JsonArray(0.5)
                            }
                        },
                        ["switch"] = new JsonArray()
                    }
                },
                ["cockpit"] = new JsonObject()
            }
        };

        File.WriteAllText(path, root.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
    }

    // --- Binary pak v11 fixture helpers ---

    private static byte[] BuildPrimaryIndex(
        string mountPoint,
        int fileCount,
        bool hasPathHash,
        bool hasFullDirectory,
        long dirOffset,
        long dirSize,
        byte[] encodedBytes,
        int nonEncodedCount)
    {
        using var ms = new MemoryStream();
        WriteFString(ms, mountPoint);
        WriteInt32(ms, fileCount);
        WriteUInt64(ms, 0x123456789ABCDEF0UL);
        WriteInt32(ms, hasPathHash ? 1 : 0);
        if (hasPathHash)
        {
            WriteInt64(ms, 0);
            WriteInt64(ms, 16);
            ms.Write(new byte[20]);
        }
        WriteInt32(ms, hasFullDirectory ? 1 : 0);
        if (hasFullDirectory)
        {
            WriteInt64(ms, dirOffset);
            WriteInt64(ms, dirSize);
            ms.Write(new byte[20]);
        }
        WriteInt32(ms, encodedBytes.Length);
        ms.Write(encodedBytes);
        WriteInt32(ms, nonEncodedCount);
        return ms.ToArray();
    }

    private static byte[] BuildDirectoryIndex((string Dir, (string File, int Offset)[] Files)[] dirs)
    {
        using var ms = new MemoryStream();
        WriteInt32(ms, dirs.Length);
        foreach (var (dir, files) in dirs)
        {
            WriteFString(ms, dir);
            WriteInt32(ms, files.Length);
            foreach (var (file, off) in files)
            {
                WriteFString(ms, file);
                WriteInt32(ms, off);
            }
        }
        return ms.ToArray();
    }

    private static void WriteEncodedEntry(
        Stream s,
        int methodIndex,
        bool encrypted,
        long offset,
        long uncompressedSize,
        long compressedSize,
        uint blockCount,
        uint[]? blockLengths)
    {
        uint bits = 1u; // low6 = 1 -> blockSize = 2048
        bits |= (blockCount & 0xFFFFu) << 6;
        if (encrypted) bits |= 1u << 22;
        bits |= ((uint)methodIndex & 0x3Fu) << 23;
        if (offset <= uint.MaxValue) bits |= 1u << 31;
        if (uncompressedSize <= uint.MaxValue) bits |= 1u << 30;
        if (methodIndex != 0 && compressedSize <= uint.MaxValue) bits |= 1u << 29;

        WriteUInt32(s, bits);
        if (offset <= uint.MaxValue) WriteUInt32(s, (uint)offset); else WriteInt64(s, offset);
        if (uncompressedSize <= uint.MaxValue) WriteUInt32(s, (uint)uncompressedSize); else WriteInt64(s, uncompressedSize);
        if (methodIndex != 0)
        {
            if (compressedSize <= uint.MaxValue) WriteUInt32(s, (uint)compressedSize); else WriteInt64(s, compressedSize);
        }
        if (blockCount > 1 && blockLengths is not null)
        {
            foreach (var len in blockLengths)
                WriteUInt32(s, len);
        }
    }

    private static void WriteFString(Stream s, string text)
    {
        var utf8 = Encoding.UTF8.GetBytes(text);
        WriteInt32(s, utf8.Length + 1);
        s.Write(utf8);
        s.WriteByte(0);
    }

    private static void WriteInt32(Stream s, int v)
    {
        Span<byte> b = stackalloc byte[4];
        BinaryPrimitives.WriteInt32LittleEndian(b, v);
        s.Write(b);
    }

    private static void WriteUInt32(Stream s, uint v)
    {
        Span<byte> b = stackalloc byte[4];
        BinaryPrimitives.WriteUInt32LittleEndian(b, v);
        s.Write(b);
    }

    private static void WriteInt64(Stream s, long v)
    {
        Span<byte> b = stackalloc byte[8];
        BinaryPrimitives.WriteInt64LittleEndian(b, v);
        s.Write(b);
    }

    private static void WriteUInt64(Stream s, ulong v)
    {
        Span<byte> b = stackalloc byte[8];
        BinaryPrimitives.WriteUInt64LittleEndian(b, v);
        s.Write(b);
    }

    private static IEnumerable<DependencyObject> CollectLogicalTree(DependencyObject root)
    {
        yield return root;
        foreach (var child in LogicalTreeHelper.GetChildren(root))
        {
            if (child is DependencyObject dep)
            {
                foreach (var nested in CollectLogicalTree(dep))
                    yield return nested;
            }
        }
    }

    private static string[] SnapshotDirectory(string root) =>
        Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories)
            .OrderBy(p => p, StringComparer.OrdinalIgnoreCase)
            .Select(p => $"{Path.GetRelativePath(root, p)}|{new FileInfo(p).Length}|{Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(p)))}")
            .ToArray();

    private static void ExpectThrows<TException>(Action action, string message) where TException : Exception
    {
        try
        {
            action();
        }
        catch (TException)
        {
            return;
        }
        throw new Exception(message);
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new Exception(message);
    }

    private sealed class RepeatedCountList<T>(int count, T item) : IReadOnlyList<T>
    {
        public int Count => count;
        public T this[int index] => index >= 0 && index < count ? item : throw new ArgumentOutOfRangeException(nameof(index));
        public IEnumerator<T> GetEnumerator()
        {
            for (var i = 0; i < count; i++)
                yield return item;
        }
        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
    }
}
