using System.Globalization;
using System.Numerics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Viewer;
using Microsoft.Win32;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// The map view with its toolbar. It loads the ground of a base operation in the background. When
/// that isn't possible it says why over a plain grid, and the map can still be edited.
/// </summary>
public partial class MapViewPanel : UserControl
{
    private readonly ModStudioSettings settings;
    private CancellationTokenSource? loading;
    private MapBases.Base? shownBase;
    private bool isSelectingMode;

    public MapViewPanel() : this(new ModStudioSettings())
    {
    }

    internal MapViewPanel(ModStudioSettings settings)
    {
        this.settings = settings;
        InitializeComponent();
        LoadGround = LoadGroundAsync;
        PickMech3AxFolder = ShowMech3AxPicker;
        View.PointerMoved += ShowPointer;
    }

    /// <summary>Raised when the ground was replaced, by data or by the plain grid.</summary>
    public event Action? GroundChanged;

    public ModStudioLayout? Layout { get; set; }

    /// <summary>The ground that is shown, or null over the plain grid.</summary>
    public MapData? Data { get; private set; }

    public bool IsLoading => loading is not null;

    // Checks replace these two, which need the game and a person.
    internal Func<string, IProgress<string>, CancellationToken, Task<MapData>> LoadGround
    {
        get; set;
    }

    internal Func<string?> PickMech3AxFolder { get; set; }

    /// <summary>Shows a base operation, or an empty view for null.</summary>
    public async Task ShowBaseAsync(MapBases.Base? selected)
    {
        CancelLoading();
        shownBase = selected;
        ShowGround(null);
        if (selected is null)
        {
            HideMessage();
            return;
        }
        if (!selected.Available)
        {
            ShowMessage($"{selected.Title} can't be shown: {selected.Reason} "
                + "The view shows a plain grid.", canRetry: false);
            return;
        }

        using var cancellation = new CancellationTokenSource();
        loading = cancellation;
        var progress = new Progress<string>(text =>
        {
            // A late report must not replace the message of a newer load.
            if (loading == cancellation) ShowMessage(text, canRetry: false, canCancel: true);
        });
        bool isShowing = false;
        try
        {
            ShowMessage($"Loading {selected.Title}…", canRetry: false, canCancel: true);
            var data = await LoadGround(selected.Id, progress, cancellation.Token);
            if (loading != cancellation) return;
            loading = null;
            isShowing = true;
            ShowGround(data);
            if (View.PictureProblem is { } problem) ShowMessage(problem, canRetry: true);
            else if (data.MissingTextures.Count == 0) HideMessage();
            else ShowMessage("Some of the ground has a plain colour, because the game's files don't "
                + $"have these textures: {string.Join(", ", data.MissingTextures)}.", canRetry: false);
        }
        catch (Exception error)
        {
            if (loading != cancellation && !isShowing) return;
            loading = null;
            // Files that were read but can't be drawn must not leave half a map on the screen.
            if (isShowing) ShowGround(null);
            ShowMessage((error is OperationCanceledException ? "Loading was cancelled." : error.Message)
                + " The view shows a plain grid, where new objects get height 0.", canRetry: true);
        }
    }

    public void CancelLoading()
    {
        var cancelled = loading;
        loading = null;
        cancelled?.Cancel();
    }

    public void SetMode(MapViewMode mode)
    {
        View.SetMode(mode);
        isSelectingMode = true;
        ModeSelector.SelectedIndex = (int)mode;
        isSelectingMode = false;
        PictureSwitch.IsChecked = View.ShowPicture;
        ShowPictureProblem();
    }

    public void TogglePicture()
    {
        View.ShowPicture = !View.ShowPicture;
        PictureSwitch.IsChecked = View.ShowPicture;
        ShowPictureProblem();
    }

    private void ShowPictureProblem()
    {
        if (View.PictureProblem is { } problem) ShowMessage(problem, canRetry: true);
    }

    public MapViewState CaptureView()
    {
        var pose = View.CurrentPose;
        var camera = new StudioCamera(
            [pose.Position.X, pose.Position.Y, pose.Position.Z],
            [pose.Look.X, pose.Look.Y, pose.Look.Z], [pose.Up.X, pose.Up.Y, pose.Up.Z]);
        return new MapViewState(View.Mode, camera, pose.Width);
    }

    public void RestoreView(MapViewState saved)
    {
        if (saved.Camera is { } camera)
        {
            View.Restore(saved.Mode, new MapCameraPose(
                new Point3D(camera.Position[0], camera.Position[1], camera.Position[2]),
                new Vector3D(camera.Look[0], camera.Look[1], camera.Look[2]),
                new Vector3D(camera.Up[0], camera.Up[1], camera.Up[2]),
                // Only the free view has no width, and it doesn't use one.
                saved.Width ?? 1000));
        }
        SetMode(saved.Mode);
    }

    public static Vector3 PositionOf(MapObject item) =>
        new((float)item.X, (float)item.Y, (float)item.Z);

    /// <summary>How the map view shows one object of a project.</summary>
    public static MapViewItem ItemFor(MapObject item, bool isSelected)
    {
        var colour = item.IsTrigger ? Colors.MediumPurple : item.IsNav ? Colors.Gold
            : item.Faction switch
            {
                "player" => Colors.LimeGreen,
                "friendly" => Colors.DeepSkyBlue,
                "enemy" => Colors.IndianRed,
                _ => Colors.LightGray
            };
        return new MapViewItem(item, item.AssetType, PositionOf(item), item.YawDegrees, colour,
            isSelected, item.IsTrigger ? item.TriggerRadius : null);
    }

    /// <summary>Asks for the Mech3AX folder, saves it for this computer and loads again.</summary>
    /// <returns>What happened, or null when no folder was chosen.</returns>
    public async Task<string?> SetMech3AxAsync()
    {
        var folder = PickMech3AxFolder();
        if (folder is null) return null;
        if (MapTools.CheckMech3Ax(folder) is { } problem)
        {
            ShowMessage(problem, canRetry: false);
            return problem;
        }
        settings.Mech3Ax = folder;
        settings.Save();
        if (Data is null) await ShowBaseAsync(shownBase);
        return "Mech3AX saved for this computer.";
    }

    private async Task<MapData> LoadGroundAsync(
        string baseOperation, IProgress<string> progress, CancellationToken cancellation)
    {
        var layout = Layout ?? throw new InvalidOperationException("Mod Tools were not found.");
        // Finding the folders reads and hashes files, so it also stays off the window's thread.
        var folders = await Task.Run(() => MapTools.Find(settings, LauncherPaths.DataRoot,
            MapTools.CacheFolder, layout.InstallRoot), cancellation);
        var files = await new MapBridge(layout).PreparePreviewAsync(
            baseOperation, folders, progress, cancellation);
        return await Task.Run(() => MapData.Read(files), cancellation);
    }

    private void ShowGround(MapData? data)
    {
        Data = data;
        View.ShowMap(data);
        // The text named a place on the ground that showed before.
        PointerText.Text = "";
        PictureSwitch.IsEnabled = data is not null;
        PictureSwitch.IsChecked = View.ShowPicture;
        // Enabled only while there is data; the choice itself stays with the view, so another
        // base keeps it.
        OriginalSwitch.IsEnabled = data is not null;
        OriginalSwitch.IsChecked = View.ShowOriginalParts;
        GroundChanged?.Invoke();
    }

    private void ShowMessage(string text, bool canRetry, bool canCancel = false)
    {
        Message.Text = text;
        MessagePanel.Visibility = Visibility.Visible;
        RetryButton.Visibility = canRetry ? Visibility.Visible : Visibility.Collapsed;
        CancelButton.Visibility = canCancel ? Visibility.Visible : Visibility.Collapsed;
        bool needsMech3Ax = !canCancel && shownBase is { Available: true }
            && MapTools.CheckMech3Ax(settings.Mech3Ax) is not null;
        SetMech3AxButton.Visibility = needsMech3Ax ? Visibility.Visible : Visibility.Collapsed;
    }

    private void HideMessage() => MessagePanel.Visibility = Visibility.Collapsed;

    internal void ShowPointer(MapPointer pointer)
    {
        string place = pointer.Ground is { } ground
            ? string.Create(CultureInfo.InvariantCulture,
                $"X {ground.X:F0}   Z {ground.Z:F0}   height {ground.Y:F1} m   ")
            : "";
        // A building in front of the sky has no ground behind it, but still has a note.
        PointerText.Text = (place + OriginalPartNote(pointer.Original)).TrimEnd();
    }

    // What the pointer's part of the original map adds to the position line.
    private static string OriginalPartNote(MapOriginalPart? original)
    {
        if (original is null) return "";
        return "Part of the original map. It can't be moved."
            + (original.IsUncertain ? " It may be missing when a mission starts." : "");
    }

    private void ModeSelected(object sender, SelectionChangedEventArgs e)
    {
        // The first selection happens while the XAML is still loading.
        if (!isSelectingMode && IsInitialized) SetMode((MapViewMode)ModeSelector.SelectedIndex);
    }

    private void FitWholeMap(object sender, RoutedEventArgs e) => View.FitMap();

    private void PictureSwitched(object sender, RoutedEventArgs e)
    {
        View.ShowPicture = PictureSwitch.IsChecked == true;
        ShowPictureProblem();
    }

    private void OriginalSwitched(object sender, RoutedEventArgs e)
    {
        View.ShowOriginalParts = OriginalSwitch.IsChecked == true;
        // The text can name a part that no longer shows. The next pointer move fills it again.
        PointerText.Text = "";
    }

    private void CancelClicked(object sender, RoutedEventArgs e) => loading?.Cancel();

    private async void RetryClicked(object sender, RoutedEventArgs e) =>
        await ShowBaseAsync(shownBase);

    private async void SetMech3AxClicked(object sender, RoutedEventArgs e)
    {
        try { await SetMech3AxAsync(); }
        catch (Exception error) { ShowMessage(error.Message, canRetry: true); }
    }

    private string? ShowMech3AxPicker()
    {
        var picker = new OpenFolderDialog { Title = "Select the folder with Mech3AX's programs" };
        // With an owner, Studio can't be closed behind the picker.
        return picker.ShowDialog(Window.GetWindow(this)) == true ? picker.FolderName : null;
    }
}
