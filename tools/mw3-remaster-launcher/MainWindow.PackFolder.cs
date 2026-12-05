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
    // Why the current folder exists but cannot be used; null when it works or is only missing.
    private string? _packFolderProblem;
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
    /// folder, a folder that cannot hold a pack library, or <paramref name="libraryIsUnusable"/>
    /// gives a manager in unavailable mode, which creates nothing on disk. The caller decides
    /// what an unavailable folder means for the session.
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
        _packFolderProblem = null;
        PackManager? manager = null;
        if (_packLocation.IsAvailable)
        {
            try
            {
                manager = new PackManager(_dataRoot, packLibraryRoot: _packLocation.Root);
            }
            catch (Exception error) when (IsPackFolderError(error))
            {
                // The folder exists but cannot hold a pack library: for example its "mods"
                // entry is a link or a file, or the folder is read-only.
                _packFolderProblem = error.Message;
                _packLocation = _packLocation with { IsAvailable = false };
            }
        }
        manager ??= PackManager.CreateUnavailable(_dataRoot);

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
        // A notice about updates for packs that are no longer listed would mislead.
        if (unavailable) ForgetPackUpdateNotice();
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
        // The prompt is for a folder that is missing. A folder that is there but cannot be
        // used (_packFolderProblem) is reported with its reason by ReadPacksAtStartup instead;
        // "not found" would be wrong, and Retry could never help.
        while (_packLocation.IsCustom && !_packLocation.IsAvailable && _packFolderProblem == null)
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

        // A failed choice above turns packs off; a later Retry or choice that works must
        // turn them on again, or the folder would be shown while every pack action refuses.
        if (_packLocation.IsAvailable) SetPacksUnavailable(false);
    }

    /// <summary>
    /// Reads the installed packs when the window opens. A folder that exists but cannot be
    /// read turns packs off for the session with a message, instead of stopping the launcher.
    /// </summary>
    private void ReadPacksAtStartup()
    {
        // Packs are already off and there is nothing to explain: the player chose to start
        // without them.
        if (_packsUnavailable && _packFolderProblem == null) return;
        var settings = _settingsMgr.Current;
        var selectionWasMade = settings.PackSelectionInitialized || settings.ActivePacks.Count > 0;
        if (TryReadPacks(selectionWasMade ? settings.ActivePacks : null)) return;

        SetPacksUnavailable(true);
        var reason = _packFolderProblem == null ? "." : ": " + _packFolderProblem;
        ShowPackFolderMessage(
            "The pack folder " + _packLocation.Root + " cannot be used" + reason + "\n\n" +
            "Packs are off for this session. Choose another folder on the MODS & PACKS tab.",
            "Packs are off");
    }

    /// <summary>
    /// Reads the current folder's packs. Returns false, with the manager in unavailable mode
    /// and <see cref="_packFolderProblem"/> set, when the folder cannot be read.
    /// </summary>
    private bool TryReadPacks(List<string>? activeOrder)
    {
        if (!_packLocation.IsAvailable) return false;
        try
        {
            _packMgr.RefreshPacks(activeOrder);
            return true;
        }
        catch (Exception error) when (IsPackFolderError(error))
        {
            BuildPackManagers(libraryIsUnusable: true);
            _packFolderProblem = error.Message;
            return false;
        }
    }

    /// <summary>The errors a folder, its files or its packs can cause; anything else is a bug.</summary>
    private static bool IsPackFolderError(Exception error)
    {
        return error is InvalidOperationException or IOException or UnauthorizedAccessException or
            InvalidDataException;
    }

    private void BtnChangePackFolder_Click(object sender, RoutedEventArgs e)
    {
        // A pack update check holds the current folder's pack manager until its window
        // closes, so it counts as busy too. A game the launcher did not start is found by
        // its process.
        var launcherIsBusy = _nativeSessionActive || _assetInstallActive || _launchPreparing ||
            _assetUpdateWindowOpen || _packMgr.EntryTicks.GameIsRunning;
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
        var switched = SwitchPackFolder(chosenFolder);
        if (switched) SavePackSelection();
        // A failed switch may have rebuilt the pack manager too, so the rows are redrawn
        // either way; otherwise they would still belong to a manager that is gone.
        RefreshPackLibrary();
        UpdateSummaryDisplay();
        if (switched) ReportUnloadedPacks();
        return switched;
    }

    /// <summary>
    /// Names the installed packs that could not be loaded. One damaged pack does not stop
    /// the others, so the folder is used and the player is told which packs are missing.
    /// </summary>
    private void ReportUnloadedPacks()
    {
        if (_packMgr.DiscoveryErrors.Count == 0) return;
        ShowPackFolderMessage(string.Join("\n", _packMgr.DiscoveryErrors),
            "Some installed packs could not be loaded");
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
        var sessionHadNoPacks = _packsUnavailable;
        var managersWereRebuilt = false;
        try
        {
            using var gameGate = GameUpdateGate.Acquire(_dataRoot);
            // The gate covers sessions this launcher started; a game started another way, or
            // still running after the launcher restarted, is found by its process.
            if (_packMgr.EntryTicks.GameIsRunning) throw new InvalidOperationException(PackFolderBusyText);
            Directory.CreateDirectory(chosenFolder);
            _settingsMgr.Current.PackFolder = PackLibrary.NormalizeForSettings(chosenFolder, _dataRoot);
            // Build and read before saving: if the new folder cannot hold a pack library, or
            // its packs cannot be read, the saved setting must still name the folder that works.
            managersWereRebuilt = true;
            BuildPackManagers();
            if (!_packLocation.IsAvailable)
                throw new InvalidOperationException(_packFolderProblem ?? PackManager.UnavailableMessage);
            _packMgr.RefreshPacks(_settingsMgr.Current.ActivePacks);
            _settingsMgr.Save();
            SetPacksUnavailable(false);
            ForgetPackUpdateNotice();
            return true;
        }
        catch (Exception error) when (IsPackFolderError(error))
        {
            // Go back to the previous folder so the window is never left with a manager for
            // one folder and a setting that names another.
            _settingsMgr.Current.PackFolder = previousFolderSetting;
            var message = error.Message;
            // Nothing was rebuilt when the game was running or the folder could not be
            // created, so the working pack manager is kept as it is.
            if (managersWereRebuilt && !RestorePreviousPackFolder(sessionHadNoPacks))
            {
                message += sessionHadNoPacks
                    ? "\n\nPacks stay off for this session."
                    : "\n\nThe previous pack folder is not available either, so packs are off " +
                        "for this session.";
            }
            ShowPackFolderMessage(message, "Cannot change pack folder");
            return false;
        }
    }

    /// <summary>
    /// Rebuilds the pack managers for the saved folder after a failed change and reads its
    /// packs again. Returns false, with packs off for the session and the saved selection
    /// kept, when that folder cannot be used: it may have gone meanwhile (an unplugged
    /// drive). A session started without packs stays without them even if its folder has
    /// come back, because the game runner was told so for the whole session.
    /// </summary>
    private bool RestorePreviousPackFolder(bool sessionHadNoPacks)
    {
        // Only a problem of the previous folder itself is kept. The reason the new folder
        // failed belongs to that folder and has already been shown.
        string? previousFolderProblem = null;
        if (!sessionHadNoPacks)
        {
            BuildPackManagers();
            if (TryReadPacks(_settingsMgr.Current.ActivePacks)) return true;
            previousFolderProblem = _packFolderProblem;
        }

        BuildPackManagers(libraryIsUnusable: true);
        _packFolderProblem = previousFolderProblem;
        SetPacksUnavailable(true);
        return false;
    }
}
