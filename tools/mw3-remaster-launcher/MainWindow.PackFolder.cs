using System.Diagnostics.CodeAnalysis;
using System.IO;
using System.Windows;
using Microsoft.Win32;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

/// <summary>
/// The MODS &amp; PACKS tab's pack folder: showing it, changing it ("start empty") and the
/// prompt shown when a saved custom folder is missing at startup.
/// </summary>
public partial class MainWindow
{
    // These five fields are the folder dialog, the confirmation, the missing-folder prompt,
    // the default folder and the message box used by the pack folder flows. They are public
    // only because the launcher check project cannot see internal members; production code
    // never replaces them. The checks replace them so no real dialog opens and no real
    // C:\Games folder is used.
    public Func<string?> PickPackFolder = null!;
    public Func<string, bool> ConfirmPackFolderChange = null!;
    public Func<string, PackFolderMissingChoice> ChoosePackFolderMissing = null!;
    public Func<string> DefaultPackFolder = () => LauncherPaths.SuggestedPackDirectory();
    public Action<string, string> ShowPackFolderMessage = null!;

    private const string PackFolderBusyText =
        "The pack folder cannot be changed while the game is starting or running, or while a pack " +
        "is being installed. Try again when that has finished.";
    private const string PacksOffText = "Pack folder not available — packs are off for this session";

    // Set when the player chose "Start without packs". While it is set, the saved pack
    // selection is never overwritten, so it returns when the folder is available again.
    private bool _packsUnavailable;
    private PackLibraryLocation _packLocation = null!;
    private readonly ContentReportReader _contentReportReader = new();

    /// <summary>Gives the pack folder seams their real dialogs; they need this window as owner.</summary>
    private void InitializePackFolderPrompts()
    {
        PickPackFolder = PickPackFolderWithDialog;
        ConfirmPackFolderChange = message => MessageBox.Show(this, message, "Change pack folder",
            MessageBoxButton.OKCancel, MessageBoxImage.Question) == MessageBoxResult.OK;
        ChoosePackFolderMissing = AskAboutMissingPackFolder;
        ShowPackFolderMessage = (message, title) => MessageBox.Show(this, message, title,
            MessageBoxButton.OK, MessageBoxImage.Information);
    }

    private string? PickPackFolderWithDialog()
    {
        var dialog = new OpenFolderDialog { Title = "Choose the pack folder" };
        if (_packLocation.IsAvailable) dialog.InitialDirectory = _packLocation.Root;
        return dialog.ShowDialog(this) == true ? dialog.FolderName : null;
    }

    private PackFolderMissingChoice AskAboutMissingPackFolder(string missingFolder)
    {
        var prompt = new PackFolderMissingWindow(missingFolder) { Owner = this };
        prompt.ShowDialog();
        return prompt.Choice;
    }

    /// <summary>
    /// Resolves the saved pack folder and builds the MW3 pack manager for it. A missing custom
    /// folder, or <paramref name="libraryIsUnusable"/>, gives a manager in unavailable mode,
    /// which creates nothing on disk.
    /// </summary>
    [MemberNotNull(nameof(_packMgr), nameof(_packLocation))]
    private void BuildPackManagers(bool libraryIsUnusable = false)
    {
        var previous = _packMgr;
        if (previous != null)
        {
            // Unsubscribe first so the old manager's last report change does not redraw rows.
            previous.ContentReportChanged -= OnPackContentReportChanged;
            previous.SuspendContentReport("The pack folder changed.");
        }

        _packLocation = PackLibrary.Resolve(_settingsMgr.Current, _dataRoot);
        // The caller found that the folder exists but cannot be used as a pack library.
        if (libraryIsUnusable) _packLocation = _packLocation with { IsAvailable = false };
        PackManager manager;
        if (_packLocation.IsAvailable)
            manager = new PackManager(_dataRoot, packLibraryRoot: _packLocation.Root);
        else
            manager = PackManager.CreateUnavailable(_dataRoot);

        // The report always names this manager's folder, even after a later rebuild.
        manager.ConfigureContentReport(token => _contentReportReader.ReadAsync(
            () => _nativeGameRunner.ContentReportCommand(_settingsMgr.Current.GamePath, manager.ModsRoot),
            () => _launchPreparing || _nativeSessionActive || manager.EntryTicks.GameIsRunning, token));
        manager.ContentReportChanged += OnPackContentReportChanged;
        _packMgr = manager;
        _libraryPackMgr = null;
        UpdatePackFolderText();
    }

    private void OnPackContentReportChanged() => Dispatcher.BeginInvoke(new Action(DisplayPackRows));

    /// <summary>Another game's packs live in the same library, or nowhere when it is unavailable.</summary>
    private PackManager BuildOtherGamePackManager(string gameId)
    {
        if (_packLocation.IsAvailable)
            return new PackManager(_dataRoot, gameId, packLibraryRoot: _packLocation.Root);
        return PackManager.CreateUnavailable(_dataRoot, gameId);
    }

    private void UpdatePackFolderText()
    {
        TxtPackFolder.Text = _packLocation.IsAvailable ? "Pack folder: " + _packLocation.Root : PacksOffText;
        TxtPackFolder.ToolTip = _packLocation.Root;
    }

    /// <summary>
    /// Saves the enabled packs and marks the selection as made. In a session started without
    /// packs this does nothing, because the empty list would replace the player's selection.
    /// </summary>
    private void SavePackSelection()
    {
        if (_packsUnavailable) return;
        var settings = _settingsMgr.Current;
        settings.ActivePacks = _packMgr.GetActivePackIds();
        settings.PackSelectionInitialized = true;
        var hasEnvironmentPack = _packMgr.Packs.Any(pack =>
            pack.NativePayload?.Profile == "prepared-environment-v1");
        settings.EnvironmentPackSelectionInitialized |= hasEnvironmentPack;
        _settingsMgr.Save();
    }

    /// <summary>
    /// Turns the session's packs off or back on. The game runner keeps its own copy, so a
    /// launch in a session without packs passes no pack library even if the folder returns.
    /// </summary>
    private void SetPacksUnavailable(bool unavailable)
    {
        _packsUnavailable = unavailable;
        _nativeGameRunner.PacksOffForSession = unavailable;
    }

    /// <summary>Shows the shared refusal and returns true while this session has no packs.</summary>
    private bool RefuseWhilePacksUnavailable()
    {
        if (!_packsUnavailable) return false;
        ShowPackFolderMessage(PackManager.UnavailableMessage, "Packs are off");
        return true;
    }

    /// <summary>
    /// Asks what to do while the saved custom folder is missing. Runs before the first pack
    /// refresh, so nothing is created, installed or saved before the player chooses.
    /// </summary>
    private void ResolveMissingPackFolder()
    {
        while (_packLocation.IsCustom && !_packLocation.IsAvailable)
        {
            var choice = ChoosePackFolderMissing(_packLocation.Root);
            switch (choice)
            {
                case PackFolderMissingChoice.Retry:
                    BuildPackManagers();
                    break;
                case PackFolderMissingChoice.Choose:
                    var chosenFolder = PickPackFolder();
                    if (chosenFolder != null) TryUsePackFolder(chosenFolder);
                    break;
                case PackFolderMissingChoice.UseDefault:
                    TryUsePackFolder(DefaultPackFolder());
                    break;
                default:
                    SetPacksUnavailable(true);
                    UpdatePackFolderText();
                    return;
            }
        }
    }

    private void BtnChangePackFolder_Click(object sender, RoutedEventArgs e)
    {
        var launcherIsBusy = _nativeSessionActive || _assetInstallActive || _launchPreparing;
        if (launcherIsBusy)
        {
            // Say why nothing happens; a button that silently ignores a click looks broken.
            ShowPackFolderMessage(PackFolderBusyText, "Cannot change pack folder");
            return;
        }
        var chosenFolder = PickPackFolder();
        if (chosenFolder == null) return;
        if (!IsAcceptablePackFolder(chosenFolder)) return;

        var oldFolder = _packLocation.Root;
        var confirmation =
            "The launcher will use " + chosenFolder + " for packs.\n\n" +
            "Packs already in that folder will be used.\n" +
            "The old folder " + oldFolder + " is left untouched.\n" +
            "Enabled packs that are not in the new folder are switched off.";
        if (!ConfirmPackFolderChange(confirmation)) return;

        SwitchPackFolderAndRefresh(chosenFolder);
    }

    /// <summary>
    /// Switches to the chosen folder and shows its packs. Enabled packs that are not in the
    /// new folder drop out of the saved selection here. Returns false, with the reason
    /// already shown, when the folder could not be switched.
    /// </summary>
    private bool SwitchPackFolderAndRefresh(string chosenFolder)
    {
        if (!SwitchPackFolder(chosenFolder)) return false;
        SavePackSelection();
        RefreshPackLibrary();
        UpdateSummaryDisplay();
        return true;
    }

    /// <summary>Validates and switches to a folder chosen at the missing-folder prompt.</summary>
    private void TryUsePackFolder(string chosenFolder)
    {
        if (IsAcceptablePackFolder(chosenFolder)) SwitchPackFolder(chosenFolder);
    }

    private bool IsAcceptablePackFolder(string chosenFolder)
    {
        var refusal = PackLibrary.ValidateChoice(chosenFolder, _dataRoot, _basePath,
            _settingsMgr.Current.GamePath, _packLocation.Root);
        if (refusal == null) return true;
        ShowPackFolderMessage(refusal, "Cannot use this pack folder");
        return false;
    }

    /// <summary>
    /// Creates the chosen folder, reads its packs, saves it and rebuilds the pack managers.
    /// The game gate keeps a game session or pack install from starting while the folder
    /// changes. On failure the reason is shown and the previous folder stays in use.
    /// </summary>
    private bool SwitchPackFolder(string chosenFolder)
    {
        var previousFolderSetting = _settingsMgr.Current.PackFolder;
        try
        {
            using var gameGate = GameUpdateGate.Acquire(_dataRoot);
            // The gate covers sessions this launcher started; a game started another way, or
            // still running after the launcher restarted, is found by its process.
            _packMgr.EntryTicks.RequireGameClosed();
            Directory.CreateDirectory(chosenFolder);
            _settingsMgr.Current.PackFolder = PackLibrary.NormalizeForSettings(chosenFolder, _dataRoot);
            // Build and read before saving: if the new folder cannot hold a pack library, or
            // its packs cannot be read, the saved setting must still name the folder that works.
            BuildPackManagers();
            _packMgr.RefreshPacks(_settingsMgr.Current.ActivePacks);
            _settingsMgr.Save();
            SetPacksUnavailable(false);
            return true;
        }
        catch (Exception error) when (error is InvalidOperationException or IOException or
            UnauthorizedAccessException or InvalidDataException)
        {
            // Go back to the previous folder so the window is never left with a manager for
            // one folder and a setting that names another.
            _settingsMgr.Current.PackFolder = previousFolderSetting;
            var message = error.Message;
            if (!RestorePreviousPackFolder())
            {
                message += "\n\nThe previous pack folder is not available either, so packs are off " +
                    "for this session.";
            }
            ShowPackFolderMessage(message, "Cannot change pack folder");
            return false;
        }
    }

    /// <summary>
    /// Rebuilds the pack managers for the saved folder after a failed change and lists its
    /// packs again. The previous folder may have gone meanwhile (an unplugged drive); then
    /// packs are turned off for the session, so the saved selection is kept, and this
    /// returns false.
    /// </summary>
    private bool RestorePreviousPackFolder()
    {
        try
        {
            BuildPackManagers();
            if (_packLocation.IsAvailable)
            {
                _packMgr.RefreshPacks(_settingsMgr.Current.ActivePacks);
                return true;
            }
        }
        catch (Exception error) when (error is InvalidOperationException or IOException or
            UnauthorizedAccessException or InvalidDataException)
        {
            // Fall through: the previous folder cannot be used either.
        }

        BuildPackManagers(libraryIsUnusable: true);
        SetPacksUnavailable(true);
        return false;
    }
}
