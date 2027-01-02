using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using CoreCriticalModStudio.Core;
using Microsoft.Win32;
using MW3RemasterLauncher.Core;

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
        try { Folder = settings.WorkFolder ?? WorkFolder.Suggest(contextFactory()); }
        catch (Exception error) when (IsReadError(error))
        {
            // Without a suggestion the user can still choose a folder, or skip.
            ShowReadProblem(error);
            return;
        }
        Refresh();
    }

    /// <summary>The folder that would become the work folder.</summary>
    internal string Folder { get; private set; } = "";

    /// <summary>The one settings object the window works on.</summary>
    internal ModStudioSettings Settings => settings;

    /// <summary>How the window ended; null while it is open.</summary>
    internal SetupChoice? Choice { get; private set; }

    // Checks replace these, which would otherwise wait for a person.
    internal Func<string?> PickSetupFolder { get; set; }
    internal Action<string> ShowSetupMessage { get; set; }

    private void ChooseClick(object sender, RoutedEventArgs e)
    {
        string? folder;
        try { folder = PickSetupFolder(); }
        catch (Exception error) when (IsReadError(error))
        {
            ShowReadProblem(error);
            return;
        }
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
        var before = settings.CaptureState();
        settings.WorkFolder = Folder;
        settings.SetupSeen = 1;
        try { settings.Save(); }
        catch (Exception error)
        {
            // A failed save leaves the settings object exactly as it was, changed fields
            // included, so Cancel must still change nothing, also for the rest of this session.
            settings.Restore(before);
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
        var before = settings.CaptureState();
        settings.SetupSeen = 1;
        try { settings.Save(); }
        catch (Exception error)
        {
            // Undo the change as well, so a later save of another field doesn't write
            // setup_seen.
            settings.Restore(before);
            ShowSetupMessage("The settings couldn't be saved, so the setup will be shown again "
                + "next time. " + error.Message);
        }
        Choice = SetupChoice.Skipped;
    }

    // Re-reads everything the window shows: the free space, the warnings and the refusal.
    private void Refresh()
    {
        try
        {
            var context = contextFactory();
            PathText.Text = Folder;
            var free = WorkFolder.FreeSpace(Folder, context);
            FreeSpaceText.Text = free is { } bytes
                ? $"{FormatGb(bytes)} free on this drive."
                : "The free space of this drive can't be read.";
            var reason = WorkFolder.Check(Folder, context);
            ReasonText.Text = reason ?? "";
            UseButton.IsEnabled = reason is null;
            var warnings = new List<string>();
            if (free is not null && free.Value < WorkFolder.LowFreeSpaceBytes)
                warnings.Add("This drive has less than 5 GB free. Studio can still use the folder, "
                    + "but projects need room.");
            var oneDriveFolder = context.OneDriveFolders.FirstOrDefault(
                oneDrive => IsAtOrInside(Folder, oneDrive));
            if (oneDriveFolder is not null)
            {
                if (reason is null)
                    warnings.Add("This folder is in OneDrive, which locks and uploads large files "
                        + "while Studio writes. You can still use it.");
                else if (reason.Contains("is a link", StringComparison.Ordinal))
                    warnings.Add($"OneDrive manages this folder, so Studio needs a folder outside "
                        + $"OneDrive. Choose a folder that is not in \"{oneDriveFolder}\".");
            }
            WarningText.Text = string.Join(" ", warnings);
        }
        catch (Exception error) when (IsReadError(error)) { ShowReadProblem(error); }
    }

    private static bool IsReadError(Exception error) =>
        error is IOException or UnauthorizedAccessException or InvalidDataException;

    // An error while reading the computer is shown as the reason the folder can't be used.
    private void ShowReadProblem(Exception error)
    {
        ReasonText.Text = "This folder can't be checked, because the computer couldn't be "
            + $"read: {error.Message}";
        UseButton.IsEnabled = false;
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
        return PackLibrary.IsAtOrInside(full, other);
    }
}
