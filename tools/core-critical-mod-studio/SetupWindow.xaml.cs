using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using CoreCriticalModStudio.Core;
using Microsoft.Win32;

namespace CoreCriticalModStudio;

/// <summary>How the setup window ended.</summary>
internal enum SetupChoice
{
    Accepted,
    Skipped,
    Cancelled
}

/// <summary>
/// The setup page: one line of explanation, the suggested work folder with its drive's free
/// space, the warnings (OneDrive, low space) and the reason a folder can't be used. "Use this
/// folder" prepares the folder, then saves work_folder and setup_seen; when that fails the
/// window stays open with the reason. "Skip" (Esc, or closing the window) only records that
/// the page was seen; a failed save shows a message and never crashes. Opened from
/// File > Settings… the second button is "Cancel" and changes nothing.
/// </summary>
public partial class SetupWindow : Window
{
    private readonly ModStudioSettings settings;
    private readonly Func<WorkFolderContext> contextFactory;
    private readonly bool fromSettingsPage;
    private bool closeHandled;

    public SetupWindow(ModStudioSettings settings, Func<WorkFolderContext> contextFactory,
        bool fromSettingsPage)
    {
        this.settings = settings;
        this.contextFactory = contextFactory;
        this.fromSettingsPage = fromSettingsPage;
        InitializeComponent();
        PickSetupFolder = ShowFolderPicker;
        ShowSetupMessage = ShowMessageBox;
        SkipButton.Content = fromSettingsPage ? "Cancel" : "Skip";
        AutomationProperties.SetName(SkipButton,
            fromSettingsPage ? "Keep the work folder as it is" : "Go on without a work folder");
        Title = fromSettingsPage ? "Work folder" : "Set up your work folder";
        // Settings… shows the folder in use, so that accepting it doesn't move the work folder.
        Folder = settings.WorkFolder ?? WorkFolder.Suggest(contextFactory());
        Refresh();
    }

    /// <summary>The folder that would become the work folder.</summary>
    internal string Folder { get; private set; } = "";

    /// <summary>How the window ended; null while it is open.</summary>
    internal SetupChoice? Choice { get; private set; }

    // Checks replace these, which would otherwise wait for a person.
    internal Func<string?> PickSetupFolder { get; set; }
    internal Action<string> ShowSetupMessage { get; set; }

    private void ChooseClick(object sender, RoutedEventArgs e)
    {
        var folder = PickSetupFolder();
        if (folder is null) return;
        Folder = folder;
        Refresh();
    }

    private void UseClick(object sender, RoutedEventArgs e)
    {
        var failure = TryUseThisFolder();
        if (failure is not null)
        {
            // Prepare or the save failed: stay open with the reason.
            ReasonText.Text = failure;
            return;
        }
        closeHandled = true;
        Choice = SetupChoice.Accepted;
        Close();
    }

    private void SkipClick(object sender, RoutedEventArgs e)
    {
        if (closeHandled) return;
        closeHandled = true;
        RecordSkip();
        Close();
    }

    protected override void OnClosing(CancelEventArgs e)
    {
        // Closing the window counts as Skip on the first run.
        if (!closeHandled)
        {
            closeHandled = true;
            RecordSkip();
        }
        base.OnClosing(e);
    }

    // "Use this folder": prepare the folder, then save work_folder and setup_seen. Returns
    // why it failed, or null when the window may close.
    private string? TryUseThisFolder()
    {
        try { WorkFolder.Prepare(Folder, contextFactory()); }
        catch (Exception error) { return error.Message; }
        var earlierFolder = settings.WorkFolder;
        int earlierSetupSeen = settings.SetupSeen;
        settings.WorkFolder = Folder;
        settings.SetupSeen = 1;
        try { settings.Save(); }
        catch (Exception error)
        {
            // Cancel must still change nothing, also for the rest of this session.
            settings.WorkFolder = earlierFolder;
            settings.SetupSeen = earlierSetupSeen;
            return "The settings couldn't be saved, so the work folder wasn't stored: "
                + error.Message;
        }
        return null;
    }

    // Skip (or closing) on the first run records that the page was seen. From the settings
    // page nothing is saved. A failed save only shows a message; it never crashes.
    private void RecordSkip()
    {
        if (fromSettingsPage)
        {
            Choice = SetupChoice.Cancelled;
            return;
        }
        settings.SetupSeen = 1;
        try { settings.Save(); }
        catch (Exception error)
        {
            ShowSetupMessage("The settings couldn't be saved, so the setup will be shown again "
                + "next time. " + error.Message);
        }
        Choice = SetupChoice.Skipped;
    }

    // Re-reads everything the window shows: the free space, the warnings and the refusal.
    private void Refresh()
    {
        var context = contextFactory();
        PathText.Text = Folder;
        var free = WorkFolder.FreeSpace(Folder, context);
        FreeSpaceText.Text = free is { } bytes
            ? $"{FormatGb(bytes)} free on this drive."
            : "The free space of this drive can't be read.";
        var warnings = new List<string>();
        if (free is not null && free.Value < WorkFolder.LowFreeSpaceBytes)
            warnings.Add("This drive has less than 5 GB free. Studio can still use the folder, "
                + "but projects need room.");
        if (context.OneDriveFolders.Any(oneDrive => IsAtOrInside(Folder, oneDrive)))
            warnings.Add("This folder is in OneDrive, which locks and uploads large files while "
                + "Studio writes. You can still use it.");
        WarningText.Text = string.Join(" ", warnings);
        var reason = WorkFolder.Check(Folder, context);
        ReasonText.Text = reason ?? "";
        UseButton.IsEnabled = reason is null;
    }

    private string? ShowFolderPicker()
    {
        var picker = new OpenFolderDialog { Title = "Choose the work folder" };
        return picker.ShowDialog(this) == true ? picker.FolderName : null;
    }

    private void ShowMessageBox(string message) =>
        MessageBox.Show(this, message, "Mod Studio", MessageBoxButton.OK,
            MessageBoxImage.Information);

    private static string FormatGb(long bytes) =>
        (bytes / (1024.0 * 1024 * 1024)).ToString("0.#", CultureInfo.InvariantCulture) + " GB";

    private static bool IsAtOrInside(string path, string folder)
    {
        var full = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
        var other = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        return full.Equals(other, StringComparison.OrdinalIgnoreCase)
            || full.StartsWith(other + Path.DirectorySeparatorChar,
                StringComparison.OrdinalIgnoreCase);
    }
}
