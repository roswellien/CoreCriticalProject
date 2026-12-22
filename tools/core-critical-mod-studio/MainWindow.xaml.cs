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
        MechEditor.BusyChanged += () => ProjectMenu.IsEnabled = !MechEditor.IsBusy;
        MechEditor.ProjectOpened += ShowProjectTitle;
    }

    // Checks replace these two dialogs, which would otherwise wait for a person.
    internal Func<string, string?> PickFolder { get; set; }
    internal Func<MessageBoxResult> AskToSaveChanges { get; set; }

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

    private async void NewMechProject(object sender, RoutedEventArgs e) =>
        await ReplaceProjectAsync("Choose an empty folder for the new project",
            (folder, layout) => MechProject.Create(folder, layout.TemplatePath, layout.InstallRoot));

    private async void OpenProject(object sender, RoutedEventArgs e) =>
        await ReplaceProjectAsync("Open a mech project folder",
            (folder, layout) => StudioProject.Open(folder, layout.InstallRoot));

    // The current project stays open, with its edits, until its replacement has been read.
    // Changes are offered for saving first because the user may reopen the same folder.
    private async Task ReplaceProjectAsync(
        string pickerTitle, Func<string, ModStudioLayout, StudioProject> readProject)
    {
        if (MechEditor.IsBusy || !ConfirmDiscard()) return;
        var folder = PickFolder(pickerTitle);
        if (folder is null) return;
        try
        {
            MechEditor.Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            if (readProject(folder, MechEditor.Layout) is not MechProject replacement)
                throw new NotSupportedException("Only mech projects can be opened.");
            await MechEditor.UseProjectAsync(replacement);
        }
        catch (Exception error) { MechEditor.ShowError(error); }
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
        if (MechEditor.Project?.IsDirty != true) return true;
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
