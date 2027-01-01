using System.ComponentModel;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows;
using CoreCriticalModStudio.Core;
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
        PickFolder = ShowFolderPicker;
        AskToSaveChanges = ShowSaveQuestion;
        MechEditor.BusyChanged += UpdateMenuAvailability;
        CampaignEditor.BusyChanged += UpdateMenuAvailability;
        MechEditor.ProjectOpened += OnMechProjectOpened;
        CampaignEditor.ProjectOpened += OnCampaignProjectOpened;
    }

    // Checks replace these two dialogs, which would otherwise wait for a person.
    internal Func<string, string?> PickFolder { get; set; }
    internal Func<MessageBoxResult> AskToSaveChanges { get; set; }

    private bool IsAnyBusy => MechEditor.IsBusy || CampaignEditor.IsBusy;
    private bool HasUnsavedChanges =>
        MechEditor.HasUnsavedChanges || CampaignEditor.HasUnsavedChanges;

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
            MechEditor.Layout = layout;
            CampaignEditor.Layout = layout;
        }
        catch (Exception error) { ShowErrorInVisibleSection(error); }
        MechEditor.StartViewer();
    }

    private void SectionRailChanged(object sender, RoutedEventArgs e)
    {
        if (MechEditor is null || CampaignEditor is null) return;
        bool showCampaign = CampaignRailItem.IsChecked == true;
        // Hide rather than tear down the mech section so its 3D viewer stays alive.
        MechEditor.Visibility = showCampaign ? Visibility.Collapsed : Visibility.Visible;
        CampaignEditor.Visibility = showCampaign ? Visibility.Visible : Visibility.Collapsed;
    }

    private async void NewMechProject(object sender, RoutedEventArgs e) =>
        await ReplaceProjectAsync("Choose an empty folder for the new project",
            (folder, layout) => MechProject.Create(
                folder, layout.TemplatePath, layout.InstallRoot));

    private async void NewCampaignProject(object sender, RoutedEventArgs e) =>
        await ReplaceProjectAsync("Choose an empty folder for the new campaign",
            CreateCampaignProject);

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
        catch (Exception error) { ShowErrorInVisibleSection(error); }
    }

    private ModStudioLayout EnsureLayout()
    {
        var layout = MechEditor.Layout ?? CampaignEditor.Layout
            ?? ModStudioLayout.Discover(AppContext.BaseDirectory);
        MechEditor.Layout ??= layout;
        CampaignEditor.Layout ??= layout;
        return layout;
    }

    private Task OpenInSectionAsync(StudioProject replacement) => replacement switch
    {
        MechProject mech => MechEditor.UseProjectAsync(mech),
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

    private bool SaveOpenProject()
    {
        if (CampaignEditor.Project is not null)
        {
            if (CampaignEditor.SaveProject()) return true;
            // Switch back to the campaign section so its save or validation error is visible.
            CampaignRailItem.IsChecked = true;
            return false;
        }
        if (MechEditor.Project is not null)
        {
            if (MechEditor.SaveProject()) return true;
            MechRailItem.IsChecked = true;
            return false;
        }
        return true;
    }

    private void SetBlender(object sender, RoutedEventArgs e) => MechEditor.SetBlender();

    private void UpdateMenuAvailability() => ProjectMenu.IsEnabled = !IsAnyBusy;

    private void OnMechProjectOpened(MechProject opened)
    {
        if (CampaignEditor.Project is not null) CampaignEditor.CloseProject();
        MechRailItem.IsChecked = true;
        ShowProjectTitle(opened);
    }

    private void OnCampaignProjectOpened(CampaignProject opened)
    {
        if (MechEditor.Project is not null) MechEditor.CloseProject();
        CampaignRailItem.IsChecked = true;
        ShowProjectTitle(opened);
    }

    private void ShowProjectTitle(StudioProject opened)
    {
        var name = Path.GetFileName(Path.TrimEndingDirectorySeparator(opened.Folder));
        Title = $"{name} — Core Critical Mod Studio";
    }

    private void ShowErrorInVisibleSection(Exception error)
    {
        if (CampaignRailItem.IsChecked == true) CampaignEditor.ShowError(error);
        else MechEditor.ShowError(error);
    }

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
            const string waitMessage = "Wait for the current operation to finish before closing.";
            if (CampaignEditor.IsBusy)
            {
                CampaignRailItem.IsChecked = true;
                CampaignEditor.Status.Text = waitMessage;
            }
            else
            {
                MechRailItem.IsChecked = true;
                MechEditor.Status.Text = waitMessage;
            }
            return;
        }
        if (!ConfirmDiscard()) { e.Cancel = true; return; }
        MechEditor.Shutdown();
        CampaignEditor.Shutdown();
    }
}
