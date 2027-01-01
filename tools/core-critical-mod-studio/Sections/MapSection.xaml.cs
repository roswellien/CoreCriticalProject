using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Viewer;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// Edits one map project: its header fields with live MapRules errors, its base operation and
/// its object list. Every edit goes through the project's MapHistory, so Undo and Redo act on
/// the project as a whole, not on single controls.
/// </summary>
public partial class MapSection : UserControl, IStudioSection
{
    private const double RefusedMarkRadius = 12;

    private bool loadingEditors;
    private bool writingFromEditor;

    private MapEditor? editor;
    private TerrainEditor? terrainEditor;
    // One token for the section's own background reads, cancelled when it is shut down.
    private readonly CancellationTokenSource sectionCancellation = new();
    private readonly Dictionary<string, Task<MapLightingChoices>> lightingChoices = [];
    private string? lightingBase;
    private MapEditor? checkedForOldLighting;
    private MapLighting? oldLighting;
    private MapLoadoutChoices? loadoutChoices;
    private bool loadoutChoicesTried;
    private bool putsObjectsOnGround;
    private bool isActive;
    private string? baseInView;
    private Action? showLighting;
    private bool restoresSavedView;

    public MapSection()
    {
        InitializeComponent();
        PopulateBasePicker();
        MapView.GroundChanged += GroundChanged;
        MapView.View.PointerPressed += PointerPressed;
        MapView.View.PointerMoved += PointerMoved;
        MapView.View.PointerReleased += _ => EndDrag();
        Outliner.ZoomRequested += ShowSelectionInView;
        AskToChangeBase = ShowBaseQuestion;
        TerrainPanel.CheckGround = CheckGroundAsync;
        TerrainPanel.PointsPainted += ShowPaintedPoints;
        TerrainPanel.TerrainReplaced += ShowSculptedGround;
        TerrainPanel.TerrainChecked += ShowTerrain;
        TerrainPanel.RefusalsChanged += ShowObjects;
        TerrainPanel.CanMoveObjects = () => !IsBusy;
        AtmospherePanel.LightChanged += light => MapView.View.SetLight(light);
        LoadLightingChoices = (baseOperation, cancellation) =>
            new MapBridge(RequireLayout()).DescribeLightingAsync(baseOperation, cancellation);
        // Checks replace these, which need Python and the game.
        FindMapFolders = () => MapTools.Find(new ModStudioSettings(), LauncherPaths.DataRoot,
            MapTools.CacheFolder, RequireLayout().InstallRoot);
        LoadLoadoutChoices = (folders, cancellation) =>
            new MapBridge(RequireLayout()).LoadoutChoicesAsync(folders, cancellation);
        LoadoutCheck = CheckLoadoutAsync;
        MapView.GroundChanged += () => _ = LoadLoadoutChoicesAsync();
        MissionPanel.Loadout.Check = (drop, cancellation) => LoadoutCheck(drop, cancellation);
        ExportPanel.Save = SaveProject;
        ExportPanel.Failed += ShowError;
        ExportPanel.Reported += ShowStatus;
        ExportPanel.ObjectRequested += SelectObject;
        MissionPanel.ObjectRequested += SelectObject;
        MissionPanel.Refused += ShowStatus;
        MissionPanel.SelectedObject = () => editor?.Selection is [var only] ? only : null;
        ExportPanel.BusyChanged += ShowBusy;
        MapView.View.RenderingFailed += ShowError;
    }

    public event Action? BusyChanged;

    /// <summary>Raised once a project has replaced the previous one.</summary>
    public event Action<StudioProject>? ProjectOpened;

    /// <summary>Raised when the undo/redo buttons' availability or labels change.</summary>
    internal event Action? UndoStateChanged;

    internal MapProject? Project { get; private set; }

    /// <summary>Selects, places and moves the objects of the open project.</summary>
    internal MapEditor? Editor => editor;

    // Checks replace this dialog, which would otherwise wait for a person.
    internal Func<string, bool> AskToChangeBase { get; set; }

    // Checks replace this, because it needs Python.
    internal Func<string, CancellationToken, Task<MapLightingChoices>> LoadLightingChoices
    {
        get; set;
    }

    // Checks replace these, which need the game's folders, Python and the prepared cache.
    internal Func<MapToolFolders> FindMapFolders { get; set; }
    internal Func<MapToolFolders, CancellationToken, Task<MapLoadoutChoices>> LoadLoadoutChoices
    {
        get; set;
    }
    internal Func<JsonObject, CancellationToken, Task<MapLoadoutCheck>> LoadoutCheck { get; set; }
    public StudioProject? OpenProject => Project;

    // Text that is still being typed isn't in the project yet, but closing would lose it too.
    public bool HasUnsavedChanges => Project is not null && (Project.IsDirty
        || Inspector.HasTyping || AtmospherePanel.HasTyping || MissionPanel.Loadout.HasTyping);
    public bool IsBusy => ExportPanel.IsBusy;
    internal bool IsClosed { get; private set; }

    public ModStudioLayout? Layout
    {
        get => MapView.Layout;
        set => MapView.Layout = ExportPanel.Layout = value;
    }

    internal bool CanUndo => !IsBusy && Project?.History.CanUndo == true;
    internal bool CanRedo => !IsBusy && Project?.History.CanRedo == true;

    /// <summary>
    /// Starts the map view, and reads the ground if that hasn't happened yet. A hidden section
    /// uses no graphics device, and never starts reading game files.
    /// </summary>
    public void SetActive(bool active)
    {
        isActive = active;
        if (!active)
        {
            // A stroke is taken back and a check stopped, but no new check is started.
            TerrainPanel.Pause();
            MapView.View.Stop();
            return;
        }
        MapView.View.Start();
        ShowBaseInView();
        TerrainPanel.Resume();
    }

    /// <summary>Releases the section. The window calls this once it is certain to close.</summary>
    public void Shutdown()
    {
        if (IsClosed) return;
        IsClosed = true;
        // The section's own reads stop with it.
        sectionCancellation.Cancel();
        DetachProject();
        MissionPanel.Loadout.Close();
        ExportPanel.Close();
        TerrainPanel.Stop();
        MapView.CancelLoading();
        MapView.View.Dispose();
        Project = null;
    }

    /// <param name="isNew">
    /// A new map's objects have no height yet, so they go onto the ground once it is loaded.
    /// </param>
    internal Task UseProjectAsync(
        MapProject opened, IReadOnlyList<string>? importNotes = null, bool isNew = false)
    {
        ArgumentNullException.ThrowIfNull(opened);
        DetachProject();
        Project = opened;
        Outliner.FilterBox.Text = "";
        opened.Changed += ProjectChanged;
        baseInView = null;
        restoresSavedView = true;
        putsObjectsOnGround = isNew && opened.Objects.Count > 0;
        // First, because the lighting can be corrected right away and then says so in the status.
        ShowOpeningNotes(importNotes);
        UseEditor(new MapEditor(opened));
        ExportPanel.Show(opened);
        LoadProjectEditors();
        UpdateUndoRedo();
        ShowBaseInView();
        ProjectOpened?.Invoke(opened);
        BusyChanged?.Invoke();
        return Task.CompletedTask;
    }

    /// <summary>Closes the open map project and resets the section to its empty state.</summary>
    public void CloseProject()
    {
        if (Project is null) return;
        DetachProject();
        Project = null;
        UseEditor(null);
        MissionPanel.Loadout.Close();
        ExportPanel.Show(null);
        ShowBaseInView();
        Outliner.FilterBox.Text = "";
        LoadProjectEditors();
        UpdateUndoRedo();
        Details.Text = "";
        Status.Text = "Create or open a map project to begin.";
        BusyChanged?.Invoke();
    }

    public bool SaveProject()
    {
        if (Project is null) return true;
        try
        {
            Inspector.CommitPending();
            AtmospherePanel.CommitPending();
            MissionPanel.CommitPending();
            StoreView();
            // MapRules problems stay visible but do not block saving; they stop a later export.
            Project.Save();
            Status.Text = "Map saved.";
            return true;
        }
        catch (Exception error)
        {
            ShowError(error);
            return false;
        }
    }

    public void ShowStatus(string message) => Status.Text = message;

    public void ShowError(Exception error)
    {
        Status.Text = error.Message;
        Details.Text = error.ToString();
    }

    internal void UndoStep()
    {
        if (Project is null) return;
        // An unfinished brush stroke is the newest change, so it goes back first.
        if (TerrainPanel.CancelStroke())
        {
            ShowStatus("The brush stroke was taken back.");
            return;
        }
        if (!CanUndo) return;
        // Undo and Redo move the history without recording a new step; the Changed handler
        // below refreshes the fields from the project.
        var step = Project.History.UndoLabel;
        Project.History.Undo();
        ShowStatus($"Undone: {step}.");
    }

    internal void RedoStep()
    {
        if (Project is null) return;
        // An unfinished brush stroke is the newest change, so it goes back first.
        if (TerrainPanel.CancelStroke())
        {
            ShowStatus("The brush stroke was taken back.");
            return;
        }
        if (!CanRedo) return;
        var step = Project.History.RedoLabel;
        Project.History.Redo();
        ShowStatus($"Done again: {step}.");
    }

    // The ground loads in the background. The panel shows its progress and its problems.
    private void ShowBaseInView()
    {
        if (Project is null)
        {
            baseInView = null;
            _ = MapView.ShowBaseAsync(null);
        }
        else if (isActive)
        {
            LoadBaseInView();
        }
    }

    // Checks call this directly, because an active section also starts the graphics device.
    internal void LoadBaseInView()
    {
        // Undo and redo reach this after every step, and most don't change the base.
        if (baseInView == Project!.BaseOperation) return;
        baseInView = Project.BaseOperation;
        _ = MapView.ShowBaseAsync(MapBases.Find(baseInView));
    }

    private async Task LoadLoadoutChoicesAsync()
    {
        // Loading the ground prepares the game data that the choices come from. They are the same
        // for every base, so they are read once.
        if (loadoutChoicesTried || Project is null || MapView.Data is null) return;
        loadoutChoicesTried = true;
        try
        {
            var folders = await Task.Run(FindMapFolders, sectionCancellation.Token);
            // The section can be shut down while the folders are being found.
            if (sectionCancellation.IsCancellationRequested) return;
            loadoutChoices = await LoadLoadoutChoices(folders, sectionCancellation.Token);
            if (sectionCancellation.IsCancellationRequested) return;
            if (Project is not null) MissionPanel.Loadout.SetChoices(loadoutChoices);
        }
        catch (Exception error)
        {
            // A section that is closing shows no error.
            if (sectionCancellation.IsCancellationRequested) return;
            // The next ground that is shown tries again.
            loadoutChoicesTried = false;
            if (Project is not null) MissionPanel.Loadout.SetChoices(null, error.Message);
        }
    }

    // The loadout check reads a saved drop_config, so it gets a copy in a temporary file that is
    // deleted afterwards.
    private async Task<MapLoadoutCheck> CheckLoadoutAsync(
        JsonObject dropConfig, CancellationToken cancellation)
    {
        var bridge = new MapBridge(RequireLayout());
        var folder = Directory.CreateTempSubdirectory("mod-studio-loadout-").FullName;
        try
        {
            var file = Path.Combine(folder, "drop_config.json");
            await File.WriteAllTextAsync(file, dropConfig.ToJsonString(), cancellation);
            return await bridge.CheckLoadoutAsync(file, MapTools.CacheFolder, cancellation);
        }
        finally
        {
            // A cancelled check can still hold its file for a moment. The check's own result
            // matters more than a small file left in the temporary folder.
            try { Directory.Delete(folder, recursive: true); }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
        }
    }

    private void UseEditor(MapEditor? next)
    {
        if (editor is not null)
        {
            editor.SelectionChanged -= SelectionChanged;
            editor.PlacingChanged -= PlacingChanged;
            editor.Refused -= ShowStatus;
        }
        editor = next;
        oldLighting = null;
        terrainEditor = null;
        MapView.View.ShowGhost(null);
        TerrainPanel.Show(null);
        MapSupport? support = null;
        string? supportProblem = null;
        if (editor is not null)
        {
            editor.SelectionChanged += SelectionChanged;
            editor.PlacingChanged += PlacingChanged;
            editor.Refused += ShowStatus;
            try { support = MapSupport.Load(RequireLayout()); }
            catch (Exception error) when (error is IOException or InvalidDataException
                or InvalidOperationException)
            {
                // The map can still be edited, but nothing may claim to work in the game.
                supportProblem = "Studio can't tell what works in the game. " + error.Message;
            }
        }
        Palette.Show(editor, support, supportProblem);
        Outliner.Show(editor, support);
        Inspector.Show(editor, support);
        MissionPanel.Show(
            editor is null ? null : new MapMission(editor.Project), support, supportProblem);
        MissionPanel.Loadout.Show(editor is null ? null : new MapLoadout(editor.Project), support,
            loadoutChoices);
        showLighting = () => _ = ShowLightingAsync(editor, support, supportProblem);
        showLighting();
    }

    private async Task ShowLightingAsync(
        MapEditor? shown, MapSupport? support, string? supportProblem)
    {
        AtmospherePanel.Show(null, null);
        lightingBase = shown?.Project.BaseOperation;
        if (shown is null || lightingBase is not { } wantedBase) return;
        // The base can change while its presets are still being read, and the section can close.
        bool IsStillWanted() => !IsClosed && editor == shown && lightingBase == wantedBase;
        try
        {
            // They belong to the installed map tools, so they are read only once for each base;
            // a second project on the same base shares the one running request.
            if (!lightingChoices.TryGetValue(wantedBase, out var request))
                lightingChoices[wantedBase] = request =
                    LoadLightingChoices(wantedBase, sectionCancellation.Token);
            MapLightingChoices choices;
            try
            {
                choices = await request;
            }
            catch
            {
                // A failed request is taken out again, so the next base or project tries again.
                lightingChoices.Remove(wantedBase);
                throw;
            }
            if (!IsStillWanted()) return;
            var lighting = new MapLighting(shown.Project, choices);
            AtmospherePanel.Show(lighting, support, supportProblem);
            // Only once after opening: who undoes the correction wants the old values.
            if (checkedForOldLighting == shown) return;
            checkedForOldLighting = shown;
            oldLighting = lighting;
            CorrectOldLighting();
        }
        catch (Exception error)
        {
            if (IsStillWanted())
                AtmospherePanel.Show(null, null, "The lighting can't be edited. " + error.Message);
        }
    }

    private void CorrectOldLighting()
    {
        // An export reads the saved files, so the map can't change until it's done.
        if (oldLighting is not { } lighting || IsBusy) return;
        oldLighting = null;
        lighting.UseCorrected();
        if (lighting.CorrectedNote is { } note) ShowStatus(note);
    }

    private ModStudioLayout RequireLayout() =>
        Layout ?? throw new InvalidOperationException("Mod Tools were not found.");

    private void SelectionChanged()
    {
        ShowObjects();
        // A goal can take the selected object as its target, so the Mission tab stays open.
        if (editor!.Selection.Count > 0 && !MissionTab.IsSelected) ObjectTab.IsSelected = true;
        MissionPanel.ShowSelected(editor.Selection is [var only] ? only.AssetId : null);
    }

    private void PlacingChanged()
    {
        if (editor?.PlacingType is null) MapView.View.ShowGhost(null);
    }

    private void SelectObject(string id)
    {
        if (editor?.Project.Objects.FirstOrDefault(item => item.AssetId == id) is not { } wanted)
            return;
        var tabInUse = RightTabs.SelectedItem;
        editor.Select([wanted]);
        ShowSelectionInView();
        // Selecting brings the Object tab forward, but the list that was clicked is in use.
        RightTabs.SelectedItem = tabInUse;
    }

    // An export reads the saved files, so the map can't change until it's done.
    private void ShowBusy()
    {
        if (IsBusy) TerrainPanel.CancelStroke();
        LeftTabs.IsEnabled = Inspector.IsEnabled = AtmosphereTab.IsEnabled
            = MissionTab.IsEnabled = !IsBusy;
        PutNewObjectsOnGround();
        if (!IsBusy) TerrainPanel.MoveWaitingObjects();
        UpdateUndoRedo();
        CorrectOldLighting();
        BusyChanged?.Invoke();
    }

    private void PointerPressed(MapPointer pointer)
    {
        if (IsBusy) return;
        if (TerrainTab.IsSelected)
        {
            TerrainPanel.Press(pointer.Ground);
            return;
        }
        editor?.PointerDown(pointer.Ground, pointer.Item as MapObject,
            (pointer.Modifiers & (ModifierKeys.Shift | ModifierKeys.Control)) != 0);
    }

    private void PointerMoved(MapPointer pointer)
    {
        if (editor is null) return;
        if (TerrainTab.IsSelected)
        {
            // First, or a stroke that ended elsewhere would be drawn on to this place.
            if (!TerrainPanel.IsButtonHeld()) TerrainPanel.Release();
            TerrainPanel.MoveTo(pointer.Ground);
            MapView.View.ShowBrush(pointer.Ground, TerrainPanel.Settings.Radius);
            return;
        }
        if (editor.PlacingType is { } type)
        {
            MapView.View.ShowGhost(pointer.Ground is { } place
                ? new MapViewItem(type, type, place, 0, Colors.Cyan, false) : null);
            return;
        }
        // The button can be let go outside the window, where no event tells of it.
        if (Mouse.LeftButton == MouseButtonState.Released) EndDrag();
        else editor.PointerMove(pointer.Ground);
    }

    private void LeftTabChanged(object sender, SelectionChangedEventArgs e)
    {
        // The lists inside the tabs raise this event too, and the first tab is chosen while the
        // XAML is still loading.
        if (!IsInitialized || e.OriginalSource != LeftTabs || TerrainTab.IsSelected) return;
        TerrainPanel.CancelStroke();
        MapView.View.ShowBrush(null, 0);
    }

    private void ShowPaintedPoints(IReadOnlyCollection<int> points)
    {
        if (MapView.View.Ground is not { } shown) return;
        foreach (int point in points)
            shown.SetHeight(point, (float)terrainEditor!.Ground.Height(point));
        MapView.View.RefreshGround();
    }

    private void ShowSculptedGround()
    {
        if (terrainEditor is not null) ShowTerrain(terrainEditor.CurrentTerrain);
    }

    private void ShowTerrain(MapTerrain terrain)
    {
        MapView.View.ShowTerrain(terrain);
        if (editor is not null) editor.SetGround(MapView.View.Ground, MapView.Data?.ObjectShapes);
        Inspector.RefreshGround();
        ShowObjects();
    }

    // The builder reads a project from a folder, and the map may not be saved yet, so it gets a
    // copy with only what the ground needs.
    private async Task<(MapTerrainCheck, MapTerrain)> CheckGroundAsync(
        JsonObject document, CancellationToken cancellation)
    {
        var bridge = new MapBridge(RequireLayout());
        var copy = (JsonObject)document.DeepClone();
        copy["assets"] = new JsonArray();
        // The export reads the saved file, so the check gets the resolved base operation, as
        // Save writes it. A name BaseOperation doesn't know is kept as it is.
        copy["base_operation"] = Project!.BaseOperation;
        // A key of height_modifications that isn't a place, such as "here", makes the builder
        // refuse the whole file, so it is taken out of the copy.
        if (copy["terrain"] is JsonObject terrainCopy
            && terrainCopy[SculptGround.HeightsField] is JsonObject heights)
        {
            foreach (var key in heights.Select(pair => pair.Key).ToList())
                if (!SculptGround.IsPlaceKey(key)) heights.Remove(key);
        }
        var folder = Directory.CreateTempSubdirectory("mod-studio-ground-").FullName;
        try
        {
            await File.WriteAllTextAsync(
                Path.Combine(folder, "project.json"), copy.ToJsonString(), cancellation);
            var check = await bridge.CheckTerrainAsync(
                folder, folder, MapTools.CacheFolder, cancellation);
            return (check, await Task.Run(
                () => MapData.ReadTerrainFile(check.TerrainFile), cancellation));
        }
        finally { Directory.Delete(folder, recursive: true); }
    }

    private void EndDrag()
    {
        TerrainPanel.Release();
        if (editor is null) return;
        bool hasDragged = editor.IsDragging;
        editor.PointerUp();
        if (!hasDragged) return;
        // The list waits for the end of a drag, because filling it takes longer than a mouse move.
        Outliner.Refresh();
    }

    internal void ShowSelectionInView()
    {
        if (editor is not { Selection.Count: > 0 }) return;
        var places = editor.Selection.Select(MapViewPanel.PositionOf).ToList();
        var least = places.Aggregate(Vector3.Min);
        var most = places.Aggregate(Vector3.Max);
        const double leastSize = 80;
        MapView.View.LookAt((least + most) / 2,
            Math.Max(leastSize, Math.Max(most.X - least.X, most.Z - least.Z) * 1.5));
    }

    // An export needs the project to stay as it is saved, so this waits until the export is over.
    private void PutNewObjectsOnGround()
    {
        if (!putsObjectsOnGround || IsBusy || editor?.Ground is null) return;
        putsObjectsOnGround = false;
        bool isUntouched = editor.Project.History is { CanUndo: false, CanRedo: false };
        var opened = Status.Text;
        editor.SetOnGround(editor.Project.Objects);
        // This finishes making the map, so it isn't an edit that the user could undo.
        if (!isUntouched) return;
        editor.Project.History.Clear();
        ShowStatus(opened);
    }

    private void GroundChanged()
    {
        if (editor is not null)
        {
            editor.SetGround(MapView.View.Ground, MapView.Data?.ObjectShapes);
            editor.Area = MapView.Data?.Terrain.Area;
            terrainEditor = MapView.Data is { } loaded
                ? new TerrainEditor(
                    editor.Project, loaded.Terrain, loaded.ObjectShapes) : null;
            TerrainPanel.Show(terrainEditor);
            PutNewObjectsOnGround();
        }
        Inspector.IsNorthPositiveZ = MapView.Data?.Recon.IsNorthPositiveZ;
        Inspector.RefreshGround();
        Outliner.Refresh();
        ShowObjects();
        // A camera only fits the ground it was saved over, so it waits for that ground.
        if (!restoresSavedView || Project is null || MapView.Data is null) return;
        restoresSavedView = false;
        MapView.RestoreView(MapViewState.Parse(Project.Studio));
    }

    /// <summary>Asks where Mech3AX is. It works without a project, like the Blender setting.</summary>
    internal Task<string?> SetMech3AxAsync() => MapView.SetMech3AxAsync();

    private void StoreView()
    {
        // Without the ground the camera is not the one the project was saved with, so keep that.
        if (MapView.Data is not null && !restoresSavedView)
            Project!.SetStudioView(MapView.CaptureView().ToJson());
    }

    private void ShowObjects()
    {
        var objects = Project?.Objects ?? [];
        var items = objects.Select(item => MapViewPanel.ItemFor(
            item, editor?.Selection.Contains(item) == true));
        var refused = TerrainPanel.RefusedPlaces.Select(place => new MapViewItem(
            place, "refused ground", place, 0, Colors.Red, false, RefusedMarkRadius));
        MapView.View.ShowItems([.. items, .. refused]);
        // The game visits the nav points in the order of the project, not by name.
        var route = objects.Where(item => item.IsSpawn).Take(1)
            .Concat(objects.Where(item => item.IsNav));
        MapView.View.ShowRoute(route.Select(MapViewPanel.PositionOf).ToList());
    }

    private void DetachProject()
    {
        if (Project is not null) Project.Changed -= ProjectChanged;
        editor?.Close();
    }

    private void PopulateBasePicker()
    {
        BasePicker.Items.Clear();
        foreach (var entry in MapBases.All)
            BasePicker.Items.Add(new MapBaseOption(entry));
    }

    private void SelectBase(string baseOperation)
    {
        // The project's own base stays selected even when it is not available any more.
        BasePicker.SelectedItem = BasePicker.Items.Cast<MapBaseOption>()
            .FirstOrDefault(option => option.Entry.Id == baseOperation);
    }

    private void LoadProjectEditors()
    {
        loadingEditors = true;
        try
        {
            if (Project is null)
            {
                TitleEditor.Text = "";
                PackIdEditor.Text = "";
                AuthorEditor.Text = "";
                VersionEditor.Text = "";
                DescriptionEditor.Text = "";
                BasePicker.SelectedItem = null;
            }
            else
            {
                TitleEditor.Text = Project.Title;
                PackIdEditor.Text = Project.Id;
                AuthorEditor.Text = Project.Author;
                VersionEditor.Text = Project.Version;
                DescriptionEditor.Text = Project.Description;
                SelectBase(Project.BaseOperation);
            }
        }
        finally { loadingEditors = false; }
        UpdateFieldErrors();
    }

    private void UpdateFieldErrors()
    {
        if (Project is null)
        {
            TitleError.Text = PackIdError.Text = AuthorError.Text = VersionError.Text =
                DescriptionError.Text = BaseError.Text = "";
            return;
        }
        TitleError.Text = MapRules.CheckTitle(TitleEditor.Text) ?? "";
        PackIdError.Text = MapRules.CheckId(PackIdEditor.Text) ?? "";
        AuthorError.Text = MapRules.CheckAuthor(AuthorEditor.Text) ?? "";
        VersionError.Text = MapRules.CheckVersion(VersionEditor.Text) ?? "";
        DescriptionError.Text = MapRules.CheckDescription(DescriptionEditor.Text) ?? "";
        var currentBase = MapBases.Find(Project.BaseOperation);
        BaseError.Text = currentBase is { Available: false } ? currentBase.Reason ?? "" : "";
    }

    private void FieldEdited(object sender, TextChangedEventArgs e)
    {
        if (loadingEditors || Project is null) return;
        writingFromEditor = true;
        try
        {
            // Each property records one merged history step per field, so all the typing in
            // one field stays a single undo step until the field loses focus.
            if (ReferenceEquals(sender, TitleEditor)) Project.Title = TitleEditor.Text;
            else if (ReferenceEquals(sender, PackIdEditor)) Project.Id = PackIdEditor.Text;
            else if (ReferenceEquals(sender, AuthorEditor)) Project.Author = AuthorEditor.Text;
            else if (ReferenceEquals(sender, VersionEditor)) Project.Version = VersionEditor.Text;
            else if (ReferenceEquals(sender, DescriptionEditor))
                Project.Description = DescriptionEditor.Text;
        }
        finally { writingFromEditor = false; }
        UpdateFieldErrors();
    }

    // Losing focus ends the merged step, so typing in the next field starts a new step.
    private void FieldLostFocus(object sender, RoutedEventArgs e) => Project?.History.BreakMerge();

    private void BaseSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (loadingEditors || Project is null) return;
        if (BasePicker.SelectedItem is MapBaseOption option
            && option.Entry.Available
            && option.Entry.Id != Project.BaseOperation)
        {
            if (Project.Objects.Count == 0 || AskToChangeBase(option.Entry.Title))
                Project.SetBaseOperation(option.Entry.Id);
            else
                LoadProjectEditors();
        }
        UpdateFieldErrors();
    }

    private void ProjectChanged()
    {
        if (Project is not null && !writingFromEditor)
        {
            // Undo, redo and the menu/keyboard edits refresh the editors and the object list
            // from the project without recording new steps.
            LoadProjectEditors();
            ShowBaseInView();
            ShowObjects();
            // Comparing the saved heights takes too long for each step of a drag.
            if (editor?.IsDragging != true) TerrainPanel.ProjectChanged();
            // A time of day puts the sun somewhere else on another base.
            if (lightingBase != Project.BaseOperation) showLighting?.Invoke();
            else AtmospherePanel.Refresh();
            if (editor?.IsDragging != true) MissionPanel.Refresh();
        }
        // Undo and redo say it in their own words afterwards.
        if (Project?.History.UndoLabel is { } step) ShowStatus($"Last change: {step}.");
        UpdateUndoRedo();
    }

    private void UpdateUndoRedo()
    {
        bool canUndo = CanUndo;
        bool canRedo = CanRedo;
        UndoButton.IsEnabled = canUndo;
        RedoButton.IsEnabled = canRedo;
        UndoButton.ToolTip = canUndo ? $"Undo: {Project!.History.UndoLabel}" : "Nothing to undo";
        RedoButton.ToolTip = canRedo ? $"Redo: {Project!.History.RedoLabel}" : "Nothing to redo";
        bool hasProject = Project is not null && !IsBusy;
        FieldsPanel.IsEnabled = hasProject;
        BasePicker.IsEnabled = hasProject;
        UndoStateChanged?.Invoke();
    }

    private void ShowOpeningNotes(IReadOnlyList<string>? importNotes)
    {
        var notes = new List<string>();
        if (importNotes is not null) notes.AddRange(importNotes);
        if (Project is not null) notes.AddRange(Project.OpeningNotes);
        if (notes.Count == 0)
        {
            Status.Text = importNotes is null ? "Map opened." : "Map imported.";
            Details.Text = "";
            return;
        }
        Status.Text = (importNotes is null ? "Map opened." : "Map imported.")
            + " " + string.Join(" ", notes);
        Details.Text = string.Join(Environment.NewLine, notes);
    }

    private bool ShowBaseQuestion(string title) => MessageBox.Show(Window.GetWindow(this),
        $"Change the base to {title}? The objects keep their positions, so some can end up outside "
            + "the new ground. You can undo this.", "Change base operation",
        MessageBoxButton.YesNo, MessageBoxImage.Question) == MessageBoxResult.Yes;

    private void UndoClick(object sender, RoutedEventArgs e) => UndoStep();

    private void RedoClick(object sender, RoutedEventArgs e) => RedoStep();

    // In this section Ctrl+Z/Ctrl+Y drive the project's history even inside a text box, whose
    // own text undo would otherwise win the key. Other sections keep their boxes' own undo.
    private void SectionPreviewKeyDown(object sender, KeyEventArgs e)
    {
        bool isPlainKey = Keyboard.Modifiers == ModifierKeys.None;
        // The filters aren't part of the map, so they keep the undo of their own text.
        bool isFiltering = Outliner.FilterBox.IsKeyboardFocusWithin
            || Palette.SearchBox.IsKeyboardFocusWithin;
        if (!isFiltering && HandleShortcut(e.Key, Keyboard.Modifiers)
            || HandleEditKey(e.Key, Keyboard.Modifiers, HasOwnKeys(e.OriginalSource))
            || isPlainKey && HandleViewKey(
                e.Key, TakesLetters(e.OriginalSource), MapView.View.IsKeyboardFocusWithin))
            e.Handled = true;
    }

    // Returns true when the key was handled as a project undo/redo. Split from the event
    // handler so the checks can drive it with explicit modifiers.
    internal bool HandleShortcut(Key key, ModifierKeys modifiers)
    {
        if (Project is null) return false;
        // Windows reports AltGr as Ctrl+Alt, and AltGr+Z is a letter in some languages.
        if (!modifiers.HasFlag(ModifierKeys.Control) || modifiers.HasFlag(ModifierKeys.Alt))
            return false;
        bool shift = modifiers.HasFlag(ModifierKeys.Shift);
        if (key == Key.Z && !shift)
        {
            // Typing that isn't stored yet is the newest change, so it is what goes first.
            // Handled even without a step, or the text box would undo its own text.
            if (!DiscardTyping()) UndoStep();
            return true;
        }
        if (key == Key.Y || key == Key.Z && shift)
        {
            RedoStep();
            return true;
        }
        return false;
    }

    private bool DiscardTyping()
    {
        // Each panel is asked, so that no half-typed text is stored after the undo.
        bool wasTyping = Inspector.DiscardTyping();
        wasTyping |= AtmospherePanel.DiscardTyping();
        wasTyping |= MissionPanel.Loadout.DiscardTyping();
        return wasTyping;
    }

    /// <summary>Does what a key means for the selected objects.</summary>
    internal bool HandleEditKey(Key key, ModifierKeys modifiers, bool isTyping)
    {
        // In a text box these keys edit the text.
        if (editor is null || isTyping || IsBusy) return false;
        switch (key)
        {
            case Key.D when modifiers == ModifierKeys.Control:
                editor.DuplicateSelection();
                return true;
            case Key.Delete when modifiers == ModifierKeys.None:
                editor.DeleteSelection();
                return true;
            case Key.Escape when TerrainPanel.CancelStroke():
                return true;
            case Key.Escape when modifiers == ModifierKeys.None:
                editor.Cancel();
                return true;
            default:
                return false;
        }
    }

    /// <summary>Does what a key means for the map view. Returns false when it means nothing.</summary>
    internal bool HandleViewKey(Key key, bool isTyping, bool isViewFocused)
    {
        if (Project is null || isTyping) return false;
        switch (key)
        {
            case Key.T:
                MapView.SetMode(MapViewMode.Top);
                return true;
            case Key.O:
                MapView.SetMode(MapViewMode.Free);
                return true;
            case Key.I:
                MapView.SetMode(MapViewMode.Isometric);
                return true;
            case Key.OemOpenBrackets or Key.OemCloseBrackets when TerrainTab.IsSelected:
                TerrainPanel.ChangeRadius(larger: key == Key.OemCloseBrackets);
                return true;
            case Key.F:
                ShowSelectionInView();
                return true;
            case Key.M:
                MapView.TogglePicture();
                return true;
            // Everywhere else Tab moves the focus, as it does in any window.
            case Key.Tab when isViewFocused:
                MapView.SetMode(MapView.View.Mode == MapViewMode.Top
                    ? MapViewMode.Free : MapViewMode.Top);
                return true;
            default:
                return false;
        }
    }

    // A letter typed in one of these belongs to it: text, or the first letter of an entry.
    // In these, Delete and Esc belong to the control. In the object list they mean the objects.
    internal bool HasOwnKeys(object source) =>
        source is TextBoxBase or ComboBox or ComboBoxItem
        || source is Visual part
            && (ExportPanel.IsAncestorOf(part) || MissionPanel.IsAncestorOf(part));

    private static bool TakesLetters(object source) =>
        source is TextBoxBase or ComboBox or ComboBoxItem or ListBox or ListBoxItem;
}
