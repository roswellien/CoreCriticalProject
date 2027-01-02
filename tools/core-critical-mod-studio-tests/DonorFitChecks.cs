using System.Diagnostics;
using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using CoreCriticalModStudio;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using MW3RemasterLauncher.Core;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;

/// <summary>
/// Drives the real controls of the fitting window, without showing it, from a pending import to
/// a converted mech. The same steps run on authored files here and on a real import by hand.
/// </summary>
internal static class DonorFitChecks
{
    public const string ProbeArgument = "--donor-fit-probe";
    public const string RealArgument = "--donor-fit-real";

    public static async Task RunAsync()
    {
        var project = MechProject.CreatePending(
            Path.Combine(Path.GetTempPath(), "DonorFitOff-" + Guid.NewGuid().ToString("N")),
            "offmech");
        try
        {
            RequireRefusal(() => DonorFitFlow.LoadCurrent(project), "",
                "The switched-off fit was admitted.");
        }
        finally { Directory.Delete(project.Folder, recursive: true); }

        foreach (string part in new[] { "window", "activation" })
        {
            var client = new ContentToolClient(Environment.ProcessPath!);
            await client.RunAsync(
                [ProbeArgument, part, Directory.GetCurrentDirectory()], timeout: TimeSpan.FromMinutes(5),
                environment: new Dictionary<string, string?>
                {
                    [DonorImportFeature.EnvironmentVariable] = "1"
                });
        }
    }

    /// <param name="checkout">A tool process starts in its own folder, not in the caller's.</param>
    public static Task<int> ProbeAsync(string part, string checkout) =>
        RunProbeAsync(TimeSpan.FromMinutes(4), async root =>
    {
        var layout = ModStudioLayout.Discover(checkout);
        var fixture = await DonorFitFixture.CreateAsync(Path.Combine(root, "fixture"), layout);
        if (part == "activation") await DonorActivationChecks.RunAsync(fixture, root);
        else
        {
            CheckInstalledMechs(fixture);
            CheckStandingMech(fixture);
            CheckBoneNames(fixture);
            CheckStepRates();
            await CheckWindowAsync(fixture, layout, root);
        }
    });

    /// <summary>Runs one check in this process, which has the donor feature switched on.</summary>
    private static async Task<int> RunProbeAsync(TimeSpan timeout, Func<string, Task> check)
    {
        string root = Path.Combine(Path.GetTempPath(), "DonorFit-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var application = await WpfTestApplication.StartAsync();
        try
        {
            await application.RunAsync("Donor fit", _ => check(root), timeout);
            Console.WriteLine("{\"ok\":true}");
            return 0;
        }
        catch (Exception error)
        {
            var diagnostic = new JsonObject
            {
                ["code"] = "donor_fit_probe_failed",
                ["message"] = error.ToString()
            };
            Console.WriteLine(new JsonObject
            {
                ["ok"] = false, ["diagnostics"] = new JsonArray(diagnostic)
            }.ToJsonString());
            return 1;
        }
        finally
        {
            application.Shutdown();
            Directory.Delete(root, recursive: true);
        }
    }

    private static void CheckInstalledMechs(DonorFitFixture fixture)
    {
        var mechs = Mw3MotionDonors.Read(fixture.StockRoot);
        Require(mechs.SequenceEqual([new("bastion", true), new("straight", false)]),
            "The mech list must hold every mech with its knees, and no battle armour.");
        var damaged = File.ReadAllBytes(fixture.ReaderPath)[..^1];
        RequireRefusal(
            () => Mw3MotionDonors.Parse(damaged), "damaged", "A cut-off archive was read.");
    }

    /// <summary>
    /// The fitter measures the MW3 mech in Python and the window draws it with its own code, so
    /// both must put it in the same place. Other extents mean it is turned, moved or scaled.
    /// </summary>
    private static void CheckStandingMech(DonorFitFixture fixture)
    {
        var (controller, stand, minimum, maximum) = fixture.ReadStandingMech();
        var positions = Mw3StandingMech.Build(controller, stand).Positions!;
        var lowest = positions.Aggregate(Vector3.Min);
        var highest = positions.Aggregate(Vector3.Max);
        // The fitter is Z up with its left along +Y; the view is Y up with its left along -Z.
        var expectedLowest = new Vector3(minimum.X, minimum.Z, -maximum.Y);
        var expectedHighest = new Vector3(maximum.X, maximum.Z, -minimum.Y);
        Require(Vector3.Distance(lowest, expectedLowest) < 0.001f
            && Vector3.Distance(highest, expectedHighest) < 0.001f,
            $"The MW3 mech spans {lowest} to {highest}, "
                + $"not {expectedLowest} to {expectedHighest}.");
        Require(Math.Abs(maximum.X + minimum.X) > 0.01f,
            "The authored mech must reach further one way, or a backwards one would pass.");
    }

    /// <summary>The window and the fitter's messages must call a bone the same.</summary>
    private static void CheckBoneNames(DonorFitFixture fixture)
    {
        string path = Path.Combine(
            fixture.ToolsFolder, "donor_data", "joints", "canonical-v1.json");
        var bones = JsonNode.Parse(File.ReadAllText(path))!["bones"]!.AsArray();
        foreach (var bone in bones)
        {
            string name = bone!["name"]!.GetValue<string>();
            string label = BoneNames.Capitalise(bone["label"]!.GetValue<string>());
            Require(BoneNames.Describe(name) == label,
                $"{name} is {BoneNames.Describe(name)} in the window but {label} in messages.");
        }
        Require(BoneNames.Describe("Calf_Left") == "Left calf", "Calf_Left needs a plain name.");
    }

    private static void CheckStepRates()
    {
        string Words(double walking, double topSpeed, bool isEstimate) =>
            new DonorStepRates(walking, topSpeed).Describe("Bastion", isEstimate);
        string exact = Words(1.334, 1.03, isEstimate: false);
        Require(exact == "At the same speed as MW3's Bastion, it steps "
            + $"{1.33:0.00} times as fast when walking, {1.03:0.00} times as fast at top speed.",
            "The step rates read: " + exact);
        string estimate = Words(1.02, 0.8, isEstimate: true);
        Require(estimate == "At the same speed as MW3's Bastion, it steps at the same pace when "
            + $"walking, slower (about {0.8:0.0} times as fast) at top speed.",
            "The step rates read: " + estimate);
        Require(Words(1, 1, isEstimate: false).EndsWith(
            "steps at the same pace when walking and at top speed."), "Equal rates are said twice.");

        var report = JsonNode.Parse(
            """{"accepted":true,"step_rate":{"walk":1.5,"top_speed":2}}""")!.AsObject();
        Require(DonorStepRates.Read(report) == new DonorStepRates(1.5, 2), "The rates were misread.");
        report["accepted"] = false;
        Require(DonorStepRates.Read(report) is null, "Refused movements must not give a rate.");
        Require(DonorStepRates.Read(new JsonObject { ["accepted"] = true }) is null,
            "An older fit has no step rate, and Studio must not guess one.");
    }

    private static async Task CheckWindowAsync(
        DonorFitFixture fixture, ModStudioLayout layout, string root)
    {
        var project = fixture.CreateProject(Path.Combine(root, "mech"));
        var settings = new ModStudioSettings(Path.Combine(root, "settings.json"));
        var mainWindow = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        try
        {
            var editor = mainWindow.MechEditor;
            editor.Layout = layout;
            editor.StudioSettings = settings;
            await editor.UseProjectAsync(project);
            Require(editor.FitDonorButton.Visibility == Visibility.Visible
                && editor.FitDonorButton.IsEnabled,
                "An imported donor must offer the fitting window.");
            Require(!editor.ConvertButton.IsEnabled, "Convert must wait for a confirmed fit.");

            await CheckSuggestionAsync(fixture, project, settings);
            await CheckOneFitAtATimeAsync(fixture, Path.Combine(root, "shared"), settings);
            await CheckCancelAsync(fixture, Path.Combine(root, "cancelled"), root);

            // First visit: fit and close without confirming.
            fixture.StepRates = new DonorStepRates(1.33, 1.03);
            editor.CreateBridge = _ => fixture.CreateBridge();
            await VisitThroughPageAsync(editor, window => CheckFirstFitAsync(window, project.Folder));
            Require(editor.Project is { IsPending: true } && !editor.ConvertButton.IsEnabled,
                "Closing without Confirm must leave the project pending.");

            await CheckFailedPreviewAsync(fixture, project.Folder, settings);

            // Second visit: the same fit is shown again, and is confirmed.
            await VisitThroughPageAsync(editor, CheckReopenAndConfirmAsync);
            Require(editor.Project is { IsPending: false },
                "Confirm did not activate the project.");
            await ConvertAndReopenAsync(editor, layout, partsPerLod: null);
        }
        finally { mainWindow.Close(); }
    }

    private static async Task CheckSuggestionAsync(
        DonorFitFixture fixture, MechProject project, ModStudioSettings settings)
    {
        var window = await OpenAsync(project, fixture.CreateBridge(), settings);
        try
        {
            var mechs = window.MechPicker.Items.Cast<Mw3MotionDonor>().ToList();
            var suggested = mechs.Single(mech => mech.IsSuggested);
            Require(suggested.Name == DonorFitFixture.MotionDonor && suggested.CanBeChosen
                && suggested.Label == "Bastion – suggested"
                && suggested.Details == "Knees bend backwards"
                && suggested.Equals(window.MechPicker.SelectedItem),
                "The suggested mech must be marked and already chosen.");
            Require(window.SuggestionText.Text.StartsWith("Suggested: Bastion. Its knees bend back"),
                "The suggestion is not explained: " + window.SuggestionText.Text);

            var refused = mechs.Single(mech => mech.Name == fixture.RefusedMech);
            Require(refused.Details == "An authored reason.",
                "The list must say why a mech can't be used.");
            Require(!RowOf(window.MechPicker, refused).IsEnabled
                && RowOf(window.MechPicker, suggested).IsEnabled,
                "Only the mech that can't be used must be impossible to pick.");
            var asked = fixture.SuggestionRequest!;
            Require(asked["motion_donors"]!.AsArray().Count == 2
                && asked["measurements"]!.GetValue<string>().StartsWith(
                    Path.GetDirectoryName(settings.FilePath)!, StringComparison.OrdinalIgnoreCase),
                "Every installed mech must be compared, and measurements kept outside the project.");
        }
        finally { window.Close(); }

        // Without a known direction there is no suggestion, until the person chooses one.
        fixture.DirectionIsUnknown = true;
        window = await OpenAsync(project, fixture.CreateBridge(), settings);
        try
        {
            Require(window.MechPicker.SelectedItem is null
                && window.ErrorText.Visibility == Visibility.Collapsed
                && window.SuggestionText.Text.StartsWith("Choose which way")
                && window.MechPicker.Items.Cast<Mw3MotionDonor>().Any(mech => !mech.CanBeChosen),
                "A missing direction must be asked for, with the refused mechs already marked.");
            window.FacingPicker.SelectedIndex = 1;
            await WaitUntilIdleAsync(window, TimeSpan.FromSeconds(30));
            Require(window.MechPicker.SelectedItem is Mw3MotionDonor { IsSuggested: true },
                "Choosing the direction must bring the suggestion.");
        }
        finally { window.Close(); }
        fixture.DirectionIsUnknown = false;

        // A project can hold a mech that was chosen before Studio knew it can't be used.
        string usuallyRefused = fixture.RefusedMech;
        fixture.RefusedMech = DonorFitFixture.MotionDonor;
        var chosenBefore = project.Fit!["motion_donor"]?.DeepClone();
        project.Fit["motion_donor"] = DonorFitFixture.MotionDonor;
        window = await OpenAsync(project, fixture.CreateBridge(), settings);
        try
        {
            Require(window.MechPicker.SelectedItem is null && !window.FitButton.IsEnabled
                && window.SuggestionText.Text == "No suggestion: An authored problem.",
                "A refused mech must not stay chosen or be fitted.");
        }
        finally { window.Close(); }
        project.Fit["motion_donor"] = chosenBefore;
        fixture.RefusedMech = usuallyRefused;
    }

    /// <summary>Makes the list's row for an item, as opening the list would.</summary>
    private static ComboBoxItem RowOf(ComboBox list, object item)
    {
        var generator = (IItemContainerGenerator)list.ItemContainerGenerator;
        var position = generator.GeneratorPositionFromIndex(list.Items.IndexOf(item));
        using (generator.StartAt(position, GeneratorDirection.Forward, allowStartAtRealizedItem: true))
        {
            var row = (ComboBoxItem)generator.GenerateNext();
            row.DataContext = item;
            generator.PrepareItemContainer(row);
            row.Measure(new Size(300, 100));
            return row;
        }
    }

    /// <summary>
    /// Cancels the real fitter while it waits for a program that it started itself, as it waits
    /// for Blender. Neither of them, nor anything that they wrote, may stay behind.
    /// </summary>
    private static async Task CheckCancelAsync(DonorFitFixture fixture, string folder, string root)
    {
        // Without a hand-made far-away model the fitter needs Blender to remove 2 triangles.
        var project = fixture.CreateProject(folder, hasDistanceModel: false);
        var settings = new ModStudioSettings(Path.Combine(root, "cancel-settings.json"))
        {
            Blender = Environment.ProcessPath
        };
        string fitFolder = Path.Combine(folder, "fit");
        bool? wasLockedWhileTidying = null;
        var bridge = fixture.CreateBridge((requestPath, cancellation) =>
        {
            // Windows can keep a stopped process's files open for a moment. Studio can't finish
            // tidying up before this one is closed, so the project must still be locked then.
            var heldRequest = File.Open(requestPath, FileMode.Open, FileAccess.Read, FileShare.Read);
            cancellation.Register(() => _ = Task.Delay(150).ContinueWith(_ =>
            {
                wasLockedWhileTidying = IsFitLocked(folder);
                heldRequest.Dispose();
            }));
            return Task.CompletedTask;
        });
        var window = await OpenAsync(project, bridge, settings);
        Process? child = null;
        try
        {
            window.MechPicker.SelectedIndex = 0;
            window.TrianglesBox.Text = "144";
            SectionChecks.Click(window.FitButton);
            child = await BlenderStandIn.FindAsync(
                fitFolder, () => window.IsBusy, TimeSpan.FromMinutes(1));
            Require(child is not null, "The fitter never started its Blender: "
                + $"{window.StatusText.Text} {window.ErrorText.Text}");
            Require(window.CancelButton.IsEnabled && !window.FitButton.IsEnabled
                && window.FitProgress.Visibility == Visibility.Visible,
                    "A running fit must offer Cancel.");
            SectionChecks.Click(window.CancelButton);
            await WaitUntilIdleAsync(window, TimeSpan.FromSeconds(30));
            Require(window.StatusText.Text.StartsWith("Cancelled", StringComparison.Ordinal)
                && window.ErrorText.Visibility == Visibility.Collapsed
                    && window.FitButton.IsEnabled,
                "Cancel must return to the choices without an error.");
            Require(child!.WaitForExit(TimeSpan.FromSeconds(5)),
                "Cancel left the program running that the fitter had started.");
            Require(!Directory.Exists(fitFolder),
                "A cancelled fit left its unfinished folder behind.");
            Require(!Directory.EnumerateFiles(folder, ".request-*").Any(),
                "A cancelled fit left its request file behind.");
            Require(wasLockedWhileTidying == true && !IsFitLocked(folder),
                "The project must stay locked until the cancelled fit is tidied up, and no longer.");
        }
        finally
        {
            if (child is { HasExited: false }) child.Kill();
            child?.Dispose();
            window.Close();
        }
    }

    private static bool IsFitLocked(string folder)
    {
        try
        {
            ProjectFileAccess.AcquireFitLock(folder).Dispose();
            return false;
        }
        catch (IOException) { return true; }
    }

    /// <summary>Two windows can have the same project open.</summary>
    private static async Task CheckOneFitAtATimeAsync(
        DonorFitFixture fixture, string folder, ModStudioSettings settings)
    {
        var installed = Mw3MotionDonors.Read(fixture.StockRoot);
        var choices = new DonorFitChoices(DonorFitFixture.MotionDonor);
        var first = fixture.CreateProject(folder);
        Exception? refusal = null;
        var bridge = fixture.CreateBridge(async (_, _) =>
        {
            // The first window saved its choices and is about to start the fitter. A window that
            // opens the project now has nothing out of date, so only the lock can refuse it.
            try
            {
                await DonorFitFlow.FitAsync(
                    MechProject.Open(folder), fixture.CreateBridge(), settings, choices, installed);
            }
            catch (Exception error) { refusal = error; }
        });
        var run = await DonorFitFlow.FitAsync(first, bridge, settings, choices, installed);
        Require(refusal is IOException
            && refusal.Message.StartsWith("Another Mod Studio window is already fitting"),
            $"The second window's fit was not refused plainly: {refusal?.Message ?? "it ran"}");
        Require(run.Id == "run-001", "The refused fit got in the way of the running one.");
        var later = await DonorFitFlow.FitAsync(
            MechProject.Open(folder), fixture.CreateBridge(), settings, choices, installed);
        Require(later.Id == "run-002", "The project stayed locked after the fit.");
    }

    private static async Task CheckFirstFitAsync(DonorFitWindow window, string folder)
    {
        Require(window.Run is null && !window.ConfirmButton.IsEnabled, "Nothing was fitted yet.");
        window.MechPicker.SelectedItem = null;
        Require(!window.FitButton.IsEnabled, "Fit must wait for an MW3 mech.");
        window.MechPicker.SelectedIndex = 0;

        window.HeightBox.Text = "tall";
        SectionChecks.Click(window.FitButton);
        Require(!window.IsBusy
            && window.ErrorText.Text.StartsWith("Height must", StringComparison.Ordinal),
            "An unreadable height must be explained at once.");

        // The fitter itself refuses a height far from the MW3 mech's.
        window.HeightBox.Text = "1000";
        SectionChecks.Click(window.FitButton);
        await WaitUntilIdleAsync(window, TimeSpan.FromMinutes(2));
        Require(window.Run is null && !window.ConfirmButton.IsEnabled
            && window.ErrorText.Text.Contains(
                "The body must be between", StringComparison.Ordinal),
            "A refusal must say which heights are possible, not: " + window.ErrorText.Text);

        window.HeightBox.Text = "";
        SectionChecks.Click(window.FitButton);
        await WaitUntilIdleAsync(window, TimeSpan.FromMinutes(2));
        RequireFitted(window);
        CheckShownMech(window);
        CheckAuthoredMech(window);
        CheckControls(window);
        CheckFilledViews(window);
        Require(window.Run!.Heights.Body == window.Run.MotionDonorHeights.Body
            && window.ReportText.Text.Contains("Body height: ")
            && window.ReportText.Text.Contains("With antennas and other thin parts: "),
            "Without a typed height the bodies must be equally tall, and the report must say so.");
        Require(Directory.Exists(Path.Combine(folder, "mw3", "read-001"))
            && !Directory.Exists(Path.Combine(folder, "mw3", "read-002")),
            "The same MW3 mech must be read from the game only once.");

        string Rate(double rate, string format) => rate.ToString(format) + " times as fast";
        Require(window.StepRateText.Text.Contains(Rate(1.33, "0.00") + " when walking")
            && window.StepRateText.Text.Contains(Rate(1.03, "0.00") + " at top speed"),
            "The fitted step rates are not shown: " + window.StepRateText.Text);
        window.HeightBox.Text = (window.Run.Heights.Body / 2).ToString("R");
        Require(window.StepRateText.Text.Contains("about " + Rate(2.66, "0.0") + " when walking"),
            "A mech of half the height steps twice as fast: " + window.StepRateText.Text);
        window.HeightBox.Text = "tall";
        Require(window.StepRateText.Text == "", "Without a height there is no step rate.");

        window.HeightBox.Text = "3";
        Require(!window.ConfirmButton.IsEnabled
            && window.LegendText.Text.Contains("other settings"),
            "A fit made with other settings must not be confirmed.");
        window.HeightBox.Text = "";
        Require(window.ConfirmButton.IsEnabled, "Undoing the change must allow Confirm again.");
    }

    /// <summary>A graphics failure can come before or after the fit appears.</summary>
    private static async Task CheckFailedPreviewAsync(
        DonorFitFixture fixture, string folder, ModStudioSettings settings)
    {
        foreach (bool failsFirst in new[] { true, false })
        {
            var window = new DonorFitWindow(
                MechProject.Open(folder), fixture.CreateBridge(), settings);
            void Fail() => window.SceneView.Start(
                () => throw new Exception("authored graphics failure"));
            try
            {
                if (failsFirst) Fail();
                await window.LoadAsync();
                if (!failsFirst)
                {
                    Require(window.ConfirmButton.IsEnabled, "The last fit could not be confirmed.");
                    Fail();
                }
                Require(window.Run is not null && !window.ConfirmButton.IsEnabled
                    && window.ErrorText.Visibility == Visibility.Visible
                    && window.ErrorText.Text.Contains("3D view stopped working"),
                    "A fit that can't be shown must not be confirmed, and the window must say why: "
                        + window.ErrorText.Text);
                await window.ConfirmAsync();
                Require(!window.Confirmed && !File.Exists(Path.Combine(folder, "project.json")),
                    "A fit that nobody could see was confirmed.");
            }
            finally { window.Close(); }
        }
    }

    private static async Task CheckReopenAndConfirmAsync(DonorFitWindow window)
    {
        RequireFitted(window);
        Require(window.Run!.Id == "run-001", "Reopening must show the last fit.");
        SectionChecks.Click(window.ConfirmButton);
        await WaitUntilIdleAsync(window, TimeSpan.FromMinutes(1));
        RequireConfirmed(window);
    }

    /// <summary>
    /// Checks heights, ground, facing and owners on the geometry that is on screen.
    /// </summary>
    internal static void CheckShownMech(DonorFitWindow window)
    {
        var run = window.Run!;
        var shown = window.SceneView.ShownMeshes;
        var model = shown.Where(mesh => mesh.Item is DonorFitPartRow).ToList();
        var motionDonor = shown.Single(mesh => mesh.Item is not DonorFitPartRow).Geometry;
        var modelPoints = model.SelectMany(mesh => mesh.Geometry.Positions!).ToList();
        float tolerance = (float)run.MotionDonorHeights.Full * 0.011f;
        float ground = modelPoints.Min(point => point.Y);
        float modelHeight = modelPoints.Max(point => point.Y) - ground;
        Require(Math.Abs(modelHeight - run.Heights.Full) <= tolerance,
            $"The model is {modelHeight} tall instead of {run.Heights.Full}.");
        float motionDonorHeight = Mw3StandingMech.HeightOf(motionDonor);
        Require(Math.Abs(motionDonorHeight - run.MotionDonorHeights.Full) <= tolerance,
            "The MW3 mech beside the model has the wrong height.");
        Require(Math.Abs(motionDonor.Positions!.Min(point => point.Y) - ground) <= tolerance,
            "The two mechs don't stand on the same ground.");
        // To the right on the screen, as the camera sees it.
        var ahead = window.SceneView.Camera.LookDirection;
        var screenRight = Vector3.Normalize(new Vector3((float)-ahead.Z, 0, (float)ahead.X));
        bool apart = motionDonor.Positions!.Min(point => Vector3.Dot(point, screenRight))
            > modelPoints.Max(point => Vector3.Dot(point, screenRight));
        Require(apart, "The MW3 mech overlaps the model.");

        // The left side is +Y in the fitter, which is -Z in the view.
        foreach (var joint in run.Joints.Where(
            joint => joint.Bone.Contains("left", StringComparison.OrdinalIgnoreCase)))
        {
            string right = joint.Bone.Replace("Left", "Right").Replace("left", "right");
            var partner = run.Joints.FirstOrDefault(other => other.Bone == right);
            Require(partner is null || joint.Position.Z < partner.Position.Z,
                $"{joint.Bone} and {right} are on swapped sides, so the model faces backwards.");
        }
        var bones = run.Joints.Select(joint => joint.Bone).ToHashSet();
        Require(run.Lods.SelectMany(lod => lod.Parts).All(part => bones.Contains(part.Bone)),
            "A part follows a bone that the model doesn't have.");
    }

    /// <summary>The authored model has one box for each of twelve bones, and long toes.</summary>
    private static void CheckAuthoredMech(DonorFitWindow window)
    {
        var parts = window.Run!.Lods[0].Parts;
        Require(parts.Select(part => part.Bone).Distinct().Count() == 12 && parts.Count == 12,
            "The authored model must show one part for each of its twelve bones.");
        Require(parts.All(part => part.Name.EndsWith(part.Bone, StringComparison.Ordinal)),
            "A part is listed under another part's bone.");
        foreach (var part in parts)
        {
            var points = part.Geometry.Positions!;
            float side = points.Average(point => point.Z);
            Require(!part.Bone.EndsWith("Left") || side < -0.5f, $"{part.Bone} is not on the left.");
            Require(!part.Bone.EndsWith("Right") || side > 0.5f, $"{part.Bone} is not on the right.");
            if (!part.Bone.StartsWith("Foot0")) continue;
            Require(Math.Abs(points.Min(point => point.Y)) < 0.01f, "A foot is not on the ground.");
            Require(points.Max(point => point.X) > -points.Min(point => point.X) + 0.2f,
                "The toes point backwards.");
        }
    }

    private static void CheckControls(DonorFitWindow window)
    {
        var rows = window.PartList.Items.Cast<DonorFitPartRow>().ToList();
        var colours = rows.GroupBy(row => row.Part.Bone).ToDictionary(
            bone => bone.Key, bone => bone.Select(row => row.Swatch.Color).Distinct().Single());
        Require(colours.Values.Distinct().Count() == colours.Count, "Two bones share one colour.");
        foreach (var mesh in window.SceneView.ShownMeshes)
            if (mesh.Item is DonorFitPartRow row)
                Require(mesh.Color == colours[row.Part.Bone],
                    "A part is not drawn in its bone's colour.");

        window.PartList.SelectedItem = rows[^1];
        Require(ReferenceEquals(window.SceneView.SelectedItem, rows[^1]),
            "The picked part is not highlighted.");
        Require(rows.Any(row => row.Part.Label == "Left calf")
            && rows.All(row => row.Part.Label == BoneNames.Describe(row.Part.Bone)
                && row.RawNames.Contains(row.Part.Name) && row.RawNames.Contains(row.Part.Bone)),
            "The list must name parts plainly and keep the raw names for the tooltip.");

        Require(window.SceneView.ShownSkeleton!.Joints.Count == window.Run!.Joints.Count,
            "Joints are missing.");
        Toggle(window.JointsBox);
        Require(window.SceneView.ShownSkeleton is null, "Joints can't be hidden.");
        Toggle(window.JointsBox);
        Toggle(window.MotionDonorBox);
        Require(window.SceneView.ShownMeshes.Count == rows.Count, "The MW3 mech can't be hidden.");
        Toggle(window.MotionDonorBox);

        window.LodTabs.SelectedIndex = 1;
        int farTriangles = window.SceneView.ShownMeshes.Where(mesh => mesh.Item is DonorFitPartRow)
            .Sum(mesh => mesh.Geometry.Indices!.Count / 3);
        Require(window.Run.Lods[0].Parts.Sum(part => part.Triangles) == 146 && farTriangles == 144,
            "The far tab doesn't show the far-away model.");
        window.LodTabs.SelectedIndex = 0;
    }

    /// <summary>Both mechs must fill the view from every direction, size and distance.</summary>
    internal static void CheckFilledViews(DonorFitWindow window)
    {
        var content = (FrameworkElement)window.Content;
        foreach (var size in new[] { new Size(1900, 1000), new Size(1000, 640), new Size(1280, 800) })
            foreach (int lod in new[] { 0, 1 })
                foreach (var button in new[] { window.FrontButton, window.SideButton, window.AngleButton })
                {
                    window.LodTabs.SelectedIndex = lod;
                    SectionChecks.Click(button);
                    // Also after the size changes, as when someone enlarges the window.
                    ViewerChecks.Resize(content, size);
                    ViewerChecks.RequireFilled(
                        window.SceneView, $"{button.Content}, LOD {lod}, {size.Width}x{size.Height}");
                }
        window.LodTabs.SelectedIndex = 0;
    }

    private static void Toggle(CheckBox box)
    {
        box.IsChecked = box.IsChecked != true;
        SectionChecks.Click(box);
    }

    /// <summary>Converts through the mech page, then opens the folder again.</summary>
    private static async Task ConvertAndReopenAsync(
        MechSection editor, ModStudioLayout layout, int? partsPerLod)
    {
        Require(editor.ConvertButton.IsEnabled, "Convert must be available after Confirm.");
        editor.CreateBridge = tools => new BridgeClient(tools);
        SectionChecks.Click(editor.ConvertButton);
        var deadline = DateTime.UtcNow.AddMinutes(12);
        while (editor.IsBusy && DateTime.UtcNow < deadline) await Task.Delay(50);
        string folder = editor.Project!.Folder;
        Require(editor.Status.Text.StartsWith("Conversion succeeded", StringComparison.Ordinal),
            $"Convert failed: {editor.Status.Text} {editor.Details.Text}");

        var reopened = MechProject.Open(folder, layout.InstallRoot);
        Require(!reopened.IsPending
            && reopened.Fit!["accepted"]!["run"]!.GetValue<string>().StartsWith("fit/run-"),
            "The confirmed fit was lost after reopening.");
        await editor.UseProjectAsync(reopened);
        Require(editor.ConvertButton.IsEnabled && editor.Rows(0).Count > 0
            && editor.Rows(1).Count > 0,
            "The confirmed mech doesn't open with both of its models.");
        if (partsPerLod is { } expected)
            Require(editor.Rows(0).Count >= expected,
                "The mech page shows fewer parts than the fit.");
    }

    /// <summary>
    /// Fits a real import with the window's default settings and saves pictures. The settings file
    /// names the folders, because game files are never part of this repository.
    /// </summary>
    public static Task<int> RunRealAsync(string settingsPath) =>
        RunProbeAsync(TimeSpan.FromMinutes(55), async root =>
    {
        var choices = JsonNode.Parse(File.ReadAllText(settingsPath))!;
        string Text(string name) => choices[name]!.GetValue<string>();
        var layout = ModStudioLayout.Discover(Directory.GetCurrentDirectory());
        // Studio refuses projects inside its own source folder, so the result is copied afterwards.
        string folder = Path.Combine(root, "project");
        var project = MechProject.CreatePending(folder, Text("model"), layout.InstallRoot);
        DonorFitFixture.CopyFolder(Text("import"), Path.Combine(folder, "donor", "import-001"));
        project.Fit!["donor_import"] = new JsonObject
        {
            ["path"] = "donor/import-001/donor-import.json",
            ["sha256"] = DonorRunFiles.HashFile(
                Path.Combine(folder, "donor", "import-001", "donor-import.json"))
        };
        project.Save();

        var settings = new ModStudioSettings(Path.Combine(root, "settings.json"));
        settings.Blender = Text("blender");
        var client = new ContentToolClient(layout.PythonExecutable);
        var inputs = new LauncherInputs(new LauncherSettings(), Text("install"), Text("runtime"));
        var bridge = new BridgeClient(layout.BridgePath, (arguments, timeout, cancellation) =>
            client.RunAsync(arguments, cancellation, timeout, DonorImportFeature.ChildEnvironment),
                () => inputs);

        var mainWindow = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        try
        {
            var editor = mainWindow.MechEditor;
            editor.Layout = layout;
            editor.StudioSettings = settings;
            editor.CreateBridge = _ => bridge;
            await editor.UseProjectAsync(MechProject.Open(folder, layout.InstallRoot));
            int parts = 0;
            await VisitThroughPageAsync(editor, async window =>
            {
                Console.Error.WriteLine(window.SuggestionText.Text);
                Require(((Mw3MotionDonor)window.MechPicker.SelectedItem).Name == Text("motion_donor"),
                    "The suggested mech is not the expected one.");
                var started = DateTime.UtcNow;
                SectionChecks.Click(window.FitButton);
                await WaitUntilIdleAsync(window, TimeSpan.FromMinutes(40));
                RequireFitted(window);
                Console.Error.WriteLine(
                    $"Fitted in {(DateTime.UtcNow - started).TotalSeconds:0} seconds.");
                Console.Error.WriteLine(window.StepRateText.Text);
                Console.Error.WriteLine(window.ReportText.Text);
                parts = window.Run!.Lods[0].Parts.Count;
                SavePictures(window, Text("pictures"), Text("model"));
                CheckFilledViews(window);
                CheckShownMech(window);
                SectionChecks.Click(window.ConfirmButton);
                await WaitUntilIdleAsync(window, TimeSpan.FromMinutes(5));
                RequireConfirmed(window);
            });
            Require(editor.Project is { IsPending: false }, "Confirm did not activate: "
                + editor.Status.Text);
            await ConvertAndReopenAsync(editor, layout, parts);
            Console.Error.WriteLine(editor.Status.Text);
            if (Directory.Exists(Text("project")))
                Directory.Delete(Text("project"), recursive: true);
            DonorFitFixture.CopyFolder(folder, Text("project"));
        }
        finally { mainWindow.Close(); }
    });

    private static void SavePictures(DonorFitWindow window, string folder, string model)
    {
        Directory.CreateDirectory(folder);
        void Save(string view)
        {
            var content = (FrameworkElement)window.Content;
            content.UpdateLayout();
            SoftwareSceneRenderer.ShowIn(window.SceneView);
            content.UpdateLayout();
            var bitmap = new RenderTargetBitmap(
                (int)content.ActualWidth, (int)content.ActualHeight, 96, 96, PixelFormats.Pbgra32);
            bitmap.Render(content);
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(bitmap));
            using var stream = File.Create(Path.Combine(folder, $"{model}-{view}.png"));
            encoder.Save(stream);
        }

        Save("angle");
        SectionChecks.Click(window.FrontButton);
        Save("front");
        SectionChecks.Click(window.SideButton);
        Save("side");
        window.LodTabs.SelectedIndex = 1;
        SectionChecks.Click(window.AngleButton);
        Save("far-angle");
        SectionChecks.Click(window.SideButton);
        Save("far-side");
        window.LodTabs.SelectedIndex = 0;
        window.PartList.SelectedIndex = window.PartList.Items.Count / 2;
        SectionChecks.Click(window.AngleButton);
        ScrollToSelection(window.PartList);
        Save("selected-part");
        window.PartList.SelectedItem = null;
        window.UpdateLayout();
    }

    /// <summary>A list in a window that was never shown ignores ScrollIntoView.</summary>
    private static void ScrollToSelection(ListBox list)
    {
        DependencyObject child = list;
        while (child is not ScrollViewer) child = VisualTreeHelper.GetChild(child, 0);
        var scroll = (ScrollViewer)child;
        double rowHeight = scroll.ExtentHeight / list.Items.Count;
        scroll.ScrollToVerticalOffset(rowHeight * (list.SelectedIndex - 2));
        list.UpdateLayout();
    }

    private static async Task<DonorFitWindow> OpenAsync(
        MechProject project, BridgeClient bridge, ModStudioSettings settings)
    {
        var window = new DonorFitWindow(project, bridge, settings);
        ViewerChecks.Resize((FrameworkElement)window.Content, new Size(1280, 800));
        await window.LoadAsync();
        return window;
    }

    /// <summary>
    /// Opens the window from the mech page. The page turns every exception into a message, so a
    /// failed check inside the window is kept here and thrown again afterwards.
    /// </summary>
    private static async Task VisitThroughPageAsync(
        MechSection editor, Func<DonorFitWindow, Task> use)
    {
        bool opened = false;
        Exception? failure = null;
        editor.ShowDonorFit = window =>
        {
            opened = true;
            try { Visit(window, () => use(window)); }
            catch (Exception error) { failure = error; }
        };
        await editor.FitDonorAsync();
        if (failure is not null) throw new Exception("In the fitting window: " + failure.Message, failure);
        Require(opened, "The mech page did not open the fitting window: " + editor.Status.Text);
    }

    /// <summary>Stands in for ShowDialog: uses the window's controls, then closes it.</summary>
    private static void Visit(DonorFitWindow window, Func<Task> use)
    {
        async Task VisitAsync()
        {
            try
            {
                ViewerChecks.Resize((FrameworkElement)window.Content, new Size(1280, 800));
                await window.LoadAsync();
                await use();
            }
            finally { window.Close(); }
        }

        // Like a dialog, this returns only when the window is done, while WPF keeps working.
        var visit = VisitAsync();
        var frame = new DispatcherFrame();
        visit.ContinueWith(_ => frame.Continue = false, TaskScheduler.Default);
        if (!visit.IsCompleted) Dispatcher.PushFrame(frame);
        visit.GetAwaiter().GetResult();
    }

    private static async Task WaitUntilIdleAsync(DonorFitWindow window, TimeSpan timeout)
    {
        var deadline = DateTime.UtcNow + timeout;
        while (window.IsBusy)
        {
            if (DateTime.UtcNow > deadline)
                throw new TimeoutException("The fitting window is still busy.");
            await Task.Delay(25);
        }
    }

    private static void RequireFitted(DonorFitWindow window) =>
        Require(window.Run is not null && window.ConfirmButton.IsEnabled
            && window.ErrorText.Visibility == Visibility.Collapsed
                && window.ReportText.Text.Length > 0,
            $"The window shows no fit: {window.StatusText.Text} {window.ErrorText.Text}");

    private static void RequireConfirmed(DonorFitWindow window) =>
        Require(window.Confirmed && !window.ConfirmButton.IsEnabled,
            $"Confirm failed: {window.StatusText.Text} {window.ErrorText.Text}");

    internal static void RequireRefusal(Action action, string expected, string message)
    {
        try { action(); }
        catch (Exception error) when (
            error.Message.Contains(expected, StringComparison.OrdinalIgnoreCase)) { return; }
        throw new Exception(message);
    }

    internal static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }
}
