using System.Collections.ObjectModel;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// Edits one map project: its header fields with live MapRules errors, its base operation and
/// its object list. Every edit goes through the project's MapHistory, so Undo and Redo act on
/// the project as a whole, not on single controls.
/// </summary>
public partial class MapSection : UserControl, IStudioSection
{
    private readonly ObservableCollection<MapObjectRow> objectRows = new();
    private bool loadingEditors;
    private bool writingFromEditor;

    private bool isActive;
    private string? baseInView;
    private bool restoresSavedView;

    public MapSection()
    {
        InitializeComponent();
        ObjectList.ItemsSource = objectRows;
        PopulateBasePicker();
        MapView.GroundChanged += GroundChanged;
    }

    public event Action? BusyChanged;

    /// <summary>Raised once a project has replaced the previous one.</summary>
    public event Action<StudioProject>? ProjectOpened;

    /// <summary>Raised when the undo/redo buttons' availability or labels change.</summary>
    internal event Action? UndoStateChanged;

    internal MapProject? Project { get; private set; }
    public StudioProject? OpenProject => Project;
    public bool HasUnsavedChanges => Project?.IsDirty ?? false;
    public bool IsBusy => false;
    internal bool IsClosed { get; private set; }

    public ModStudioLayout? Layout
    {
        get => MapView.Layout;
        set => MapView.Layout = value;
    }

    internal bool CanUndo => Project?.History.CanUndo ?? false;
    internal bool CanRedo => Project?.History.CanRedo ?? false;

    /// <summary>
    /// Starts the map view, and reads the ground if that hasn't happened yet. A hidden section
    /// uses no graphics device, and never starts reading game files.
    /// </summary>
    public void SetActive(bool active)
    {
        isActive = active;
        if (!active)
        {
            MapView.View.Stop();
            return;
        }
        MapView.View.Start();
        ShowBaseInView();
    }

    /// <summary>Releases the section. The window calls this once it is certain to close.</summary>
    public void Shutdown()
    {
        if (IsClosed) return;
        IsClosed = true;
        DetachProject();
        MapView.CancelLoading();
        MapView.View.Dispose();
        Project = null;
    }

    internal Task UseProjectAsync(MapProject opened, IReadOnlyList<string>? importNotes = null)
    {
        ArgumentNullException.ThrowIfNull(opened);
        DetachProject();
        Project = opened;
        FilterBox.Text = "";
        opened.Changed += ProjectChanged;
        baseInView = null;
        restoresSavedView = true;
        LoadProjectEditors();
        ReloadObjectList();
        UpdateUndoRedo();
        ShowOpeningNotes(importNotes);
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
        ShowBaseInView();
        FilterBox.Text = "";
        LoadProjectEditors();
        ReloadObjectList();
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
        if (Project is null || !Project.History.CanUndo) return;
        // Undo and Redo move the history without recording a new step; the Changed handler
        // below refreshes the fields from the project.
        Project.History.Undo();
    }

    internal void RedoStep()
    {
        if (Project is null || !Project.History.CanRedo) return;
        Project.History.Redo();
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

    private void GroundChanged()
    {
        ShowObjects();
        // A camera only fits the ground it was saved over, so it waits for that ground.
        if (!restoresSavedView || Project is null || MapView.Data is null) return;
        restoresSavedView = false;
        MapView.RestoreView(MapViewState.Parse(Project.Studio));
    }

    /// <summary>Asks where Mech3AX is. It works without a project, like the Blender setting.</summary>
    internal async Task SetMech3AxAsync()
    {
        if (await MapView.SetMech3AxAsync() is { } message) Status.Text = message;
    }

    private void StoreView()
    {
        // Without the ground the camera is not the one the project was saved with, so keep that.
        if (MapView.Data is not null && !restoresSavedView)
            Project!.SetStudioView(MapView.CaptureView().ToJson());
    }

    private void ShowObjects()
    {
        var objects = Project?.Objects ?? [];
        MapView.View.ShowItems(objects.Select(item => MapViewPanel.ItemFor(item, false)).ToList());
        var route = objects.Where(item => item.IsSpawn).Take(1)
            .Concat(objects.Where(item => item.IsNav)
                .OrderBy(item => item.Name, StringComparer.OrdinalIgnoreCase));
        MapView.View.ShowRoute(route.Select(MapViewPanel.PositionOf).ToList());
    }

    private void DetachProject()
    {
        if (Project is not null) Project.Changed -= ProjectChanged;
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
            Project.SetBaseOperation(option.Entry.Id);
        }
        UpdateFieldErrors();
    }

    private void FilterChanged(object sender, TextChangedEventArgs e) => ReloadObjectList();

    private void ReloadObjectList()
    {
        objectRows.Clear();
        if (Project is null) return;
        var filter = FilterBox.Text;
        foreach (var obj in Project.Objects)
        {
            if (MatchesFilter(filter, obj))
                objectRows.Add(new MapObjectRow(obj));
        }
    }

    private static bool MatchesFilter(string filter, MapObject obj)
    {
        if (string.IsNullOrWhiteSpace(filter)) return true;
        return Contains(obj.AssetId, filter)
            || Contains(obj.Name, filter)
            || Contains(obj.AssetType, filter)
            || Contains(obj.Faction, filter);

        static bool Contains(string value, string part) =>
            value.Contains(part, StringComparison.OrdinalIgnoreCase);
    }

    private void ProjectChanged()
    {
        if (Project is not null && !writingFromEditor)
        {
            // Undo, redo and the menu/keyboard edits refresh the editors and the object list
            // from the project without recording new steps.
            LoadProjectEditors();
            ReloadObjectList();
            ShowBaseInView();
            ShowObjects();
        }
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
        bool hasProject = Project is not null;
        FieldsPanel.IsEnabled = hasProject;
        FilterBox.IsEnabled = hasProject;
        ObjectList.IsEnabled = hasProject;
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

    private void UndoClick(object sender, RoutedEventArgs e) => UndoStep();

    private void RedoClick(object sender, RoutedEventArgs e) => RedoStep();

    // In this section Ctrl+Z/Ctrl+Y drive the project's history even inside a text box, whose
    // own text undo would otherwise win the key. Other sections keep their boxes' own undo.
    private void SectionPreviewKeyDown(object sender, KeyEventArgs e)
    {
        bool isPlainKey = Keyboard.Modifiers == ModifierKeys.None;
        // The filter isn't part of the map, so it keeps the undo of its own text.
        if (!FilterBox.IsKeyboardFocusWithin && HandleShortcut(e.Key, Keyboard.Modifiers)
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
            // Handled even without a step, or the text box would undo its own text.
            UndoStep();
            return true;
        }
        if (key == Key.Y || key == Key.Z && shift)
        {
            RedoStep();
            return true;
        }
        return false;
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
    private static bool TakesLetters(object source) =>
        source is TextBoxBase or ComboBox or ComboBoxItem or ListBox or ListBoxItem;

    /// <summary>One row of the object list: name, type and side.</summary>
    internal sealed class MapObjectRow
    {
        public MapObjectRow(MapObject obj) => Object = obj;

        public MapObject Object { get; }

        public string Name => string.IsNullOrEmpty(Object.Name) ? Object.AssetId : Object.Name;
        public string Type => Object.AssetType;
        public string Side => Object.Faction;
    }
}
