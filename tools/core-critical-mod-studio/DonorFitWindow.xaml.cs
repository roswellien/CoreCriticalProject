using System.ComponentModel;
using System.Globalization;
using System.Numerics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Viewer;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;

namespace CoreCriticalModStudio;

/// <summary>A part in the list, with the colour its bone has in the view.</summary>
internal sealed record DonorFitPartRow(DonorFitPart Part, SolidColorBrush Swatch)
{
    public string Description => $"{Part.Bone} · {Part.Triangles:N0} triangles";
}

/// <summary>
/// Fits an imported model to an MW3 mech, shows the two side by side and confirms the result.
/// The window only saves to the project it was given; the mech page opens that project again.
/// </summary>
public partial class DonorFitWindow : Window
{
    // Directions to look in, in the viewport's frame: Y is up and both mechs face +X.
    private static readonly Vector3D FrontLook = new(-1, -0.08, 0);
    private static readonly Vector3D SideLook = new(0, -0.08, -1);
    private static readonly Vector3D AngleLook = new(-1, -0.35, -0.55);

    private static readonly Color MotionDonorColour = Color.FromRgb(150, 150, 150);

    private readonly MechProject project;
    private readonly BridgeClient bridge;
    private readonly ModStudioSettings settings;
    private readonly object motionDonorItem = new();
    private IReadOnlyList<Mw3MotionDonor> installedMechs = [];
    private CancellationTokenSource? cancellation;
    private DonorFitRun? run;
    // The choices that the shown fit was made with; null once it may not be confirmed any more.
    private DonorFitChoices? fittedChoices;
    private bool busy;
    private bool closeWhenIdle;
    private bool isClosed;
    private bool showsSide;

    public DonorFitWindow(MechProject project, BridgeClient bridge, ModStudioSettings settings)
    {
        DonorImportFeature.RequireEnabled();
        this.project = project;
        this.bridge = bridge;
        this.settings = settings;
        InitializeComponent();
        SceneView.ItemPicked += item => PartList.SelectedItem = item as DonorFitPartRow
            ?? PartList.SelectedItem;
        SceneView.RenderingFailed += error => ShowError(error.Message);
        Loaded += async (_, _) =>
        {
            SceneView.Start();
            await LoadAsync();
        };
    }

    /// <summary>True once the project has a confirmed fit.</summary>
    public bool Confirmed { get; private set; }

    /// <summary>
    /// True once anything was saved, so the mech page must read the project again.
    /// </summary>
    public bool ProjectChanged { get; private set; }

    internal DonorFitRun? Run => run;
    internal bool IsBusy => busy;

    /// <summary>
    /// Lists the installed mechs and shows the last fit, if it still matches the project.
    /// </summary>
    internal async Task LoadAsync()
    {
        await RunBusyAsync("Looking for your MW3 mechs…", async _ =>
        {
            string stockRoot = bridge.ResolveDonorInputs().StockRoot;
            installedMechs = await Task.Run(() => Mw3MotionDonors.Read(stockRoot));
            MechPicker.ItemsSource = installedMechs;
            ShowSavedChoices();
            var current = await Task.Run(() => DonorFitFlow.LoadCurrent(project));
            if (isClosed) return;
            if (current is null)
            {
                StatusText.Text =
                    "Choose the MW3 mech that moves most like your model, then press Fit.";
                return;
            }
            ShowRun(current);
            StatusText.Text =
                $"Showing {current.Id}. Confirm it, or change something and press Fit.";
        });
    }

    private void ShowSavedChoices()
    {
        var fit = project.Fit!;
        string? saved = fit["motion_donor"]?.GetValue<string>();
        MechPicker.SelectedItem = installedMechs.FirstOrDefault(mech => mech.Name == saved);
        HeightBox.Text = fit["target_height"]?.GetValue<double>()
            .ToString(CultureInfo.CurrentCulture) ?? "";
        TrianglesBox.Text = fit["lod1_target_triangles"]?.GetValue<int>()
            .ToString(CultureInfo.CurrentCulture) ?? "";
        string? facing = fit["source_basis"]?["forward"]?.GetValue<string>();
        FacingPicker.SelectedItem = FacingPicker.Items.OfType<ComboBoxItem>()
            .First(item => (string?)item.Tag == facing);
    }

    /// <summary>
    /// Reads the controls; the message says what to correct when one can't be used.
    /// </summary>
    private DonorFitChoices? ReadChoices(out string? problem)
    {
        problem = null;
        if (MechPicker.SelectedItem is not Mw3MotionDonor mech)
        {
            problem = "Choose an MW3 mech first.";
            return null;
        }
        double? height = null;
        if (!string.IsNullOrWhiteSpace(HeightBox.Text))
        {
            bool isHeight = double.TryParse(HeightBox.Text, NumberStyles.Float,
                CultureInfo.CurrentCulture, out double typed) && typed is > 0 and <= 1e12;
            if (!isHeight)
            {
                problem = "Height must be a number above zero. "
                    + "Leave it empty to use the MW3 mech's height.";
                return null;
            }
            height = typed;
        }
        int? triangles = null;
        if (!string.IsNullOrWhiteSpace(TrianglesBox.Text))
        {
            bool isCount = int.TryParse(
                TrianglesBox.Text, NumberStyles.Integer | NumberStyles.AllowThousands,
                CultureInfo.CurrentCulture, out int typed) && typed is > 0 and <= 1_000_000;
            if (!isCount)
            {
                problem = "Triangles must be a whole number from 1 to 1,000,000. "
                    + "Leave it empty to let Studio choose.";
                return null;
            }
            triangles = typed;
        }
        string? facing = (FacingPicker.SelectedItem as ComboBoxItem)?.Tag as string;
        return new DonorFitChoices(mech.Name, height, triangles, facing);
    }

    private async void StartFit(object sender, RoutedEventArgs e) => await FitAsync();

    internal async Task FitAsync()
    {
        if (busy) return;
        var choices = ReadChoices(out string? problem);
        if (choices is null)
        {
            ShowError(problem!);
            return;
        }
        await RunBusyAsync("Preparing the fit…", async token =>
        {
            // The project now holds newer choices than the fit on screen, even if this one fails.
            fittedChoices = null;
            ProjectChanged = true;
            var progress = new Progress<string>(message =>
            {
                if (busy && !token.IsCancellationRequested) StatusText.Text = message;
            });
            var fitted = await DonorFitFlow.FitAsync(
                project, bridge, settings, choices, installedMechs, progress, token);
            // Cancel can arrive after the last tool has finished.
            token.ThrowIfCancellationRequested();
            if (isClosed) return;
            ShowRun(fitted);
            StatusText.Text =
                $"Fitted {fitted.Id}. Look at both models and the report, then confirm.";
        });
    }

    private async void ConfirmFit(object sender, RoutedEventArgs e) => await ConfirmAsync();

    internal async Task ConfirmAsync()
    {
        if (busy || run is null || !IsShownFitCurrent()) return;
        var reviewed = run;
        await RunBusyAsync("Checking the files and saving the project…", async _ =>
        {
            // Confirming is one short step that either happens completely or not at all.
            CancelButton.IsEnabled = false;
            await Task.Run(() => DonorFitConfirmation.Confirm(project, reviewed, bridge));
            Confirmed = ProjectChanged = true;
            StatusText.Text = $"Confirmed {reviewed.Id}. Your project can be converted now.";
        });
        if (Confirmed && IsVisible) Close();
    }

    /// <summary>Runs one step with its progress, and turns every failure into a message.</summary>
    private async Task RunBusyAsync(string status, Func<CancellationToken, Task> step)
    {
        using var source = new CancellationTokenSource();
        cancellation = source;
        busy = true;
        ShowError(null);
        StatusText.Text = status;
        UpdateButtons();
        try { await step(source.Token); }
        catch (OperationCanceledException) when (source.IsCancellationRequested)
        {
            StatusText.Text = "Cancelled. Your project and earlier fits are unchanged.";
        }
        catch (Exception error)
        {
            StatusText.Text = error is BridgeException
                ? "This model can't be fitted like this yet. The report says what to change."
                : "That didn't work. The report says why.";
            ShowError(DonorFitFlow.Explain(error));
        }
        finally
        {
            cancellation = null;
            busy = false;
            UpdateButtons();
        }
        if (closeWhenIdle) Close();
    }

    private void CancelFit(object sender, RoutedEventArgs e)
    {
        cancellation?.Cancel();
        CancelButton.IsEnabled = false;
        StatusText.Text = "Stopping…";
    }

    private void CloseWindow(object sender, RoutedEventArgs e) => Close();

    protected override void OnClosing(CancelEventArgs e)
    {
        base.OnClosing(e);
        if (!busy) return;
        // Let the running tool stop and tidy up before the window goes away.
        e.Cancel = true;
        closeWhenIdle = true;
        cancellation?.Cancel();
    }

    protected override void OnClosed(EventArgs e)
    {
        base.OnClosed(e);
        isClosed = true;
        SceneView.Dispose();
    }

    private void ChoicesChanged(object sender, EventArgs e)
    {
        // Controls raise this while the window is still being built.
        if (IsInitialized) UpdateButtons();
    }

    private bool IsShownFitCurrent() =>
        fittedChoices is not null && ReadChoices(out _) == fittedChoices;

    private void UpdateButtons()
    {
        ChoicesPanel.IsEnabled = !busy;
        FitButton.IsEnabled = !busy && MechPicker.SelectedItem is not null;
        ConfirmButton.IsEnabled = !busy && !Confirmed && run is not null && IsShownFitCurrent();
        CancelButton.IsEnabled = busy;
        FitProgress.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        FitProgress.IsIndeterminate = busy;
        if (!busy && !Confirmed && run is not null && !IsShownFitCurrent())
            LegendText.Text =
                $"Showing {run.Id}, made with other settings. Press Fit to see the new result.";
        else UpdateLegend();
    }

    private void UpdateLegend() => LegendText.Text = run is null
        ? ""
        : $"In colour: your model. Grey: the MW3 {run.MotionDonor}. Dots are joints, and lines "
            + "show what each one hangs from. In MW3 the feet hang from the hips, not from the legs.";

    private void ShowError(string? message)
    {
        ErrorText.Text = message ?? "";
        ErrorText.Visibility = message is null ? Visibility.Collapsed : Visibility.Visible;
    }

    private void ShowRun(DonorFitRun fitted)
    {
        run = fitted;
        fittedChoices = ReadChoices(out _);
        ReportText.Text = fitted.FormatReport();
        LodTabs.SelectedIndex = 0;
        SceneView.BeginProject(savedView: null);
        ShowParts();
        SceneView.FrameAlong(showsSide ? SideLook : AngleLook);
        UpdateButtons();
    }

    private void LodChanged(object sender, SelectionChangedEventArgs e)
    {
        if (e.Source == LodTabs && run is not null) ShowParts();
    }

    private void DisplayChanged(object sender, RoutedEventArgs e) => ShowScene();

    private void ShowFront(object sender, RoutedEventArgs e) => ShowFrom(FrontLook);
    private void ShowSide(object sender, RoutedEventArgs e) => ShowFrom(SideLook);
    private void ShowAngle(object sender, RoutedEventArgs e) => ShowFrom(AngleLook);

    private void ShowFrom(Vector3D look)
    {
        // From the side, mechs standing shoulder to shoulder would hide each other.
        showsSide = look == SideLook;
        ShowScene();
        SceneView.FrameAlong(look);
    }

    private DonorFitLod CurrentLod => run!.Lods[Math.Clamp(LodTabs.SelectedIndex, 0, 1)];

    private void ShowParts()
    {
        string? selected = (PartList.SelectedItem as DonorFitPartRow)?.Part.Name;
        var colours = ColourBones(run!.Joints.Select(joint => joint.Bone).ToList());
        var rows = CurrentLod.Parts
            .OrderBy(part => part.Bone, StringComparer.Ordinal)
                .ThenByDescending(part => part.Triangles)
            .Select(part => new DonorFitPartRow(part, new SolidColorBrush(colours[part.Bone])))
                .ToList();
        PartsHeading.Text = $"Parts ({rows.Count})";
        PartList.ItemsSource = rows;
        ShowScene();
        PartList.SelectedItem = rows.FirstOrDefault(row => row.Part.Name == selected);
    }

    private void ShowScene()
    {
        if (run is null || PartList.ItemsSource is not IEnumerable<DonorFitPartRow> rows) return;
        bool useBoneColours = BoneColoursBox.IsChecked == true;
        var scene = rows.Select(row => new ViewerMesh(
            row.Part.Geometry, row, useBoneColours ? row.Swatch.Color : null)).ToList();
        if (MotionDonorBox.IsChecked == true)
        {
            var beside = PlaceBeside(
                CurrentLod.MotionDonor, CurrentLod.Parts.Select(part => part.Geometry));
            scene.Add(new ViewerMesh(beside, motionDonorItem, MotionDonorColour));
        }
        SceneView.ShowScene(scene);
        SceneView.ShowSkeleton(JointsBox.IsChecked == true ? DrawJoints(run.Joints) : null);
        SceneView.SelectItem(PartList.SelectedItem);
    }

    private void PartSelected(object sender, SelectionChangedEventArgs e)
    {
        if (PartList.SelectedItem is not null) PartList.ScrollIntoView(PartList.SelectedItem);
        SceneView.SelectItem(PartList.SelectedItem);
    }

    /// <summary>Moves a copy of the MW3 mech next to the model, on the same ground.</summary>
    private MeshGeometry3D PlaceBeside(MeshGeometry3D mech, IEnumerable<MeshGeometry3D> model)
    {
        // Side by side means along Z when seen from the front, and along X from the side.
        Func<Vector3, float> along = showsSide ? point => point.X : point => -point.Z;
        var modelPoints = model.SelectMany(geometry => geometry.Positions!).ToList();
        float modelEnd = modelPoints.Max(along);
        float gap = 0.15f * (modelEnd - modelPoints.Min(along));
        float distance = modelEnd + gap - mech.Positions!.Min(along);
        float drop = modelPoints.Min(point => point.Y) - mech.Positions!.Min(point => point.Y);
        var move = showsSide ? new Vector3(distance, drop, 0) : new Vector3(0, drop, -distance);
        return new MeshGeometry3D
        {
            Positions = new(mech.Positions!.Select(point => point + move)),
            Normals = mech.Normals,
            Indices = mech.Indices
        };
    }

    private static ViewerSkeleton DrawJoints(IReadOnlyList<DonorFitJoint> joints)
    {
        var places = joints.ToDictionary(joint => joint.Bone, joint => joint.Position);
        return new ViewerSkeleton(
            joints.Select(joint => joint.Position).ToList(),
            joints.Where(joint => joint.Parent is not null)
                .Select(joint => (places[joint.Parent!], joint.Position)).ToList());
    }

    /// <summary>
    /// Gives every bone its own colour, away from the orange that marks a selection.
    /// </summary>
    private static Dictionary<string, Color> ColourBones(IReadOnlyList<string> bones)
    {
        const double firstHue = 70;
        const double usableHues = 290;
        // Steps of the golden ratio keep neighbouring bones far apart in colour.
        const double step = 0.618034;
        var colours = new Dictionary<string, Color>();
        for (int index = 0; index < bones.Count; index++)
        {
            double hue = firstHue + usableHues * (index * step % 1);
            double strength = index % 2 == 0 ? 0.62 : 0.38;
            colours[bones[index]] = FromHue(hue % 360, strength);
        }
        return colours;
    }

    private static Color FromHue(double hue, double strength)
    {
        byte Channel(double offset)
        {
            double position = (offset + hue / 60) % 6;
            double amount = Math.Clamp(Math.Min(position, 4 - position), 0, 1);
            return (byte)Math.Round(235 * (1 - strength * amount));
        }
        return Color.FromRgb(Channel(5), Channel(3), Channel(1));
    }
}
