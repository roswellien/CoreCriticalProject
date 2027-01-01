using System.Diagnostics;
using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Threading;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// The brushes of the map section. It paints on a <see cref="TerrainEditor"/>, and after each
/// stroke lets the map builder say what the ground really becomes in the game.
/// </summary>
public partial class MapTerrainPanel : UserControl
{
    private const double RadiusStep = 1.25;

    private static readonly (BrushMode Mode, string Name, string Help)[] Modes =
    [
        (BrushMode.Raise, "Raise", "Lifts the ground while you hold the button."),
        (BrushMode.Lower, "Lower", "Sinks the ground while you hold the button."),
        (BrushMode.Flatten, "Flatten", "Pulls the ground to the height where you start."),
        (BrushMode.Smooth, "Smooth", "Evens out steps and points."),
        (BrushMode.Noise, "Roughen", "Adds bumps of the size below."),
        (BrushMode.Restore, "Restore", "Brings the original ground back.")
    ];

    private static readonly (BrushFalloff Falloff, string Name)[] Falloffs =
    [
        (BrushFalloff.Smooth, "Soft"), (BrushFalloff.Linear, "Even slope"),
        (BrushFalloff.Sharp, "Narrow peak")
    ];

    private readonly DispatcherTimer paintTimer;
    private readonly Stopwatch sinceLastPaint = new();
    private TerrainEditor? editor;
    private CancellationTokenSource? checking;
    private Vector2 brushPlace;
    private IReadOnlyList<string> removableKeys = [];
    private bool isShowingSettings;

    public MapTerrainPanel()
    {
        InitializeComponent();
        isShowingSettings = true;
        RadiusSlider.Minimum = BrushSettings.LeastRadius;
        RadiusSlider.Maximum = BrushSettings.MostRadius;
        StrengthSlider.Minimum = BrushSettings.LeastStrength;
        StrengthSlider.Maximum = BrushSettings.MostStrength;
        foreach (var mode in Modes) ModePicker.Items.Add(mode.Name);
        foreach (var falloff in Falloffs) FalloffPicker.Items.Add(falloff.Name);
        isShowingSettings = false;
        // While the button is held still no mouse event comes, but the brush goes on painting.
        paintTimer = new DispatcherTimer(DispatcherPriority.Input)
        {
            Interval = TimeSpan.FromMilliseconds(16)
        };
        paintTimer.Tick += (_, _) =>
        {
            if (IsButtonHeld()) Paint();
            else Release();
        };
        AskToReset = ShowResetQuestion;
        ShowSettings(new BrushSettings(BrushMode.Raise, 60, 15));
        Show(null);
    }

    /// <summary>The ground the game would have, and the refused points to mark.</summary>
    public event Action<MapTerrain>? TerrainChecked;

    /// <summary>The points of the current ground that were moved by the brush just now.</summary>
    public event Action<IReadOnlyCollection<int>>? PointsPainted;

    /// <summary>The sculpted ground must be shown with the original's triangles.</summary>
    public event Action? TerrainReplaced;

    /// <summary>A refused place to mark on the map.</summary>
    public event Action? RefusalsChanged;

    public BrushSettings Settings { get; private set; } = new(BrushMode.Raise, 60, 15);

    public bool IsPainting => editor?.IsPainting == true;

    public IReadOnlyList<Vector3> RefusedPlaces { get; private set; } = [];

    // Checks replace these, which otherwise need a person, and Python with the game's files.
    internal Func<bool> AskToReset { get; set; }
    internal Func<bool> IsButtonHeld { get; set; } =
        () => Mouse.LeftButton == MouseButtonState.Pressed;

    /// <summary>False while an export reads the saved project, which can't change then.</summary>
    internal Func<bool> CanMoveObjects { get; set; } = () => true;

    /// <summary>Runs the builder on a project document. Null when it can't be run.</summary>
    internal Func<JsonObject, CancellationToken, Task<(MapTerrainCheck Check, MapTerrain Ground)>>?
        CheckGround { get; set; }

    internal Task LastCheck { get; private set; } = Task.CompletedTask;

    public void Show(TerrainEditor? shown)
    {
        StopPainting();
        StopChecking();
        editor = shown;
        IsEnabled = editor is not null;
        ShowRefusals([], []);
        ShowCounts();
        if (editor is null)
        {
            CheckText.Text = "The ground of this base isn't loaded.";
            return;
        }
        editor.Settings = Settings;
        if (editor.Ground.ChangedCount > 0 || editor.Ground.UnknownKeys.Count > 0) ShowNewGround();
        else CheckText.Text = "This is the original ground.";
    }

    /// <summary>Follows undo, redo and other edits of the project.</summary>
    public void ProjectChanged()
    {
        if (editor?.Reload() != true) return;
        StopPainting();
        ShowNewGround();
    }

    public void Press(Vector3? place)
    {
        if (editor is null || place is not { } start) return;
        // The checked ground can have other triangles, and a brush moves the original's points.
        StopChecking();
        TerrainReplaced?.Invoke();
        brushPlace = new Vector2(start.X, start.Z);
        editor.Begin(start);
        sinceLastPaint.Restart();
        paintTimer.Start();
    }

    public void MoveTo(Vector3? place)
    {
        if (!IsPainting || place is not { } next) return;
        brushPlace = new Vector2(next.X, next.Z);
    }

    public void Release()
    {
        if (!IsPainting) return;
        Paint();
        paintTimer.Stop();
        // Whatever End returns, the ground is shown again, so a stroke that changed nothing
        // doesn't leave the panel on "Checking…".
        editor!.End();
        ShowNewGround();
    }

    /// <summary>Takes an unfinished stroke back. Returns false when there is none.</summary>
    public bool CancelStroke()
    {
        if (!IsPainting) return false;
        paintTimer.Stop();
        editor!.CancelStroke();
        ShowNewGround();
        return true;
    }

    /// <summary>
    /// Takes a stroke back and stops the check, without starting a new one, for a section that
    /// is hidden.
    /// </summary>
    public void Pause()
    {
        paintTimer.Stop();
        if (IsPainting) editor!.CancelStroke();
        StopChecking();
    }

    /// <summary>
    /// Checks again for a section that is shown again, when the ground was changed or has
    /// heights that belong to no point.
    /// </summary>
    public void Resume()
    {
        if (editor is null) return;
        if (editor.Ground.ChangedCount > 0 || editor.Ground.UnknownKeys.Count > 0) ShowNewGround();
        else CheckText.Text = "This is the original ground.";
    }

    /// <summary>Moves the objects that had to wait for an export onto the checked ground.</summary>
    public void MoveWaitingObjects() => editor?.FollowChecked();

    public void ChangeRadius(bool larger) =>
        RadiusSlider.Value *= larger ? RadiusStep : 1 / RadiusStep;

    /// <summary>Stops the timer and the check, for a section that is hidden or closing.</summary>
    public void Stop()
    {
        StopPainting();
        StopChecking();
    }

    // Called by the timer. Checks call it with a time of their own.
    internal void Paint(double? seconds = null)
    {
        if (!IsPainting) return;
        double passed = seconds ?? sinceLastPaint.Elapsed.TotalSeconds;
        sinceLastPaint.Restart();
        var moved = editor!.MoveTo(brushPlace, passed);
        if (moved.Count > 0) PointsPainted?.Invoke(moved);
    }

    private void StopPainting()
    {
        paintTimer.Stop();
        if (IsPainting) editor!.CancelStroke();
    }

    private void StopChecking()
    {
        checking?.Cancel();
        checking = null;
    }

    private void ShowNewGround()
    {
        TerrainReplaced?.Invoke();
        ShowCounts();
        LastCheck = CheckAsync();
    }

    private async Task CheckAsync()
    {
        StopChecking();
        ShowRefusals([], editor!.Ground.UnknownKeys);
        if (editor.Ground.ChangedCount == 0 && editor.Ground.UnknownKeys.Count == 0)
        {
            CheckText.Text = "This is the original ground.";
            return;
        }
        if (CheckGround is null)
        {
            CheckText.Text = "The ground wasn't checked, so an export can still refuse it.";
            return;
        }
        using var cancellation = new CancellationTokenSource();
        checking = cancellation;
        CheckText.Text = "Checking what the game makes of this ground…";
        try
        {
            var (check, ground) = await CheckGround(editor.Project.Document, cancellation.Token);
            // A newer stroke makes this answer out of date.
            if (checking != cancellation) return;
            // The checked ground is the one the game would have, so the objects follow it.
            editor.UseChecked(ground, CanMoveObjects());
            TerrainChecked?.Invoke(ground);
            // The copy the builder got had no keys that aren't places, so they're still listed.
            var unknown = check.UnknownKeys.Concat(editor.Ground.UnknownKeys).Distinct().ToList();
            ShowRefusals(check.Refused, unknown);
            CheckText.Text = check.Refused.Count == 0 && unknown.Count == 0
                ? "The game can have this ground, as shown."
                : "The game can't have all of this ground. An export stops on it.";
        }
        catch (Exception error)
        {
            if (checking == cancellation && !cancellation.IsCancellationRequested)
                CheckText.Text = "The ground couldn't be checked. " + error.Message;
        }
        finally
        {
            if (checking == cancellation) checking = null;
        }
    }

    private void ShowRefusals(
        IReadOnlyList<MapTerrainRefusal> refused, IReadOnlyList<string> unknown)
    {
        var texts = refused.Select(refusal => refusal.Message).ToList();
        if (unknown.Count > 0)
            texts.Add($"{unknown.Count} saved heights belong to no point of this base.");
        RefusalList.ItemsSource = texts;
        removableKeys = refused.SelectMany(refusal => refusal.Keys).Concat(unknown).ToList();
        RemoveButton.Visibility = removableKeys.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        RefusedPlaces = editor is null ? [] : refused.SelectMany(refusal => refusal.Keys)
            .SelectMany(editor.Ground.PointsOf).Distinct().Select(PlaceOf).ToList();
        RefusalsChanged?.Invoke();
    }

    private Vector3 PlaceOf(int point)
    {
        var place = editor!.Ground.Place(point);
        // The shown ground can hide the mark, so put it on the checked ground when there is one.
        double height = editor.CheckedHeightAt(place.X, place.Y) ?? editor.Ground.Height(point);
        return new Vector3(place.X, (float)height, place.Y);
    }

    private void ShowCounts()
    {
        int changed = editor?.Ground.ChangedCount ?? 0;
        CountText.Text = changed == 1 ? "1 ground point changed." : $"{changed} ground points changed.";
        ResetButton.IsEnabled = editor is not null
            && (changed > 0 || editor.Ground.UnknownKeys.Count > 0);
    }

    private void RemoveRefused(object sender, RoutedEventArgs e)
    {
        if (editor?.Remove(removableKeys) == true) ShowNewGround();
    }

    private void ResetClicked(object sender, RoutedEventArgs e)
    {
        if (editor is not null && AskToReset() && editor.Reset()) ShowNewGround();
    }

    private bool ShowResetQuestion() => MessageBox.Show(Window.GetWindow(this),
        "Give the whole map its original ground? You can undo this.", "Reset the ground",
        MessageBoxButton.YesNo, MessageBoxImage.Question) == MessageBoxResult.Yes;

    private void SettingChanged(object sender, SelectionChangedEventArgs e) => ReadSettings();

    private void SliderChanged(object sender, RoutedPropertyChangedEventArgs<double> e) =>
        ReadSettings();

    private void ReadSettings()
    {
        // The controls also report the values they get while the XAML is loading.
        if (isShowingSettings || !IsInitialized) return;
        ShowSettings(new BrushSettings(Modes[ModePicker.SelectedIndex].Mode, RadiusSlider.Value,
            StrengthSlider.Value, Falloffs[FalloffPicker.SelectedIndex].Falloff,
            NoiseSizeSlider.Value));
    }

    private void ShowSettings(BrushSettings shown)
    {
        Settings = shown;
        if (editor is not null) editor.Settings = shown;
        isShowingSettings = true;
        var mode = Modes.First(entry => entry.Mode == shown.Mode);
        ModePicker.SelectedIndex = Array.IndexOf(Modes, mode);
        ModeHelp.Text = mode.Help;
        FalloffPicker.SelectedIndex = Array.FindIndex(
            Falloffs, entry => entry.Falloff == shown.Falloff);
        RadiusSlider.Value = shown.Radius;
        RadiusText.Text = $"Radius: {shown.Radius:0} m";
        StrengthSlider.Value = shown.Strength;
        StrengthText.Text = $"Strength: {shown.Strength:0}";
        NoiseSizeSlider.Value = shown.NoiseSize;
        NoiseSizeText.Text = $"Size of one bump: {shown.NoiseSize:0} m";
        NoiseFields.Visibility = shown.Mode == BrushMode.Noise
            ? Visibility.Visible : Visibility.Collapsed;
        isShowingSettings = false;
    }
}
