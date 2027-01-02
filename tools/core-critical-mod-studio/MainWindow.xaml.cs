using System.ComponentModel;
using System.IO;
using System.Text;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using Microsoft.Win32;

namespace CoreCriticalModStudio;

/// <summary>One folder the picker is asked for: its title and the folder it starts in.</summary>
internal sealed record FolderPickerRequest(string Title, string? StartFolder);

/// <summary>What to do when the saved work folder is no longer there.</summary>
internal enum MissingWorkFolderChoice
{
    /// <summary>Open the settings page and choose a new work folder.</summary>
    ChooseFolder,

    /// <summary>Use the folder picker for this one project, as before.</summary>
    Picker,

    /// <summary>Don't make a project now.</summary>
    Cancel
}

/// <summary>
/// The Studio frame: title bar, section rail, File menu and closing. One section holds the open
/// project at a time and owns everything that edits it.
/// </summary>
public partial class MainWindow : Window
{
    private static readonly HashSet<string> ReservedCampaignIds =
        new(StringComparer.Ordinal) { "mw3", "ia", "mp" };

    private readonly ModStudioSettings settings;
    private readonly Func<WorkFolderContext> workFolderContext;
    private bool loadProblemShown;

    public MainWindow() : this(new ModStudioSettings(), WorkFolderContext.Real)
    {
    }

    // Checks pass their own settings file and a made-up work-folder context, so they never
    // read or write this computer's real settings file, drives or registry.
    internal MainWindow(ModStudioSettings settings, Func<WorkFolderContext> workFolderContext)
    {
        this.settings = settings;
        this.workFolderContext = workFolderContext;
        InitializeComponent();
        // Without a target the commands would go to the text box that has the focus, and undo its
        // text instead of the map's last edit.
        UndoMenuItem.CommandTarget = RedoMenuItem.CommandTarget = this;
        PickFolder = ShowFolderPicker;
        PickFile = ShowFilePicker;
        AskToSaveChanges = ShowSaveQuestion;
        ShowFolderProblem = ShowFolderProblemMessage;
        AskToOpenExisting = ShowOpenExistingQuestion;
        AskMissingWorkFolder = ShowMissingWorkFolderQuestion;
        LoadMapSupport = MapSupport.Load;
        ShowNewMapDialog = ShowNewMapDialogWindow;
        ShowNewProjectDialog = ShowNewProjectDialogWindow;
        ShowSetupDialog = ShowSetupDialogWindow;
        // One settings object for the whole window: a change in one section works in the
        // others at once, without a restart.
        MechEditor.Settings = settings;
        MapEditor.Settings = settings;
        sections =
        [
            new(MechEditor, MechEditor, MechRailItem),
            new(MapEditor, MapEditor, MapRailItem),
            new(CampaignEditor, CampaignEditor, CampaignRailItem)
        ];
        foreach (var place in sections)
        {
            place.Section.BusyChanged += UpdateMenuAvailability;
            place.Section.ProjectOpened += opened => ShowOpenedProject(place, opened);
        }
        MapEditor.UndoStateChanged += RefreshEditCommands;
        ShowSelectedSection();
    }

    /// <summary>The one per-machine settings object the window and every section share.</summary>
    internal ModStudioSettings Settings => settings;

    private readonly SectionPlace[] sections;
    private bool viewsMayStart;

    private sealed record SectionPlace(
        IStudioSection Section, UIElement Element, RadioButton RailItem);

    // Checks replace these dialogs, which would otherwise wait for a person.
    internal Func<FolderPickerRequest, string?> PickFolder { get; set; }
    internal Func<string, string?> PickFile { get; set; }
    internal Func<MessageBoxResult> AskToSaveChanges { get; set; }
    internal Action<string> ShowFolderProblem { get; set; }
    internal Func<string, bool> AskToOpenExisting { get; set; }
    internal Func<string, MissingWorkFolderChoice> AskMissingWorkFolder { get; set; }
    internal Func<ModStudioLayout, MapSupport> LoadMapSupport { get; set; }
    internal Func<NewMapDialogRequest, NewMapChoice?> ShowNewMapDialog { get; set; }
    internal Func<NewProjectDialogRequest, NewProjectChoice?> ShowNewProjectDialog { get; set; }

    /// <summary>
    /// Opens the setup page; returns true when a work folder was accepted there. Cancel in
    /// the settings page returns false, so the caller can end its command.
    /// </summary>
    internal Func<bool, bool> ShowSetupDialog { get; set; }

    private bool IsAnyBusy => sections.Any(place => place.Section.IsBusy);
    private bool HasUnsavedChanges => sections.Any(place => place.Section.HasUnsavedChanges);
    private SectionPlace VisibleSection =>
        sections.First(place => place.RailItem.IsChecked == true);

    private void MinimizeWindow(object sender, RoutedEventArgs e) =>
        WindowState = WindowState.Minimized;

    private void MaximizeWindow(object sender, RoutedEventArgs e) =>
        WindowState = WindowState == WindowState.Maximized
            ? WindowState.Normal : WindowState.Maximized;

    private void CloseWindow(object sender, RoutedEventArgs e) => Close();

    private void WindowStateChanged(object? sender, EventArgs e)
    {
        bool maximized = WindowState == WindowState.Maximized;
        string action = maximized ? "Restore Down" : "Maximize";
        MaximizeButton.Content = maximized ? "\u29C9" : "\u25A1";
        MaximizeButton.ToolTip = action;
        System.Windows.Automation.AutomationProperties.SetName(MaximizeButton, action);
        // A maximized window with custom chrome extends past the screen edges, so the
        // launcher uses the same padding to keep its content visible.
        RootBorder.Padding = new Thickness(maximized ? 7 : 0);
    }

    private void WindowLoaded(object sender, RoutedEventArgs e)
    {
        try
        {
            var layout = ModStudioLayout.Discover(AppContext.BaseDirectory);
            foreach (var place in sections) place.Section.Layout = layout;
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
        viewsMayStart = true;
        ShowSelectedSection();
    }

    private void SectionRailChanged(object sender, RoutedEventArgs e)
    {
        // The first rail item is checked while the window's XAML is still loading.
        if (sections is not null) ShowSelectedSection();
    }

    private void ShowSelectedSection()
    {
        var visible = VisibleSection;
        foreach (var place in sections)
            place.Element.Visibility = place == visible ? Visibility.Visible : Visibility.Collapsed;
        RefreshEditCommands();
        if (!viewsMayStart) return;
        // Stop the hidden views first, so two sections never hold a graphics device at once.
        foreach (var place in sections.Where(place => place != visible))
            place.Section.SetActive(false);
        visible.Section.SetActive(true);
    }

    private async void NewMechProject(object sender, RoutedEventArgs e)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        try
        {
            var layout = EnsureLayout();
            // Without the template no folder would work, so don't ask for one.
            if (!File.Exists(Path.Combine(layout.TemplatePath, "project.example.json")))
                throw new DirectoryNotFoundException("The Hatamoto project template is missing.");
            await NewProjectAsync("New mech", ProjectKind.Mech, "New Mech",
                "Choose where to keep your new mech",
                (folder, name, byName) => MechProject.Create(folder, layout.TemplatePath,
                    layout.InstallRoot, requireNewFolder: byName),
                async created =>
                {
                    await MechEditor.UseProjectAsync(created);
                    ShowNewProjectPath(MechEditor, created, "mech", MechEditor.Status.Text);
                });
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // A new campaign takes its title and ID from its folder's name.
    private async void NewCampaignProject(object sender, RoutedEventArgs e)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        try
        {
            var layout = EnsureLayout();
            await NewProjectAsync("New campaign", ProjectKind.Campaign, "New Campaign",
                "Choose where to keep your new campaign",
                (folder, name, byName) => CreateCampaignProject(folder, layout, name, byName),
                async created =>
                {
                    await CampaignEditor.UseProjectAsync(created);
                    ShowNewProjectPath(
                        CampaignEditor, created, "campaign", CampaignEditor.Status.Text);
                });
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // Opening may have left a message of its own, such as a source that can't be read, so the
    // path goes in front of it. Another project may have been opened while this one loaded.
    private static void ShowNewProjectPath(
        IStudioSection section, StudioProject created, string kind, string openedStatus)
    {
        if (ReferenceEquals(section.OpenProject, created))
            section.ShowStatus($"Your new {kind} is in {created.Folder}. {openedStatus}");
    }

    // A new map starts in the New Map dialog, then goes into the work folder's Maps folder by
    // its title, or into a folder the user picks when there is no work folder. A cancelled
    // step leaves the open project as it was.
    private async void NewMapProject(object sender, RoutedEventArgs e)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        try
        {
            var layout = EnsureLayout();
            var support = LoadMapSupport(layout);
            if (!TryGetWorkFolder(out var work)) return;
            var kindFolder = work is null ? null : WorkFolder.FolderFor(work, ProjectKind.Map);
            NewMapChoice? choice = null;
            while (true)
            {
                choice = ShowNewMapDialog(new NewMapDialogRequest(support, kindFolder, choice));
                if (choice is null) return;
                // The map document is built before the folder is asked for, so a refused
                // folder only re-asks for the folder and nothing typed in the dialog is lost.
                var document = MapTemplates.CreateDocument(
                    choice.PackId, choice.Title, choice.BaseOperation, choice.Layout, support);
                var projectName = MapProject.ReadString(document, "pack_title") ?? choice.Title;
                if (choice.InAnotherFolder || kindFolder is null)
                {
                    var done = await CreateInChosenFolderAsync(
                        "Choose where to keep your new map", projectName, layout,
                        folder => MapProject.Create(folder, document, layout.InstallRoot),
                        created => MapEditor.UseProjectAsync(created, isNew: true,
                            openedText: $"Your new map is in {created.Folder}."));
                    // Without a work folder a cancelled picker ends the command, as before.
                    if (done || kindFolder is null) return;
                    continue;
                }
                MapProject made;
                try
                {
                    made = MapProject.Create(
                        Path.Combine(kindFolder, choice.Title), document, layout.InstallRoot,
                        requireNewFolder: true);
                }
                catch (Exception error) when (error is IOException or UnauthorizedAccessException)
                {
                    // The folder may have appeared meanwhile; say why and ask again, with
                    // everything still typed in.
                    ShowFolderProblem(error.Message);
                    continue;
                }
                await MapEditor.UseProjectAsync(made, isNew: true,
                    openedText: $"Your new map is in {made.Folder}.");
                return;
            }
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // Imports a loose map JSON file: read it, then create the project by name in the work
    // folder, or in a folder the user picks.
    private async void ImportMapProject(object sender, RoutedEventArgs e)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        if (PickFile("Choose a map project JSON file to import") is { } file)
            await ImportMapAsync(_ => file, "Import map",
                "Choose where to keep the imported map", demo: false, putOnGround: false,
                path => $"The imported map is in {path}.");
    }

    // The shipped demo map is copied into the work folder by name, or into a folder the user
    // picks; the copy gets a new title and ID, so two copies don't replace each other.
    private async void NewMapDemo(object sender, RoutedEventArgs e)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        await ImportMapAsync(layout => layout.MapDemoPath, "Map demo",
            "Choose where to keep your copy of the demo map", demo: true, putOnGround: true,
            path => $"Your copy of the demo map is in {path}.");
    }

    private async Task ImportMapAsync(
        Func<ModStudioLayout, string> findFile,
        string dialogTitle,
        string pickerTitle,
        bool demo,
        bool putOnGround,
        Func<string, string> openedText)
    {
        try
        {
            var layout = EnsureLayout();
            var file = findFile(layout);
            var imported = MapImport.Read(file);
            // The name starts as the map's title, or as the file's name when it has none.
            var initialName = MapProject.ReadString(imported.Document, "pack_title")
                ?? Path.GetFileNameWithoutExtension(file);
            await NewProjectAsync(dialogTitle, ProjectKind.Map, initialName, pickerTitle,
                (folder, name, byName) =>
                {
                    var document = (JsonObject)imported.Document.DeepClone();
                    if (name is not null)
                    {
                        // Two demo copies with one ID would replace each other when installed.
                        document["pack_title"] = name;
                        if (demo) document["pack_id"] = MapRules.SuggestId(name);
                    }
                    return MapProject.Create(folder, document, layout.InstallRoot,
                        requireNewFolder: byName);
                },
                created => MapEditor.UseProjectAsync(created, imported.Notes, isNew: putOnGround,
                    openedText: openedText(created.Folder)));
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // One new project: by name in the work folder when there is one, otherwise through the
    // folder picker exactly as before. "Choose another folder…" in the name window and a
    // missing work folder lead to the picker too; cancelling the first one's picker returns to
    // the name window with everything still typed in. "create" takes the folder, the name typed
    // in the name window (null without one) and whether the folder has to be new.
    private async Task NewProjectAsync<T>(
        string dialogTitle,
        ProjectKind kind,
        string initialName,
        string pickerTitle,
        Func<string, string?, bool, T> create,
        Func<T, Task> showCreated)
        where T : StudioProject
    {
        var layout = EnsureLayout();
        if (!TryGetWorkFolder(out var work)) return;
        if (work is null)
        {
            await CreateInChosenFolderAsync(pickerTitle, initialName, layout,
                folder => create(folder, null, false), showCreated);
            return;
        }
        var kindFolder = WorkFolder.FolderFor(work, kind);
        // A map's title may hold characters that a folder's name can't.
        var name = NewProjectFolder.SafeName(initialName);
        while (true)
        {
            var choice = ShowNewProjectDialog(
                new NewProjectDialogRequest(dialogTitle, kindFolder, name));
            if (choice is null || choice.Result == NewProjectDialogResult.Cancel) return;
            if (choice.Result == NewProjectDialogResult.ChooseAnotherFolder)
            {
                name = choice.Name;
                // The name may still be unusable, because this button works all the time. Then
                // its nearest usable form stands for it, so "Far: March" isn't lost.
                var typedName = string.IsNullOrWhiteSpace(name) ? null
                    : NewProjectFolder.CheckName(name) is null ? name
                    : NewProjectFolder.SafeName(name);
                var done = await CreateInChosenFolderAsync(pickerTitle, name, layout,
                    folder => create(folder, typedName, false), showCreated);
                if (done) return;
                continue;
            }
            name = choice.Name;
            T created;
            try
            {
                created = create(Path.Combine(kindFolder, name), name, true);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                // Say why and return to the window with everything typed.
                ShowFolderProblem(error.Message);
                continue;
            }
            await showCreated(created);
            return;
        }
    }

    // Gives the work folder for a new project, or null to use the folder picker. Returns false
    // when the user cancelled. A saved work folder that is gone is never made again silently,
    // and its setting is never cleared, because it may be on a drive that comes back.
    private bool TryGetWorkFolder(out string? work)
    {
        work = settings.WorkFolder;
        if (work is null || Directory.Exists(work)) return true;
        switch (AskMissingWorkFolder(work))
        {
            case MissingWorkFolderChoice.Picker:
                work = null;
                return true;
            case MissingWorkFolderChoice.ChooseFolder:
                // Cancel in the settings page ends the command, even if the old folder
                // is back by now.
                if (!OpenSettingsPage()) return false;
                work = settings.WorkFolder;
                return work is not null && Directory.Exists(work);
            default:
                return false;
        }
    }

    // Asks for a folder, creates the project in it and shows it, until a folder is accepted or
    // the picker is cancelled. The picker opens again after a refused folder, so that nothing
    // typed in the New Map dialog is lost: only the folder is asked for again. A folder that
    // already holds a project can be opened instead, whatever kind of project it is. Returns
    // true when a project was created or opened, false when the picker was cancelled.
    private async Task<bool> CreateInChosenFolderAsync<T>(
        string pickerTitle, string projectName, ModStudioLayout layout, Func<string, T> create,
        Func<T, Task> showCreated)
        where T : StudioProject
    {
        while (true)
        {
            var folder = PickFolder(new FolderPickerRequest(pickerTitle, null));
            if (folder is null) return false;
            T created;
            try
            {
                created = create(NewProjectFolder.Choose(folder, projectName, layout.InstallRoot));
            }
            catch (ExistingProjectException existing)
            {
                if (!AskToOpenExisting(existing.Folder)) continue;
                if (await OpenExistingProjectAsync(existing.Folder, layout)) return true;
                continue;
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                ShowFolderProblem(error.Message);
                continue;
            }
            await showCreated(created);
            return true;
        }
    }

    // Opens the project as File > Open does. Reading it and showing it can both find damage. That
    // is reported like any other folder that can't be used, and the picker opens again.
    private async Task<bool> OpenExistingProjectAsync(string folder, ModStudioLayout layout)
    {
        StudioProject? opened = null;
        try
        {
            opened = StudioProject.Open(folder, layout.InstallRoot);
            await OpenInSectionAsync(opened);
            return true;
        }
        catch (Exception error) when (opened is null || !IsOpen(opened))
        {
            ShowFolderProblem($"The project in {folder} can't be opened. {error.Message}");
            return false;
        }
    }

    private bool IsOpen(StudioProject project) =>
        sections.Any(place => ReferenceEquals(place.Section.OpenProject, project));

    private async void OpenProject(object sender, RoutedEventArgs e)
    {
        // Everything, including the start folder and the picker, is inside the error
        // handling, so a file system error can't leave the event handler.
        try
        {
            await ReplaceProjectAsync("Open a project folder",
                (folder, layout) => StudioProject.Open(folder, layout.InstallRoot),
                OpenStartFolder());
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // The current project stays open, with its edits, until its replacement has been read.
    // Changes are offered for saving first because the user may reopen the same folder.
    private async Task ReplaceProjectAsync(
        string pickerTitle, Func<string, ModStudioLayout, StudioProject> readProject,
        string? startFolder = null)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        try
        {
            var folder = PickFolder(new FolderPickerRequest(pickerTitle, startFolder));
            if (folder is null) return;
            var layout = EnsureLayout();
            var replacement = readProject(folder, layout);
            await OpenInSectionAsync(replacement);
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // File > Open starts in the work folder's subfolder for the visible section's kind, or in
    // the work folder itself, when they exist.
    private string? OpenStartFolder()
    {
        var work = settings.WorkFolder;
        if (work is null || !Directory.Exists(work)) return null;
        var kind = VisibleSection.Section switch
        {
            MapSection => ProjectKind.Map,
            CampaignSection => ProjectKind.Campaign,
            _ => ProjectKind.Mech
        };
        var subfolder = WorkFolder.FolderFor(work, kind);
        return Directory.Exists(subfolder) ? subfolder : work;
    }

    private ModStudioLayout EnsureLayout()
    {
        var layout = sections.Select(place => place.Section.Layout).FirstOrDefault(
            known => known is not null) ?? ModStudioLayout.Discover(AppContext.BaseDirectory);
        foreach (var place in sections) place.Section.Layout ??= layout;
        return layout;
    }

    private Task OpenInSectionAsync(StudioProject replacement) => replacement switch
    {
        MechProject mech => MechEditor.UseProjectAsync(mech),
        MapProject map => MapEditor.UseProjectAsync(map),
        CampaignProject campaign => CampaignEditor.UseProjectAsync(campaign),
        _ => throw new NotSupportedException(
            $"Opening {replacement.Kind.ToString().ToLowerInvariant()} projects is not "
            + "supported yet.")
    };

    private static CampaignProject CreateCampaignProject(
        string folder, ModStudioLayout layout, string? name, bool requireNewFolder = false)
    {
        var trimmed = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        var folderName = Path.GetFileName(trimmed);
        // "Choose another folder…" keeps the typed name as title and ID, as the map demo
        // does; by name the folder already carries the typed name.
        var titleSource = string.IsNullOrWhiteSpace(name) ? folderName : name!;
        var title = string.IsNullOrWhiteSpace(titleSource) ? "New Campaign" : titleSource;
        var id = CampaignIdFromFolderName(titleSource);
        return CampaignProject.Create(folder, id, title, layout.InstallRoot,
            requireNewFolder: requireNewFolder);
    }

    internal static string CampaignIdFromFolderName(string folderName)
    {
        var builder = new StringBuilder();
        bool lastWasSeparator = false;
        foreach (char ch in folderName.ToLowerInvariant())
        {
            if (ch is (>= 'a' and <= 'z') or (>= '0' and <= '9'))
            {
                builder.Append(ch);
                lastWasSeparator = false;
            }
            else if (ch == '-' && builder.Length > 0 && !lastWasSeparator)
            {
                builder.Append('-');
                lastWasSeparator = true;
            }
            else if (builder.Length > 0 && !lastWasSeparator)
            {
                builder.Append('_');
                lastWasSeparator = true;
            }
        }
        var candidate = builder.ToString().TrimEnd('_', '-');
        if (candidate.Length > 32)
            candidate = candidate[..32].TrimEnd('_', '-');
        if (candidate.Length == 0 || ReservedCampaignIds.Contains(candidate)
            || NewProjectFolder.IsDeviceName(candidate))
        {
            return "new_campaign";
        }
        return candidate;
    }

    private void SaveProject(object sender, RoutedEventArgs e) => SaveOpenProject();

    // Ctrl+S / Ctrl+O run the same steps as the File menu.
    private void SaveCommandCanExecute(object sender, CanExecuteRoutedEventArgs e)
    {
        e.CanExecute = !IsAnyBusy;
        e.Handled = true;
    }

    private void SaveCommandExecuted(object sender, ExecutedRoutedEventArgs e) => SaveOpenProject();

    private void OpenCommandCanExecute(object sender, CanExecuteRoutedEventArgs e)
    {
        e.CanExecute = !IsAnyBusy;
        e.Handled = true;
    }

    private void OpenCommandExecuted(object sender, ExecutedRoutedEventArgs e) =>
        OpenProject(sender, new RoutedEventArgs());

    // Undo and Redo act on the map section's project and are disabled in every other section.
    private void UndoCommandCanExecute(object sender, CanExecuteRoutedEventArgs e)
    {
        e.CanExecute = MapRailItem.IsChecked == true && MapEditor.CanUndo;
        e.Handled = true;
    }

    private void UndoCommandExecuted(object sender, ExecutedRoutedEventArgs e) =>
        MapEditor.UndoStep();

    private void RedoCommandCanExecute(object sender, CanExecuteRoutedEventArgs e)
    {
        e.CanExecute = MapRailItem.IsChecked == true && MapEditor.CanRedo;
        e.Handled = true;
    }

    private void RedoCommandExecuted(object sender, ExecutedRoutedEventArgs e) =>
        MapEditor.RedoStep();

    private void RefreshEditCommands() => CommandManager.InvalidateRequerySuggested();

    private bool SaveOpenProject()
    {
        foreach (var place in sections.Where(place => place.Section.OpenProject is not null))
        {
            if (place.Section.SaveProject()) continue;
            // Show the section whose message says why the save failed.
            place.RailItem.IsChecked = true;
            return false;
        }
        return true;
    }

    private void SetBlender(object sender, RoutedEventArgs e)
    {
        MechEditor.SetBlender();
        ShowLoadProblemOnce();
    }

    private async void SetMech3Ax(object sender, RoutedEventArgs e)
    {
        try
        {
            // The answer belongs where the user is, which can be another section.
            if (await MapEditor.SetMech3AxAsync() is { } message)
                VisibleSection.Section.ShowStatus(message);
            ShowLoadProblemOnce();
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // File > Settings… opens the setup page again; its second button is then Cancel and
    // changes nothing. Returns whether a work folder was accepted there.
    private void OpenSettings(object sender, RoutedEventArgs e) => OpenSettingsPage();

    private bool OpenSettingsPage()
    {
        try { return ShowSetupDialog(true); }
        catch (Exception error) { ShowFolderProblem(error.Message); return false; }
    }

    // Opens the setup page once, when the newest page wasn't finished or skipped yet. The app
    // calls this after the main window is shown; checks replace ShowSetupDialog, so no check
    // ever waits for it.
    internal void ShowSetupIfNeeded()
    {
        // A settings file that couldn't be read is reported and never answered with the
        // setup page, whose save could write values that were not loaded over the file's
        // own; the load problem is also shown when the page was already seen.
        if (settings.LoadProblem is not null || settings.SetupSeen >= 1)
        {
            ShowLoadProblemOnce();
            return;
        }
        // Studio works without a work folder, so a setup page that fails must not stop it.
        try { ShowSetupDialog(false); }
        catch (Exception error) { ShowFolderProblem(error.Message); }
        ShowLoadProblemOnce();
    }

    // A save that could not read the old settings file says so, once.
    internal void ShowLoadProblemOnce()
    {
        if (loadProblemShown || settings.LoadProblem is null) return;
        loadProblemShown = true;
        ShowFolderProblem(settings.LoadProblem);
    }

    private void UpdateMenuAvailability()
    {
        ProjectMenu.IsEnabled = !IsAnyBusy;
        RefreshEditCommands();
    }

    // One project is open at a time, so the other sections let go of theirs.
    private void ShowOpenedProject(SectionPlace openedIn, StudioProject opened)
    {
        foreach (var place in sections.Where(place => place != openedIn))
            if (place.Section.OpenProject is not null) place.Section.CloseProject();
        openedIn.RailItem.IsChecked = true;
        ShowProjectTitle(opened);
    }

    private void ShowProjectTitle(StudioProject opened)
    {
        var name = Path.GetFileName(Path.TrimEndingDirectorySeparator(opened.Folder));
        Title = $"{name} — Core Critical Mod Studio";
    }

    private string? ShowFolderPicker(FolderPickerRequest request)
    {
        var picker = new OpenFolderDialog { Title = request.Title };
        if (!string.IsNullOrEmpty(request.StartFolder) && Directory.Exists(request.StartFolder))
            picker.InitialDirectory = request.StartFolder;
        return picker.ShowDialog(this) == true ? picker.FolderName : null;
    }

    private string? ShowFilePicker(string title)
    {
        var picker = new OpenFileDialog
        {
            Title = title,
            Filter = "Map project JSON|*.json|All files|*.*",
            CheckFileExists = true
        };
        return picker.ShowDialog(this) == true ? picker.FileName : null;
    }

    private NewMapChoice? ShowNewMapDialogWindow(NewMapDialogRequest request)
    {
        var dialog = new NewMapWindow(request) { Owner = this };
        dialog.ShowDialog();
        return dialog.Choice;
    }

    private NewProjectChoice? ShowNewProjectDialogWindow(NewProjectDialogRequest request)
    {
        var dialog = new NewProjectWindow(request) { Owner = this };
        dialog.ShowDialog();
        return dialog.Choice;
    }

    private bool ShowSetupDialogWindow(bool fromSettingsPage)
    {
        var dialog = new SetupWindow(settings, workFolderContext, fromSettingsPage)
        { Owner = this };
        dialog.ShowDialog();
        return dialog.Choice == SetupChoice.Accepted;
    }

    private MissingWorkFolderChoice ShowMissingWorkFolderQuestion(string saved)
    {
        var dialog = new MissingWorkFolderWindow(saved) { Owner = this };
        dialog.ShowDialog();
        return dialog.Choice;
    }

    private MessageBoxResult ShowSaveQuestion() =>
        MessageBox.Show(this, "Save changes to the current project?", "Mod Studio",
            MessageBoxButton.YesNoCancel, MessageBoxImage.Question);

    private bool ShowOpenExistingQuestion(string folder) =>
        new OpenExistingProjectWindow(folder) { Owner = this }.ShowDialog() == true;

    private void ShowFolderProblemMessage(string message) =>
        MessageBox.Show(this, message, "Mod Studio", MessageBoxButton.OK,
            MessageBoxImage.Information);

    // "No" only allows the next step. It must not clear the edits, because the user can still
    // cancel the folder picker or choose a project that cannot be opened.
    private bool ConfirmDiscard()
    {
        if (!HasUnsavedChanges) return true;
        var answer = AskToSaveChanges();
        return answer == MessageBoxResult.No
            || (answer == MessageBoxResult.Yes && SaveOpenProject());
    }

    private void WindowClosing(object? sender, CancelEventArgs e)
    {
        if (IsAnyBusy)
        {
            e.Cancel = true;
            var busy = sections.First(place => place.Section.IsBusy);
            busy.RailItem.IsChecked = true;
            busy.Section.ShowStatus("Wait for the current operation to finish before closing.");
            return;
        }
        if (!ConfirmDiscard()) { e.Cancel = true; return; }
        foreach (var place in sections) place.Section.Shutdown();
    }
}
