using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using Microsoft.Win32;

namespace CoreCriticalModStudio;

/// <summary>
/// The Studio frame: title bar, section rail, File menu and closing. One section holds the open
/// project at a time and owns everything that edits it.
/// </summary>
public partial class MainWindow : Window
{
    private static readonly Regex WindowsDeviceNamePattern =
        new(@"\A(con|conin\$|conout\$|prn|aux|nul|com[0-9]|lpt[0-9])\z", RegexOptions.Compiled);

    private static readonly HashSet<string> ReservedCampaignIds =
        new(StringComparer.Ordinal) { "mw3", "ia", "mp" };

    public MainWindow()
    {
        InitializeComponent();
        // Without a target the commands would go to the text box that has the focus, and undo its
        // text instead of the map's last edit.
        UndoMenuItem.CommandTarget = RedoMenuItem.CommandTarget = this;
        PickFolder = ShowFolderPicker;
        PickFile = ShowFilePicker;
        AskToSaveChanges = ShowSaveQuestion;
        ShowFolderProblem = ShowFolderProblemMessage;
        AskToOpenExisting = ShowOpenExistingQuestion;
        LoadMapSupport = MapSupport.Load;
        ShowNewMapDialog = ShowNewMapDialogWindow;
        LeaveScreen = HideFromScreen;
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

    private readonly SectionPlace[] sections;
    private bool viewsMayStart;

    private sealed record SectionPlace(
        IStudioSection Section, UIElement Element, RadioButton RailItem);

    // Checks replace these dialogs, which would otherwise wait for a person.
    internal Func<string, string?> PickFolder { get; set; }
    internal Func<string, string?> PickFile { get; set; }
    internal Func<MessageBoxResult> AskToSaveChanges { get; set; }
    internal Action<string> ShowFolderProblem { get; set; }
    internal Func<string, bool> AskToOpenExisting { get; set; }
    internal Func<ModStudioLayout, MapSupport> LoadMapSupport { get; set; }
    internal Func<ModStudioLayout, MapSupport, NewMapChoice?> ShowNewMapDialog { get; set; }

    // Checks look here at what is already saved and what is still running.
    internal Action LeaveScreen { get; set; }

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
            await CreateInChosenFolderAsync(
                "Choose where to keep your new mech", "New Mech", layout,
                folder => MechProject.Create(folder, layout.TemplatePath, layout.InstallRoot),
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
            await CreateInChosenFolderAsync(
                "Choose where to keep your new campaign", "New Campaign", layout,
                folder => CreateCampaignProject(folder, layout),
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

    // A new map starts in the New Map dialog, then goes into a folder outside the game install.
    // The map document is built before the folder is asked for, so a refused folder only re-asks
    // for the folder and nothing typed in the dialog is lost. A cancelled step leaves the open
    // project as it was.
    private async void NewMapProject(object sender, RoutedEventArgs e)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        try
        {
            var layout = EnsureLayout();
            var support = LoadMapSupport(layout);
            var choice = ShowNewMapDialog(layout, support);
            if (choice is null) return;
            var document = MapTemplates.CreateDocument(
                choice.PackId, choice.Title, choice.BaseOperation, choice.Layout, support);
            var projectName = MapProject.ReadString(document, "pack_title") ?? choice.Title;
            await CreateInChosenFolderAsync(
                "Choose where to keep your new map", projectName, layout,
                folder => MapProject.Create(folder, document, layout.InstallRoot),
                created => MapEditor.UseProjectAsync(created, isNew: true,
                    openedText: $"Your new map is in {created.Folder}."));
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // Imports a loose map JSON file: read it, then create the project in a folder the user picks.
    private async void ImportMapProject(object sender, RoutedEventArgs e)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        if (PickFile("Choose a map project JSON file to import") is { } file)
            await ImportMapAsync(_ => file, "Choose where to keep the imported map", false,
                path => $"The imported map is in {path}.");
    }

    // The shipped demo map is copied into a folder the user picks, outside the game install.
    private async void NewMapDemo(object sender, RoutedEventArgs e)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        await ImportMapAsync(layout => layout.MapDemoPath,
            "Choose where to keep your copy of the demo map", true,
            path => $"Your copy of the demo map is in {path}.");
    }

    private async Task ImportMapAsync(
        Func<ModStudioLayout, string> findFile,
        string pickerTitle,
        bool putOnGround,
        Func<string, string> openedText)
    {
        try
        {
            var layout = EnsureLayout();
            var file = findFile(layout);
            var imported = MapImport.Read(file);
            // The new folder is named after the map's title, or after the file when it has none.
            var projectName = MapProject.ReadString(imported.Document, "pack_title")
                ?? Path.GetFileNameWithoutExtension(file);
            await CreateInChosenFolderAsync(pickerTitle, projectName, layout,
                folder => MapProject.Create(folder, imported.Document, layout.InstallRoot),
                created => MapEditor.UseProjectAsync(created, imported.Notes, isNew: putOnGround,
                    openedText: openedText(created.Folder)));
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
    }

    // Asks for a folder, creates the project in it and shows it, until a folder is accepted or
    // the picker is cancelled. The picker opens again after a refused folder, so that nothing
    // typed in the New Map dialog is lost: only the folder is asked for again. A folder that
    // already holds a project can be opened instead, whatever kind of project it is.
    private async Task CreateInChosenFolderAsync<T>(
        string pickerTitle, string projectName, ModStudioLayout layout, Func<string, T> create,
        Func<T, Task> showCreated)
        where T : StudioProject
    {
        while (true)
        {
            var folder = PickFolder(pickerTitle);
            if (folder is null) return;
            T created;
            try
            {
                created = create(NewProjectFolder.Choose(folder, projectName, layout.InstallRoot));
            }
            catch (ExistingProjectException existing)
            {
                if (!AskToOpenExisting(existing.Folder)) continue;
                if (await OpenExistingProjectAsync(existing.Folder, layout)) return;
                continue;
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                ShowFolderProblem(error.Message);
                continue;
            }
            await showCreated(created);
            return;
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

    private async void OpenProject(object sender, RoutedEventArgs e) =>
        await ReplaceProjectAsync("Open a project folder",
            (folder, layout) => StudioProject.Open(folder, layout.InstallRoot));

    // The current project stays open, with its edits, until its replacement has been read.
    // Changes are offered for saving first because the user may reopen the same folder.
    private async Task ReplaceProjectAsync(
        string pickerTitle, Func<string, ModStudioLayout, StudioProject> readProject)
    {
        if (IsAnyBusy || !ConfirmDiscard()) return;
        var folder = PickFolder(pickerTitle);
        if (folder is null) return;
        try
        {
            var layout = EnsureLayout();
            var replacement = readProject(folder, layout);
            await OpenInSectionAsync(replacement);
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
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

    private static CampaignProject CreateCampaignProject(string folder, ModStudioLayout layout)
    {
        var trimmed = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        var folderName = Path.GetFileName(trimmed);
        var id = CampaignIdFromFolderName(folderName);
        var title = string.IsNullOrWhiteSpace(folderName) ? "New Campaign" : folderName;
        return CampaignProject.Create(folder, id, title, layout.InstallRoot);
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
            || WindowsDeviceNamePattern.IsMatch(candidate))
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

    private void SetBlender(object sender, RoutedEventArgs e) => MechEditor.SetBlender();

    private async void SetMech3Ax(object sender, RoutedEventArgs e)
    {
        try
        {
            // The answer belongs where the user is, which can be another section.
            if (await MapEditor.SetMech3AxAsync() is { } message)
                VisibleSection.Section.ShowStatus(message);
        }
        catch (Exception error) { VisibleSection.Section.ShowError(error); }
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

    private string? ShowFolderPicker(string title)
    {
        var picker = new OpenFolderDialog { Title = title };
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

    private NewMapChoice? ShowNewMapDialogWindow(ModStudioLayout layout, MapSupport support)
    {
        var dialog = new NewMapWindow(support) { Owner = this };
        return dialog.ShowDialog() == true ? dialog.Choice : null;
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
        // Freeing the 3D views waits for the display driver, which can take seconds while other
        // programs use the graphics card. Nothing is left to ask or save, so the window goes first.
        // The work stops before that: a Studio started again at once needs the map tools, and hiding
        // the window ends a brush stroke as if the button had been let go.
        foreach (var place in sections) place.Section.StopWork();
        LeaveScreen();
        foreach (var place in sections) place.Section.Shutdown();
    }

    // WPF doesn't allow Hide() on a window that is closing.
    private void HideFromScreen()
    {
        const int hide = 0;
        var handle = new WindowInteropHelper(this).Handle;
        // A window that was never shown has no handle.
        if (handle != IntPtr.Zero) ShowWindow(handle, hide);
    }

    [DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr window, int command);
}
