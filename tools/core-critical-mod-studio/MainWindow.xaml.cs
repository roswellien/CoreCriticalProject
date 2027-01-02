using System.ComponentModel;
using System.IO;
using System.Windows;
using CoreCriticalModStudio.Core;
using Microsoft.Win32;

namespace CoreCriticalModStudio;

/// <summary>
/// The Studio frame: title bar, section rail, File menu and closing. The section owns the open
/// project and everything that edits it.
/// </summary>
public partial class MainWindow : Window
{
    public MainWindow()
    {
        InitializeComponent();
        PickFolder = ShowFolderPicker;
        AskToSaveChanges = ShowSaveQuestion;
        AskNewProject = () =>
        {
            var dialog = new NewProjectWindow { Owner = this };
            return dialog.ShowDialog() == true ? dialog.Options : null;
        };
        MechEditor.BusyChanged += () => ProjectMenu.IsEnabled = !MechEditor.IsBusy;
        MechEditor.ProjectOpened += ShowProjectTitle;
    }

    // Checks replace these dialogs, which would otherwise wait for a person.
    internal Func<string, string?> PickFolder { get; set; }
    internal Func<MessageBoxResult> AskToSaveChanges { get; set; }
    internal Func<NewProjectOptions?> AskNewProject { get; set; }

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
        try { MechEditor.Layout = ModStudioLayout.Discover(AppContext.BaseDirectory); }
        catch (Exception error) { MechEditor.ShowError(error); }
        MechEditor.StartViewer();
    }

    private async void NewMechProject(object sender, RoutedEventArgs e)
    {
        if (MechEditor.IsBusy || !ConfirmDiscard()) return;
        var options = AskNewProject();
        if (options is null) return;
        bool opened = await ReplaceProjectAsync("Choose an empty folder for the new project",
            (folder, layout) => options.Create(folder, layout), askToSave: false);
        if (opened && options.Choice == NewProjectChoice.ImportDonor && DonorImportFeature.Enabled)
            await MechEditor.PromptAndImportDonorAsync();
    }

    private async void OpenProject(object sender, RoutedEventArgs e) =>
        await ReplaceProjectAsync("Open a mech project folder",
            (folder, layout) => MechProject.Open(folder, layout.InstallRoot));

    // The current project stays open, with its edits, until its replacement has been read.
    // Changes are offered for saving first because the user may reopen the same folder.
    private async Task<bool> ReplaceProjectAsync(
        string pickerTitle, Func<string, ModStudioLayout, MechProject> readProject, bool askToSave = true)
    {
        if (MechEditor.IsBusy || (askToSave && !ConfirmDiscard())) return false;
        var folder = PickFolder(pickerTitle);
        if (folder is null) return false;
        try
        {
            MechEditor.Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var replacement = readProject(folder, MechEditor.Layout);
            await MechEditor.UseProjectAsync(replacement);
            return true;
        }
        catch (Exception error)
        {
            MechEditor.ShowError(error);
            return false;
        }
    }

    private void SaveProject(object sender, RoutedEventArgs e) => MechEditor.SaveProject();

    private void SetBlender(object sender, RoutedEventArgs e) => MechEditor.SetBlender();

    private void ShowProjectTitle(MechProject opened) =>
        Title = $"{Path.GetFileName(opened.Folder)} — Core Critical Mod Studio";

    private string? ShowFolderPicker(string title)
    {
        var picker = new OpenFolderDialog { Title = title };
        return picker.ShowDialog(this) == true ? picker.FolderName : null;
    }

    private MessageBoxResult ShowSaveQuestion() =>
        MessageBox.Show(this, "Save changes to the current project?", "Mod Studio",
            MessageBoxButton.YesNoCancel, MessageBoxImage.Question);

    // "No" only allows the next step. It must not clear the edits, because the user can still
    // cancel the folder picker or choose a project that cannot be opened.
    private bool ConfirmDiscard()
    {
        if (!MechEditor.HasUnsavedChanges) return true;
        var answer = AskToSaveChanges();
        return answer == MessageBoxResult.No
            || (answer == MessageBoxResult.Yes && MechEditor.SaveProject());
    }

    private void WindowClosing(object? sender, CancelEventArgs e)
    {
        if (MechEditor.IsBusy)
        {
            e.Cancel = true;
            MechEditor.Status.Text = "Wait for the current operation to finish before closing.";
            return;
        }
        if (!ConfirmDiscard()) { e.Cancel = true; return; }
        MechEditor.Shutdown();
    }
}
