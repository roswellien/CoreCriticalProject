using System.Collections.ObjectModel;
using System.ComponentModel;
using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using CoreCriticalModStudio.Core;
using Microsoft.Win32;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// Edits, validates, exports and installs one campaign project. The window asks before replacing
/// or closing a changed project; the section tracks pending edits and inline field errors until
/// saving succeeds.
/// </summary>
public partial class CampaignSection : UserControl, IStudioSection
{
    internal const string CardShownMessage =
        "The game shows the picture, author and description in its campaign menu.";
    internal const string CardNotShownMessage =
        "The installed game can't show the picture, author and description yet, so an export "
        + "leaves them out. Update the game to use them.";

    // Shown under the branch lists when the runtime does not report campaign-branches
    // and the project uses branches or a chosen next mission; the same text the Python
    // check reports as the branches-unsupported problem.
    internal const string BranchesUnsupportedMessage =
        "This campaign uses branches or a chosen next mission, which the installed game "
        + "version cannot play. Update the game, or clear them.";

    private const int MaxPreviewPixelWidth = 312;

    private static readonly JsonSerializerOptions PrettyJson = new() { WriteIndented = true };

    private readonly ObservableCollection<MissionRow> missionRows = new();
    private readonly List<CampaignMap> loadedMaps = new();
    private readonly CancellationTokenSource lifetime = new();
    private CancellationTokenSource? operationCancellation;
    private CancellationTokenSource? backgroundMapCancellation;
    private int mapLoadSequence;
    private bool installationInProgress;
    private bool launchStarting;
    // True only for "Install and play": that operation starts the game after the install.
    private bool launchWillFollow;
    private bool loadingProjectEditors;
    private bool loadingMissionEditors;
    private bool branchesSupported;
    private bool mapsRuntimeQueried;

    public CampaignSection()
    {
        InitializeComponent();
        MissionList.ItemsSource = missionRows;
        PickPictureFile = ShowPicturePicker;
        PickMapProjectFolder = ShowMapProjectFolderPicker;
        PickExportedPackFile = ShowPackFilePicker;
        AskYesNoQuestion = ShowYesNoQuestion;
        AskChoiceQuestion = ShowChoiceQuestion;
        // The hint says why the button is grey, so it must not show on a usable button.
        InstallButton.IsEnabledChanged += (_, _) =>
            ToolTipService.SetIsEnabled(InstallButton, !InstallButton.IsEnabled);
        CreateMapExports = CreateDefaultMapExports;
        CardMenuNote.Text = CardShownMessage;
    }

    public event Action? BusyChanged;

    /// <summary>Raised once a project has replaced the previous one.</summary>
    public event Action<StudioProject>? ProjectOpened;

    internal CampaignProject? Project { get; private set; }
    public StudioProject? OpenProject => Project;
    public bool HasUnsavedChanges { get; internal set; }
    public bool IsBusy { get; private set; }
    internal bool IsClosed { get; private set; }
    internal CampaignExport? CheckedExport { get; private set; }

    // The tools behind the buttons. Checks replace them with fakes.
    public ModStudioLayout? Layout { get; set; }
    internal Func<ModStudioLayout, CampaignBridge> CreateBridge { get; set; } =
        tools => new CampaignBridge(tools);
    internal Func<LauncherInputs>? ResolveLauncherInputs { get; set; }
    internal Func<CampaignExport, IProgress<PackInstallProgress>, Action<string>,
        CancellationToken, Task<InstallAndTestResult>>? InstallPack { get; set; }
    internal Func<string?> PickPictureFile { get; set; }

    // The dialogs and tools behind "From map project…". Checks replace them with fakes.
    internal Func<string, string?> PickMapProjectFolder { get; set; }
    internal Func<string, string?> PickExportedPackFile { get; set; }
    internal Func<string, string, bool> AskYesNoQuestion { get; set; }
    internal Func<string, string, IReadOnlyList<string>, int> AskChoiceQuestion { get; set; }
    internal Func<MapProject, MapExports> CreateMapExports { get; set; }
    internal Func<ExportRun, IProgress<PackInstallProgress>?, Action<string>?,
        CancellationToken, Task<InstallAndTestResult>>? InstallOnlyPack { get; set; }

    // This section has nothing that only runs while it is visible.
    public void SetActive(bool active) { }

    internal IReadOnlyList<MissionRow> Rows => missionRows;
    internal IReadOnlyList<CampaignMap> LoadedMaps => loadedMaps;

    /// <summary>Whether the last campaign-maps reply reported the branches capability.</summary>
    internal bool BranchesSupported => branchesSupported;

    /// <summary>
    /// Whether the last campaign-maps reply came from a runtime that was actually asked
    /// (false when the pack library held no gameplay packs and the game never ran).
    /// </summary>
    internal bool MapsRuntimeQueried => mapsRuntimeQueried;

    /// <summary>
    /// Releases cancellation resources. Called once the window is certain to close.
    /// </summary>
    public void Shutdown()
    {
        if (IsClosed) return;
        IsClosed = true;
        CancelBackgroundMapLoad();
        lifetime.Cancel();
        lifetime.Dispose();
    }

    internal async Task UseProjectAsync(CampaignProject opened)
    {
        ArgumentNullException.ThrowIfNull(opened);
        CancelBackgroundMapLoad();
        DetachRunningOperation();
        ClearCheckedExport();
        ClearFeedback();
        loadedMaps.Clear();
        branchesSupported = false;
        mapsRuntimeQueried = false;
        PopulateMapPickers();
        CardMenuNote.Text = CardShownMessage;

        Project = opened;
        HasUnsavedChanges = false;
        LoadProjectEditors(opened);
        ReloadMissionRows(opened);
        ProjectOpened?.Invoke(opened);
        SetBusy(false);

        if (Layout is null)
        {
            Status.Text = "Campaign opened.";
            return;
        }

        Status.Text = "Campaign opened. Loading installed maps…";
        await LoadMapsAsync(opened, blockUi: false);
    }

    /// <summary>Closes the open campaign project and resets the section to its empty state.</summary>
    public void CloseProject()
    {
        if (Project is null) return;
        CancelBackgroundMapLoad();
        DetachRunningOperation();
        ClearCheckedExport();
        Project = null;
        HasUnsavedChanges = false;
        loadedMaps.Clear();
        branchesSupported = false;
        mapsRuntimeQueried = false;
        PopulateMapPickers();
        missionRows.Clear();
        ClearEditors();
        ClearFeedback();
        SetBusy(false);
        Status.Text = "Create or open a campaign project to begin.";
    }

    /// <summary>Makes a pack that passed its checks available to Install and play.</summary>
    internal void AcceptCheckedExport(CampaignExport export)
    {
        CheckedExport = export;
        SetBusy(IsBusy);
    }

    public bool SaveProject()
    {
        if (Project is null) return true;
        if (IsBusy) return false;
        if (FindFirstMissionFieldError() is { } invalid)
        {
            MissionList.SelectedItem = invalid.Row;
            MissionList.ScrollIntoView(invalid.Row);
            // Selecting the row again is a no-op when it is already selected, so open the
            // expander directly too.
            OpenSavedOnlyExpanderOnError(invalid.Row);
            Status.Text = invalid.Message;
            Details.Text = invalid.Message;
            return false;
        }

        try
        {
            Project.Save();
            HasUnsavedChanges = false;
            Status.Text = "Campaign saved.";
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
        ShowErrorDetails(error);
    }

    // An error the modder can act on shows only its message in Details; the full exception
    // text, stack trace included, goes to the Technical details expander.
    private void ShowErrorDetails(Exception error)
    {
        if (error is IOException or InvalidOperationException or InvalidDataException
            or UnauthorizedAccessException)
        {
            Details.Text = error.Message;
            SetTechnicalDetails(error.ToString());
        }
        else
        {
            Details.Text = error.ToString();
        }
    }

    // Fills the Technical details expander, which stays collapsed while it has nothing.
    internal void SetTechnicalDetails(string text)
    {
        if (TechnicalDetailsText is null) return;
        TechnicalDetailsText.Text = text;
        TechnicalDetails.Visibility = string.IsNullOrEmpty(text)
            ? Visibility.Collapsed
            : Visibility.Visible;
    }

    // Internal because a check's fake installer reports the same phases as the real one.
    internal void ShowPhase(string phase) => OnUi(() =>
    {
        if (phase is "Installing" or "Starting")
            operationCancellation?.Token.ThrowIfCancellationRequested();
        Status.Text = phase + "…";
        OperationProgress.IsIndeterminate = true;
        if (phase == "Installing")
        {
            installationInProgress = true;
            CancellationNote.Text =
                "Installation finishes its transaction before cancellation takes effect.";
        }
        if (phase == "Starting")
        {
            launchStarting = true;
            CancelButton.IsEnabled = false;
            CancellationNote.Text = "Starting the game; cancellation is no longer available.";
        }
    });

    internal async Task RefreshMapsAsync()
    {
        if (IsBusy || Project is null) return;
        await LoadMapsAsync(Project, blockUi: true);
    }

    internal async Task CheckCurrentAsync()
    {
        if (IsBusy || Project is null) return;
        var current = Project;
        bool StillCurrent() => !IsClosed && ReferenceEquals(Project, current);

        try { RequireSavedProject(current, "checking"); }
        catch (Exception error) { ShowError(error); return; }

        using var cancellation = BeginOperation();
        ShowPhase("Checking");
        try
        {
            var layout = Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var bridge = CreateBridge(layout);
            var resolveInputs = ResolveLauncherInputs
                ?? (() => LauncherSettingsSnapshot.Resolve(layout, LauncherPaths.DataRoot));
            var problems = await Task.Run(async () =>
            {
                var (inputs, modsRoot) = CampaignExports.ResolveInputsAndLibrary(
                    resolveInputs, LauncherPaths.DataRoot);
                return await bridge.ValidateAsync(
                    current.CampaignFilePath, inputs.RuntimeExecutable,
                    inputs.StockRoot, modsRoot, cancellation.Token);
            }, cancellation.Token);

            if (!StillCurrent()) return;
            ApplyProblems(problems);
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            if (!StillCurrent()) return;
            Status.Text = "Campaign check cancelled.";
        }
        catch (Exception error)
        {
            if (!StillCurrent()) return;
            ShowError(error);
        }
        finally
        {
            if (ReferenceEquals(operationCancellation, cancellation)) EndOperation();
        }
    }

    internal async Task ExportCurrentAsync()
    {
        if (IsBusy || Project is null) return;
        var current = Project;
        bool StillCurrent() => !IsClosed && ReferenceEquals(Project, current);

        ClearCheckedExport();
        try { RequireSavedProject(current, "exporting"); }
        catch (Exception error) { ShowError(error); return; }

        using var cancellation = BeginOperation();
        ShowPhase("Preparing");
        try
        {
            var layout = Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var exports = new CampaignExports(
                current, CreateBridge(layout), layout, LauncherPaths.DataRoot,
                ResolveLauncherInputs);
            var export = await Task.Run(() => exports.ExportAsync(
                cancellation.Token,
                phase => { if (StillCurrent()) ShowPhase(phase); }));

            if (!StillCurrent()) return;
            AcceptCheckedExport(export);
            Status.Text = "Export checked: " + export.Run.Archive;
            // Details shows only what the modder sees; hash, entry ID and build-folder
            // bookkeeping go to the Technical details expander.
            var detailLines = new List<string>
            {
                "Exported and checked: " + export.Run.Archive
            };
            foreach (var note in export.Notes)
                detailLines.Add("Note: " + note);
            Details.Text = string.Join("\n", detailLines);
            var technicalLines = new List<string>
            {
                "SHA-256: " + export.Run.Sha256,
                "Entry ID: " + export.EntryId,
                "Export folders, including failed or cancelled runs, are retained. "
                + "Remove unneeded build folders manually when no operation is running."
            };
            SetTechnicalDetails(string.Join("\n", technicalLines));
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            if (!StillCurrent()) return;
            ShowError(new IOException("Export cancelled. No pack is ready to install."));
        }
        catch (Exception error)
        {
            if (!StillCurrent()) return;
            ShowError(error);
        }
        finally
        {
            if (ReferenceEquals(operationCancellation, cancellation)) EndOperation();
        }
    }

    internal async Task InstallCurrentAsync()
    {
        if (IsBusy || Project is null || CheckedExport is null) return;
        var current = Project;
        var export = CheckedExport;
        bool StillCurrent() => !IsClosed && ReferenceEquals(Project, current);

        using var cancellation = BeginOperation();
        launchWillFollow = true;
        ShowPhase("Checking");
        var progress = new InstallProgress(value =>
        {
            if (StillCurrent()) ShowInstallProgress(value);
        });
        void Log(string message) => OnUi(() =>
        {
            if (ReferenceEquals(Project, current)) Details.AppendText(message + "\n");
        });

        try
        {
            var installPack = InstallPack;
            InstallAndTestResult result;
            if (installPack is not null)
            {
                result = await Task.Run(
                    () => installPack(export, progress, Log, cancellation.Token));
            }
            else
            {
                var layout = Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
                var campaignBridge = CreateBridge(layout);
                var service = new InstallAndTest(
                    layout, LauncherPaths.DataRoot, new BridgeClient(layout),
                    loadInputs: ResolveLauncherInputs,
                    createInstaller: (data, library) => new WindowPackInstaller(
                        new PackManager(data, packLibraryRoot: library),
                        () => { if (StillCurrent()) ShowPhase("Installing"); }),
                    launch: (settings, directories, log, arguments) =>
                    {
                        // Synchronous before Launch so Cancel cannot remain enabled once
                        // game startup has begun.
                        if (StillCurrent()) ShowPhase("Starting");
                        var runner = new NativeGameRunner(
                            layout.InstallRoot, LauncherPaths.DataRoot);
                        var process = runner.Launch(
                            settings, directories, log, extraArguments: arguments);
                        return new StudioLaunch(process, runner.LastSessionCompletion);
                    },
                    checkPack: (run, inputs, modsRoot, token) => campaignBridge.CheckAsync(
                        run.Archive, inputs.RuntimeExecutable, inputs.StockRoot, modsRoot, token),
                    launchArguments: new[] { "--entry", export.EntryId, "--entry-play" });
                result = await Task.Run(
                    () => service.InstallAsync(export.Run, progress, Log, cancellation.Token));
            }

            if (!StillCurrent()) return;
            ClearCheckedExport();
            var technicalLines = new List<string>
            {
                InstallAndTest.InstalledDetails(result.InstalledPack)
            };
            Details.AppendText(result.Message + "\n");
            foreach (var warning in result.Warnings)
                Details.AppendText(warning.EntryId + ": " + warning.Reason + "\n");
            if (result.Launched)
            {
                Status.Text = "Installed. The game is starting.";
                technicalLines.Add("Launch arguments: --entry " + export.EntryId + " --entry-play");
                Details.AppendText(
                    "Game process started; reaching the pilot screen is not confirmed.\n");
            }
            else
            {
                // A completed install whose launch failed says so plainly, with the reason.
                Status.Text = result.Message;
            }
            SetTechnicalDetails(string.Join("\n", technicalLines));
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            if (!StillCurrent()) return;
            ShowError(new IOException(
                "Install cancelled before installation. No game was started."));
        }
        catch (Exception error)
        {
            if (!StillCurrent()) return;
            ShowError(error);
        }
        finally
        {
            if (ReferenceEquals(operationCancellation, cancellation)) EndOperation();
        }
    }

    private async Task LoadMapsAsync(CampaignProject current, bool blockUi)
    {
        CancelBackgroundMapLoad();
        CancellationTokenSource cancellation;
        if (blockUi)
        {
            cancellation = BeginOperation();
            Status.Text = "Loading installed maps…";
        }
        else
        {
            cancellation = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
            backgroundMapCancellation = cancellation;
        }

        // Taken last: BeginOperation also cancels background loads, which moves the sequence on.
        int loadId = ++mapLoadSequence;
        bool StillValid() =>
            !IsClosed && ReferenceEquals(Project, current) && loadId == mapLoadSequence;

        try
        {
            var layout = Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var bridge = CreateBridge(layout);
            var resolveInputs = ResolveLauncherInputs
                ?? (() => LauncherSettingsSnapshot.Resolve(layout, LauncherPaths.DataRoot));
            var library = await Task.Run(async () =>
            {
                var (inputs, modsRoot) = CampaignExports.ResolveInputsAndLibrary(
                    resolveInputs, LauncherPaths.DataRoot);
                return await bridge.ListMapsAsync(
                    inputs.RuntimeExecutable, inputs.StockRoot, modsRoot, cancellation.Token);
            }, cancellation.Token);

            if (!StillValid()) return;
            ApplyMapLibrary(library);
            Status.Text = loadedMaps.Count == 0
                ? "No installed map packs found."
                : $"Loaded {loadedMaps.Count} installed map pack(s).";
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            if (!StillValid()) return;
            if (blockUi) Status.Text = "Map refresh cancelled.";
        }
        catch (Exception error)
        {
            if (!StillValid()) return;
            Status.Text = "Could not load installed maps: " + error.Message;
            ShowErrorDetails(error);
        }
        finally
        {
            if (blockUi)
            {
                if (ReferenceEquals(operationCancellation, cancellation)) EndOperation();
            }
            else if (ReferenceEquals(backgroundMapCancellation, cancellation))
            {
                backgroundMapCancellation = null;
            }
            cancellation.Dispose();
        }
    }

    private void CancelBackgroundMapLoad()
    {
        mapLoadSequence++;
        var previous = backgroundMapCancellation;
        backgroundMapCancellation = null;
        if (previous is null) return;
        try { previous.Cancel(); }
        catch (ObjectDisposedException) { }
    }

    // Puts a freshly read map library into the pickers; the map load and the map-project
    // import both end here.
    private void ApplyMapLibrary(CampaignMapLibrary library)
    {
        loadedMaps.Clear();
        loadedMaps.AddRange(library.Packs);
        branchesSupported = library.BranchesSupported;
        mapsRuntimeQueried = library.RuntimeQueried;
        // Without an installed map the game isn't asked, so its answer means nothing then.
        var cardIsLeftOut = loadedMaps.Count > 0 && !library.CardKeysSupported;
        CardMenuNote.Text = cardIsLeftOut ? CardNotShownMessage : CardShownMessage;
        PopulateMapPickers();
        UpdateMissionButtons();
        RefreshBranchPickers();
    }

    private void DetachRunningOperation()
    {
        var previous = operationCancellation;
        bool wasStarting = launchStarting;
        operationCancellation = null;
        installationInProgress = false;
        launchStarting = false;
        launchWillFollow = false;
        OperationProgress.Visibility = Visibility.Collapsed;
        CancellationNote.Text = "";
        if (previous is not null && !wasStarting)
        {
            try { previous.Cancel(); }
            catch (ObjectDisposedException) { }
        }
    }

    private void LoadProjectEditors(CampaignProject project)
    {
        loadingProjectEditors = true;
        try
        {
            TitleEditor.Text = project.Title;
            IdEditor.Text = project.Id;
            VersionEditor.Text = project.Version;
            AuthorEditor.Text = project.Author;
            DescriptionEditor.Text = project.Description;
            RefreshCardPicturePreview(project);
        }
        finally { loadingProjectEditors = false; }
    }

    private void ClearEditors()
    {
        loadingProjectEditors = true;
        try
        {
            TitleEditor.Text = "";
            IdEditor.Text = "";
            VersionEditor.Text = "";
            AuthorEditor.Text = "";
            DescriptionEditor.Text = "";
            CardPicturePreview.Source = null;
            CardPictureName.Text = "No picture";
            CardPictureError.Text = "";
        }
        finally { loadingProjectEditors = false; }
        LoadMissionEditors(null);
    }

    private void ReloadMissionRows(CampaignProject project)
    {
        missionRows.Clear();
        for (int index = 0; index < project.Missions.Count; index++)
            missionRows.Add(new MissionRow(project.Missions[index], index));
        MissionList.SelectedItem = missionRows.FirstOrDefault();
        LoadMissionEditors(MissionList.SelectedItem as MissionRow);
    }

    private void LoadMissionEditors(MissionRow? row)
    {
        loadingMissionEditors = true;
        try
        {
            if (row is null)
            {
                MissionTitleEditor.Text = "";
                BriefingEditor.Text = "";
                SalvageEditor.Text = "";
                PilotRosterEditor.Text = "";
                SalvageError.Text = "";
                PilotRosterError.Text = "";
            }
            else
            {
                MissionTitleEditor.Text = row.Entry.Title;
                BriefingEditor.Text = row.Entry.BriefingText;
                SalvageEditor.Text = row.InvalidSalvageText
                    ?? FormatOptionalJson(row.Entry.SalvageConfig);
                PilotRosterEditor.Text = row.InvalidPilotRosterText
                    ?? FormatOptionalJson(row.Entry.PilotRoster);
                SalvageError.Text = row.SalvageError ?? "";
                PilotRosterError.Text = row.PilotRosterError ?? "";
            }
            RefreshSavedOnlyExpander(row);
            RefreshBranchPickers();
        }
        finally { loadingMissionEditors = false; }
        UpdateMissionButtons();
    }

    // The saved-only fields sit in a closed expander; selecting a mission with a salvage or
    // roster error opens it so the error is seen.
    private void RefreshSavedOnlyExpander(MissionRow? row) =>
        SavedOnlyExpander.IsExpanded = row is not null
            && (!string.IsNullOrEmpty(row.SalvageError)
                || !string.IsNullOrEmpty(row.PilotRosterError));

    private void OpenSavedOnlyExpanderOnError(MissionRow row)
    {
        if (!string.IsNullOrEmpty(row.SalvageError)
            || !string.IsNullOrEmpty(row.PilotRosterError))
        {
            SavedOnlyExpander.IsExpanded = true;
        }
    }

    // Rebuilds the three branch lists for the selected mission. Runs whenever missions are
    // added, removed, moved or renamed, because the lists show later missions by
    // position and title, and whenever the runtime capability answer arrives.
    private void RefreshBranchPickers()
    {
        bool wasLoading = loadingMissionEditors;
        loadingMissionEditors = true;
        try
        {
            var row = MissionList.SelectedItem as MissionRow;
            bool canEdit = row is not null && !IsBusy && Project is not null;
            // A branch_conditions value that is not a JSON object is never overwritten,
            // so its pickers stay disabled: no choice there can change the project.
            bool branchConditionsEditable =
                row is not null && row.Entry.BranchConditionsIsEditable;

            var laterOptions = new List<BranchTargetOption>();
            if (row is not null)
            {
                for (int index = row.Index + 1; index < missionRows.Count; index++)
                {
                    var later = missionRows[index];
                    var laterId = later.Entry.MissionId;
                    // A later mission with no usable ID (empty, or the reserved "end"
                    // in any case) can never be a target, so it is not offered.
                    if (string.IsNullOrWhiteSpace(laterId)
                        || string.Equals(laterId, CampaignMissionEntry.EndTarget,
                            StringComparison.OrdinalIgnoreCase))
                    {
                        continue;
                    }
                    laterOptions.Add(new BranchTargetOption(
                        $"{later.Position}: {MissionLabel(later)}", laterId));
                }
            }

            var nextOptions = new List<BranchTargetOption> { new("Next in the list", null) };
            nextOptions.AddRange(laterOptions);
            nextOptions.Add(
                new BranchTargetOption("End of campaign", CampaignMissionEntry.EndTarget));
            PopulateTargetPicker(
                NextMissionPicker, nextOptions, row?.Entry.NextMissionId, canEdit);

            var completeOptions = NewBranchOptions(laterOptions);
            PopulateTargetPicker(
                SecondaryCompletePicker,
                completeOptions,
                row?.Entry.GetBranchConditionDisplayTarget(
                    CampaignMissionEntry.SecondaryCompleteCondition),
                canEdit && branchConditionsEditable);

            var failedOptions = NewBranchOptions(laterOptions);
            PopulateTargetPicker(
                SecondaryFailedPicker,
                failedOptions,
                row?.Entry.GetBranchConditionDisplayTarget(
                    CampaignMissionEntry.SecondaryFailedCondition),
                canEdit && branchConditionsEditable);

            BranchConditionsError.Text =
                row is null ? "" : UnknownBranchConditionsMessage(row.Entry);
            BranchesUnsupportedNote.Text = BranchesUnsupportedMessage;
            BranchesUnsupportedNote.Visibility =
                // The game is only asked when the library holds gameplay packs; without
                // an answer, a missing capability says nothing about the installed game.
                !branchesSupported && mapsRuntimeQueried
                    && Project is not null && ProjectUsesBranches(Project)
                    ? Visibility.Visible
                    : Visibility.Collapsed;
        }
        finally { loadingMissionEditors = wasLoading; }
    }

    private static List<BranchTargetOption> NewBranchOptions(List<BranchTargetOption> laterOptions)
    {
        var options = new List<BranchTargetOption> { new("No branch", null) };
        options.AddRange(laterOptions);
        options.Add(new BranchTargetOption("End of campaign", CampaignMissionEntry.EndTarget));
        return options;
    }

    // Fills one list and selects the stored target. A stored target that is not in the
    // list (an earlier or removed mission) is kept and shown as "Missing: <id>".
    private static void PopulateTargetPicker(
        ComboBox picker, List<BranchTargetOption> options, string? stored, bool enabled)
    {
        picker.IsEnabled = enabled;
        string? value = string.IsNullOrEmpty(stored) ? null : stored;
        BranchTargetOption selected;
        if (value is null)
        {
            selected = options[0];
        }
        else
        {
            selected = options.FirstOrDefault(option =>
                    string.Equals(option.Value, value, StringComparison.OrdinalIgnoreCase))
                ?? new BranchTargetOption($"Missing: {value}", value, isMissing: true);
            if (selected.IsMissing)
                options.Add(selected);
        }
        picker.ItemsSource = options;
        picker.SelectedItem = selected;
    }

    private static string MissionLabel(MissionRow row)
    {
        var title = row.Entry.Title;
        return string.IsNullOrWhiteSpace(title) ? row.Entry.MissionId : title;
    }

    private static string UnknownBranchConditionsMessage(CampaignMissionEntry entry)
    {
        if (!entry.BranchConditionsIsEditable)
        {
            return "Branch conditions are not a JSON object of condition names and targets; "
                + "the saved value is kept. The game knows on_secondary_complete and "
                + "on_secondary_failed.";
        }
        var messages = new List<string>();
        var nonText = entry.NonTextBranchConditions();
        if (nonText.Count > 0)
        {
            messages.Add(
                $"Branch condition '{string.Join("', '", nonText)}' does not hold a text "
                + "target; choose a target, or 'No branch' to clear it.");
        }
        var unknown = entry.UnknownBranchConditionNames();
        if (unknown.Count > 0)
        {
            messages.Add(
                $"The game does not know branch condition '{string.Join("', '", unknown)}'; "
                + "it is kept in the file. The two conditions are on_secondary_complete and "
                + "on_secondary_failed.");
        }
        return string.Join(" ", messages);
    }

    private static bool ProjectUsesBranches(CampaignProject project)
    {
        foreach (var mission in project.Missions)
        {
            // "end" counts too: a chosen next mission plays differently from the
            // default next line, so it needs the capability as well.
            if (!string.IsNullOrEmpty(mission.NextMissionId))
                return true;
            if (mission.HasAnyBranchTarget())
                return true;
        }
        return false;
    }

    private void PopulateMapPickers()
    {
        var previousPackId = (MapPackPicker.SelectedItem as MapPackOption)?.Map.Id;
        var options = loadedMaps.Select(map => new MapPackOption(map)).ToList();
        // Packs that share a name need their IDs in brackets to tell them apart.
        foreach (var sameName in options
            .Where(option => !string.IsNullOrWhiteSpace(option.Map.Name))
            .GroupBy(option => option.Map.Name, StringComparer.Ordinal))
        {
            if (sameName.Count() > 1)
            {
                foreach (var option in sameName)
                    option.ShowIdInBrackets = true;
            }
        }
        MapPackPicker.ItemsSource = options;
        var chosen = options.FirstOrDefault(option => option.Map.Id == previousPackId)
            ?? options.FirstOrDefault(option => option.Map.Usable)
            ?? options.FirstOrDefault();
        MapPackPicker.SelectedItem = chosen;
        PopulateMissionPickerForSelectedPack();
    }

    private void PopulateMissionPickerForSelectedPack()
    {
        var pack = (MapPackPicker.SelectedItem as MapPackOption)?.Map;
        if (pack is null || !pack.Usable)
        {
            MapMissionPicker.ItemsSource = null;
            MapMissionPicker.SelectedItem = null;
            UpdateAddMissionButton();
            return;
        }
        var missions = pack.Missions.Select(mission => new MapMissionOption(mission)).ToList();
        MapMissionPicker.ItemsSource = missions;
        MapMissionPicker.SelectedItem = missions.FirstOrDefault();
        UpdateAddMissionButton();
    }

    private void SetBusy(bool value)
    {
        IsBusy = value;
        bool hasProject = Project is not null;
        RefreshMapsButton.IsEnabled = !value && hasProject;
        CheckButton.IsEnabled = !value && hasProject;
        ExportButton.IsEnabled = !value && hasProject;
        InstallButton.IsEnabled = !value && CheckedExport is not null;
        CancelButton.IsEnabled = value && operationCancellation is not null && !launchStarting
            && !operationCancellation.IsCancellationRequested;
        ProjectFields.IsEnabled = !value && hasProject;
        AddMissionRow.IsEnabled = !value && hasProject;
        FromMapProjectButton.IsEnabled = !value && hasProject;
        MissionList.IsEnabled = !value && hasProject;
        UpdateCardPictureButtons();
        UpdateAddMissionButton();
        UpdateMissionButtons();
        RefreshBranchPickers();
        // The cancel row only takes room while an operation runs or the note has text.
        OperationPanel.Visibility = value || CancellationNote.Text.Length > 0
            ? Visibility.Visible
            : Visibility.Collapsed;
        BusyChanged?.Invoke();
    }

    private void UpdateCardPictureButtons()
    {
        bool active = !IsBusy && Project is not null;
        ChoosePictureButton.IsEnabled = active;
        RemovePictureButton.IsEnabled = active && !string.IsNullOrEmpty(Project!.CardPicture);
    }

    private void RefreshCardPicturePreview(CampaignProject project)
    {
        var fileName = project.CardPicture;
        if (string.IsNullOrEmpty(fileName))
        {
            CardPicturePreview.Source = null;
            CardPictureName.Text = "No picture";
            CardPictureError.Text = "";
            return;
        }

        CardPictureName.Text = fileName;
        try
        {
            var bytes = project.ReadCardPictureBytes();
            CardPicturePreview.Source = DecodeCardPicture(bytes, fileName);
            CardPictureError.Text = "";
        }
        catch (Exception error)
        {
            CardPicturePreview.Source = null;
            CardPictureError.Text = error.Message.Contains(fileName, StringComparison.Ordinal)
                ? error.Message
                : $"Could not load '{fileName}': {error.Message}";
        }
    }

    private static BitmapImage DecodeCardPicture(byte[] bytes, string fileName)
    {
        int sourceWidth;
        Rotation rotation;
        using (var probeStream = new MemoryStream(bytes, writable: false))
        {
            var decoder = BitmapDecoder.Create(
                probeStream,
                BitmapCreateOptions.DelayCreation,
                BitmapCacheOption.None);
            if (decoder.Frames.Count == 0)
                throw new InvalidDataException($"'{fileName}' does not contain an image.");
            var frame = decoder.Frames[0];
            sourceWidth = frame.PixelWidth;
            rotation = CameraRotation(frame);
            if (frame.PixelWidth < 1 || frame.PixelHeight < 1
                || frame.PixelWidth > CampaignProject.MaxCardPictureSide
                || frame.PixelHeight > CampaignProject.MaxCardPictureSide)
            {
                throw new InvalidDataException(
                    $"'{fileName}' is {frame.PixelWidth}x{frame.PixelHeight}; images over "
                    + $"{CampaignProject.MaxCardPictureSide} pixels on a side are not supported.");
            }
        }

        using var decodeStream = new MemoryStream(bytes, writable: false);
        var bitmap = new BitmapImage();
        bitmap.BeginInit();
        // BitmapCacheOption.OnLoad finishes decoding before the stream closes so the file on
        // disk is never held open by the preview.
        bitmap.CacheOption = BitmapCacheOption.OnLoad;
        // Twice the frame's width keeps the preview sharp without holding a full 8192 pixel
        // image in memory. Smaller pictures are not enlarged.
        if (sourceWidth > MaxPreviewPixelWidth)
            bitmap.DecodePixelWidth = MaxPreviewPixelWidth;
        bitmap.Rotation = rotation;
        bitmap.StreamSource = decodeStream;
        bitmap.EndInit();
        bitmap.Freeze();
        return bitmap;
    }

    // A camera stores a turned photo as it was taken, with an orientation number beside it. The
    // export turns the picture upright by that number, so the preview must too.
    private static Rotation CameraRotation(BitmapFrame frame)
    {
        const string orientationQuery = "/app1/ifd/{ushort=274}";
        try
        {
            if (frame.Metadata is not BitmapMetadata metadata
                || !metadata.ContainsQuery(orientationQuery))
                return Rotation.Rotate0;
            return Convert.ToInt32(metadata.GetQuery(orientationQuery)) switch
            {
                3 => Rotation.Rotate180,
                6 => Rotation.Rotate90,
                8 => Rotation.Rotate270,
                _ => Rotation.Rotate0,
            };
        }
        catch (Exception error) when (error is NotSupportedException or ArgumentException
            or InvalidOperationException or IOException or FormatException or InvalidCastException)
        {
            // PNG and BMP files have no such number.
            return Rotation.Rotate0;
        }
    }

    private string? ShowPicturePicker()
    {
        var picker = new OpenFileDialog
        {
            Title = "Choose campaign card picture",
            Filter = "Images (*.png;*.jpg;*.jpeg;*.bmp)|*.png;*.jpg;*.jpeg;*.bmp"
        };
        return picker.ShowDialog(Window.GetWindow(this)) == true ? picker.FileName : null;
    }

    private string? ShowMapProjectFolderPicker(string title)
    {
        var picker = new OpenFolderDialog { Title = title };
        return picker.ShowDialog(Window.GetWindow(this)) == true ? picker.FolderName : null;
    }

    private string? ShowPackFilePicker(string title)
    {
        var picker = new OpenFileDialog
        {
            Title = title,
            Filter = "Map packs (*.mw3pack)|*.mw3pack"
        };
        return picker.ShowDialog(Window.GetWindow(this)) == true ? picker.FileName : null;
    }

    private bool ShowYesNoQuestion(string title, string message) => MessageBox.Show(
        Window.GetWindow(this), message, title, MessageBoxButton.YesNo, MessageBoxImage.Question)
        == MessageBoxResult.Yes;

    // A small modal list for the import's questions with more than two answers: build the map
    // or use an exported pack, and which of several missions to add. A heading and one
    // sentence sit above the list so the question is never bare.
    private int ShowChoiceQuestion(string title, string sentence, IReadOnlyList<string> options)
    {
        var window = new Window
        {
            Title = title,
            Width = 520,
            SizeToContent = SizeToContent.Height,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Owner = Window.GetWindow(this),
            ResizeMode = ResizeMode.NoResize
        };
        var heading = new TextBlock
        {
            Text = title,
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(12, 12, 12, 4)
        };
        AutomationProperties.SetName(heading, "Question");
        var explanation = new TextBlock
        {
            Text = sentence,
            TextWrapping = TextWrapping.Wrap,
            Foreground = TryFindResource("BrushMuted") as Brush ?? Brushes.Transparent,
            Margin = new Thickness(12, 0, 12, 4)
        };
        AutomationProperties.SetName(explanation, "Explanation");
        var list = new ListBox
        {
            ItemsSource = options,
            Margin = new Thickness(12, 4, 12, 4),
            // A pack can list many missions; the buttons must stay on screen.
            MaxHeight = 300
        };
        // A plain window is white; the rest of the Studio is dark.
        if (TryFindResource("BrushGround") is Brush background)
            window.Background = background;
        AutomationProperties.SetName(list, "Choices");
        list.SelectedIndex = 0;
        var ok = new Button
        {
            Content = "OK", IsDefault = true, Padding = new Thickness(18, 4, 18, 4),
            Margin = new Thickness(0, 4, 8, 12), HorizontalAlignment = HorizontalAlignment.Right
        };
        AutomationProperties.SetName(ok, "OK");
        var cancel = new Button
        {
            Content = "Cancel", IsCancel = true, Padding = new Thickness(18, 4, 18, 4),
            Margin = new Thickness(0, 4, 12, 12), HorizontalAlignment = HorizontalAlignment.Right
        };
        AutomationProperties.SetName(cancel, "Cancel");
        if (TryFindResource("StudioButton") is Style buttonStyle)
        {
            ok.Style = buttonStyle;
            cancel.Style = buttonStyle;
        }
        if (TryFindResource("StudioListBox") is Style listStyle)
            list.Style = listStyle;
        var buttons = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = HorizontalAlignment.Right,
            Children = { cancel, ok }
        };
        window.Content = new StackPanel { Children = { heading, explanation, list, buttons } };
        void Choose(bool accept)
        {
            window.DialogResult = accept;
            window.Close();
        }
        ok.Click += (_, _) => Choose(true);
        cancel.Click += (_, _) => Choose(false);
        list.MouseDoubleClick += (_, _) =>
        {
            if (list.SelectedIndex >= 0) Choose(true);
        };
        return window.ShowDialog() == true && list.SelectedIndex >= 0 ? list.SelectedIndex : -1;
    }

    private MapExports CreateDefaultMapExports(MapProject shown)
    {
        var layout = Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
        return MapExports.CreateDefault(shown, layout, LauncherPaths.DataRoot);
    }

    private void UpdateAddMissionButton()
    {
        var pack = (MapPackPicker.SelectedItem as MapPackOption)?.Map;
        bool canPickMission = !IsBusy && Project is not null && pack is { Usable: true };
        MapMissionPicker.IsEnabled = canPickMission;
        AddMissionButton.IsEnabled = canPickMission
            && MapMissionPicker.SelectedItem is MapMissionOption;
        UseChosenMapButton.IsEnabled = AddMissionButton.IsEnabled
            && MissionList.SelectedItem is MissionRow;
    }

    private void UpdateMissionButtons()
    {
        bool active = !IsBusy && Project is not null;
        int index = MissionList.SelectedIndex;
        bool hasSelection = active && index >= 0 && index < missionRows.Count;
        RemoveButton.IsEnabled = hasSelection;
        MoveUpButton.IsEnabled = hasSelection && index > 0;
        MoveDownButton.IsEnabled = hasSelection && index < missionRows.Count - 1;
        AcceptMapUpdateButton.IsEnabled = hasSelection
            && FindUpdatedMapForRow(missionRows[index]) is not null;
        MissionEditorPanel.IsEnabled = hasSelection;
        UpdateAddMissionButton();
    }

    private CampaignMap? FindUpdatedMapForRow(MissionRow row)
    {
        if (string.IsNullOrWhiteSpace(row.Entry.PackId)) return null;
        var map = loadedMaps.FirstOrDefault(
            candidate => candidate.Usable
                && string.Equals(candidate.Id, row.Entry.PackId, StringComparison.Ordinal));
        if (map is null) return null;
        bool versionDiffers = !string.Equals(
            row.Entry.PackVersion, map.Version, StringComparison.Ordinal);
        bool fingerprintDiffers = !string.Equals(
            row.Entry.PackFingerprint, map.Fingerprint, StringComparison.Ordinal);
        return versionDiffers || fingerprintDiffers ? map : null;
    }

    private void ClearCheckedExport()
    {
        CheckedExport = null;
        if (InstallButton is not null) InstallButton.IsEnabled = false;
    }

    private void ClearFeedback()
    {
        foreach (var row in missionRows) row.Problem = "";
        if (Details is not null) Details.Text = "";
        SetTechnicalDetails("");
    }

    private void MarkProjectEdited()
    {
        HasUnsavedChanges = true;
        ClearCheckedExport();
    }

    private void CampaignFieldEdited(object sender, TextChangedEventArgs e)
    {
        if (loadingProjectEditors || Project is null || IsBusy) return;
        if (ReferenceEquals(sender, TitleEditor)) Project.Title = TitleEditor.Text;
        else if (ReferenceEquals(sender, IdEditor)) Project.Id = IdEditor.Text;
        else if (ReferenceEquals(sender, VersionEditor)) Project.Version = VersionEditor.Text;
        else if (ReferenceEquals(sender, AuthorEditor)) Project.Author = AuthorEditor.Text;
        else if (ReferenceEquals(sender, DescriptionEditor))
            Project.Description = DescriptionEditor.Text;
        MarkProjectEdited();
    }

    private void ChooseCardPicture(object sender, RoutedEventArgs e)
    {
        if (IsBusy || Project is null) return;
        var chosen = PickPictureFile();
        if (string.IsNullOrWhiteSpace(chosen)) return;
        try
        {
            // Decoded first, so a broken file never takes the place of a good picture.
            Project.SetCardPicture(
                chosen, bytes => DecodeCardPicture(bytes, Path.GetFileName(chosen)));
            MarkProjectEdited();
            RefreshCardPicturePreview(Project);
            UpdateCardPictureButtons();
            Status.Text = string.IsNullOrEmpty(CardPictureError.Text)
                ? $"Card picture set to {Project.CardPicture}."
                : CardPictureError.Text;
        }
        catch (Exception error)
        {
            ShowError(error);
        }
    }

    private void RemoveCardPicture(object sender, RoutedEventArgs e)
    {
        if (IsBusy || Project is null || string.IsNullOrEmpty(Project.CardPicture)) return;
        Project.ClearCardPicture();
        MarkProjectEdited();
        RefreshCardPicturePreview(Project);
        UpdateCardPictureButtons();
        Status.Text = "Card picture removed.";
    }

    private void MissionSelectionChanged(object sender, SelectionChangedEventArgs e) =>
        LoadMissionEditors(MissionList.SelectedItem as MissionRow);

    private void MissionFieldEdited(object sender, TextChangedEventArgs e)
    {
        if (loadingMissionEditors || Project is null || IsBusy
            || MissionList.SelectedItem is not MissionRow row) return;

        if (ReferenceEquals(sender, MissionTitleEditor))
        {
            row.Entry.Title = MissionTitleEditor.Text;
            row.NotifyDisplayChanged();
            // The branch lists show later missions as "position: title".
            RefreshBranchPickers();
        }
        else if (ReferenceEquals(sender, BriefingEditor))
        {
            row.Entry.BriefingText = BriefingEditor.Text;
        }
        MarkProjectEdited();
    }

    private void NextMissionTargetChanged(object sender, SelectionChangedEventArgs e)
    {
        if (loadingMissionEditors || Project is null || IsBusy) return;
        if (MissionList.SelectedItem is not MissionRow row) return;
        if (NextMissionPicker.SelectedItem is not BranchTargetOption option || option.IsMissing)
            return;
        // A "Missing: <id>" entry keeps the stored target until the user changes it.
        if (option.Value == (row.Entry.NextMissionId ?? null)) return;
        row.Entry.NextMissionId = option.Value;
        MarkProjectEdited();
        RefreshBranchPickers();
    }

    private void BranchTargetChanged(object sender, SelectionChangedEventArgs e)
    {
        if (loadingMissionEditors || Project is null || IsBusy) return;
        if (MissionList.SelectedItem is not MissionRow row) return;
        // A branch_conditions value that is not a JSON object is never overwritten, so a
        // selection on it changes nothing and must not mark the project edited.
        if (!row.Entry.BranchConditionsIsEditable) return;

        string condition;
        if (ReferenceEquals(sender, SecondaryCompletePicker))
        {
            condition = CampaignMissionEntry.SecondaryCompleteCondition;
        }
        else if (ReferenceEquals(sender, SecondaryFailedPicker))
        {
            condition = CampaignMissionEntry.SecondaryFailedCondition;
        }
        else
        {
            return;
        }
        if (sender is not ComboBox picker
            || picker.SelectedItem is not BranchTargetOption option
            || option.IsMissing)
        {
            return;
        }
        // The display target keeps a non-text stored value visible as an invalid entry,
        // so choosing "No branch" clears it instead of being a no-op.
        string? stored = row.Entry.GetBranchConditionDisplayTarget(condition);
        if (option.Value == (string.IsNullOrEmpty(stored) ? null : stored)) return;
        row.Entry.SetBranchConditionTarget(condition, option.Value);
        MarkProjectEdited();
        RefreshBranchPickers();
    }

    private void SalvageEdited(object sender, TextChangedEventArgs e)
    {
        if (loadingMissionEditors || Project is null || IsBusy
            || MissionList.SelectedItem is not MissionRow row) return;

        MarkProjectEdited();
        if (TryParseOptionalJson(SalvageEditor.Text, "Salvage", out var parsed, out var error))
        {
            row.InvalidSalvageText = null;
            row.SalvageError = null;
            SalvageError.Text = "";
            row.Entry.SalvageConfig = parsed;
        }
        else
        {
            row.InvalidSalvageText = SalvageEditor.Text;
            row.SalvageError = error;
            SalvageError.Text = error!;
        }
        OpenSavedOnlyExpanderOnError(row);
    }

    private void PilotRosterEdited(object sender, TextChangedEventArgs e)
    {
        if (loadingMissionEditors || Project is null || IsBusy
            || MissionList.SelectedItem is not MissionRow row) return;

        MarkProjectEdited();
        if (TryParseOptionalJson(
            PilotRosterEditor.Text, "Pilot roster", out var parsed, out var error))
        {
            row.InvalidPilotRosterText = null;
            row.PilotRosterError = null;
            PilotRosterError.Text = "";
            row.Entry.PilotRoster = parsed;
        }
        else
        {
            row.InvalidPilotRosterText = PilotRosterEditor.Text;
            row.PilotRosterError = error;
            PilotRosterError.Text = error!;
        }
        OpenSavedOnlyExpanderOnError(row);
    }

    private void MapPackSelectionChanged(object sender, SelectionChangedEventArgs e) =>
        PopulateMissionPickerForSelectedPack();

    private void MapMissionSelectionChanged(object sender, SelectionChangedEventArgs e) =>
        UpdateAddMissionButton();

    private void AddSelectedMission(object sender, RoutedEventArgs e)
    {
        if (IsBusy || Project is null) return;
        if (MapPackPicker.SelectedItem is not MapPackOption packOption || !packOption.Map.Usable)
            return;
        if (MapMissionPicker.SelectedItem is not MapMissionOption missionOption) return;

        var entry = Project.AddMission(missionOption.Mission);
        var row = new MissionRow(entry, missionRows.Count);
        missionRows.Add(row);
        ClearMissionProblems();
        MissionList.SelectedItem = row;
        MissionList.ScrollIntoView(row);
        MarkProjectEdited();
        UpdateMissionButtons();
        RefreshBranchPickers();
        Status.Text = $"Added mission {entry.MissionId}: {entry.World} {entry.MissionNumber}.";
    }

    private async void AddFromMapProject(object sender, RoutedEventArgs e) =>
        await AddFromMapProjectAsync();

    /// <summary>
    /// Runs "From map project…": check a map project, build or take its pack, install it into
    /// the pack library without starting the game, refresh the installed maps and add a mission
    /// of the installed pack. CampaignMapImport holds the steps; this only wires the dialogs,
    /// the tools and the section's own controls to it.
    /// </summary>
    internal async Task AddFromMapProjectAsync()
    {
        if (IsBusy || Project is null) return;
        var current = Project;
        bool StillCurrent() => !IsClosed && ReferenceEquals(Project, current);

        try { RequireSavedProject(current, "adding a mission from a map project"); }
        catch (Exception error) { ShowError(error); return; }

        using var cancellation = BeginOperation();
        try
        {
            var layout = Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var resolveInputs = ResolveLauncherInputs
                ?? (() => LauncherSettingsSnapshot.Resolve(layout, LauncherPaths.DataRoot));
            var installProgress = new InstallProgress(
                value => { if (StillCurrent()) ShowInstallProgress(value); });
            // A queued progress report must not overwrite the final status, so it is dropped
            // once this operation is no longer the running one.
            var buildProgress = new Progress<string>(
                text =>
                {
                    if (StillCurrent() && ReferenceEquals(operationCancellation, cancellation))
                        Status.Text = text;
                });
            // The installer logs from a background thread.
            void Log(string message) => OnUi(() =>
            {
                if (StillCurrent()) Details.AppendText(message + "\n");
            });

            async Task<InstallAndTestResult> InstallOnlyAsync(ExportRun run,
                IProgress<PackInstallProgress>? progress, Action<string>? log, CancellationToken token)
            {
                // The same installer the campaign's Install and play uses, minus the launch.
                var service = new InstallAndTest(layout, LauncherPaths.DataRoot,
                    new BridgeClient(layout),
                    loadInputs: resolveInputs,
                    createInstaller: (data, library) => new WindowPackInstaller(
                        new PackManager(data, packLibraryRoot: library),
                        () => { if (StillCurrent()) ShowPhase("Installing"); }));
                return await service.InstallOnlyAsync(run, progress, log, token);
            }

            var import = new CampaignMapImport(layout, LauncherPaths.DataRoot, resolveInputs)
            {
                PickMapProjectFolder = PickMapProjectFolder,
                PickExportedPack = PickExportedPackFile,
                AskChoice = AskChoiceQuestion,
                AskYesNo = AskYesNoQuestion,
                CreateExports = CreateMapExports,
                ResolveInputsAndLibrary = () => CampaignExports.ResolveInputsAndLibrary(
                    resolveInputs, LauncherPaths.DataRoot),
                ListMaps = (inputs, modsRoot, token) => CreateBridge(layout).ListMapsAsync(
                    inputs.RuntimeExecutable, inputs.StockRoot, modsRoot, token),
                InstallOnly = InstallOnlyPack
                    ?? ((run, progress, log, token) => InstallOnlyAsync(run, progress, log, token)),
            };
            ShowPhase("Preparing");
            var result = await import.RunAsync(current, StillCurrent,
                new CampaignMapImportUi(
                    phase =>
                    {
                        if (!StillCurrent()) return;
                        Status.Text = phase;
                        // Once the flow moves past the install, the install transaction is over,
                        // so its cancel note and flags must not outlive it.
                        if (!phase.StartsWith("Installing", StringComparison.Ordinal))
                            ClearInstallPhase();
                    },
                    buildProgress, installProgress, Log),
                cancellation.Token);

            if (!StillCurrent()) return;
            if (result.RefreshedMaps is { } maps) ApplyMapLibrary(maps);
            foreach (var line in result.DetailLines)
                Details.AppendText(line + "\n");
            SetTechnicalDetails(string.Join("\n", result.TechnicalLines));
            Status.Text = result.Status;
            if (result.AddedMission is { } entry)
            {
                var row = new MissionRow(entry, missionRows.Count);
                missionRows.Add(row);
                ClearMissionProblems();
                MissionList.SelectedItem = row;
                MissionList.ScrollIntoView(row);
                MarkProjectEdited();
                UpdateMissionButtons();
                RefreshBranchPickers();
            }
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            if (!StillCurrent()) return;
            Status.Text = "Adding a mission from a map project was cancelled.";
        }
        catch (Exception error)
        {
            if (!StillCurrent()) return;
            ShowError(error);
        }
        finally
        {
            if (ReferenceEquals(operationCancellation, cancellation)) EndOperation();
        }
    }

    private void RemoveSelectedMission(object sender, RoutedEventArgs e)
    {
        if (IsBusy || Project is null) return;
        int index = MissionList.SelectedIndex;
        if (index < 0 || index >= missionRows.Count) return;

        Project.RemoveMission(index);
        missionRows.RemoveAt(index);
        ReindexMissionRows();
        ClearMissionProblems();
        MarkProjectEdited();
        if (missionRows.Count > 0)
            MissionList.SelectedIndex = Math.Min(index, missionRows.Count - 1);
        else
            LoadMissionEditors(null);
        RefreshBranchPickers();
        Status.Text = "Mission removed.";
    }

    private void MoveSelectedMissionUp(object sender, RoutedEventArgs e) => MoveSelectedMission(-1);

    private void MoveSelectedMissionDown(object sender, RoutedEventArgs e) =>
        MoveSelectedMission(1);

    private void MoveSelectedMission(int offset)
    {
        if (IsBusy || Project is null) return;
        int from = MissionList.SelectedIndex;
        int to = from + offset;
        if (from < 0 || to < 0 || to >= missionRows.Count) return;

        Project.MoveMission(from, to);
        var moved = missionRows[from];
        missionRows.RemoveAt(from);
        missionRows.Insert(to, moved);
        ReindexMissionRows();
        ClearMissionProblems();
        MissionList.SelectedItem = moved;
        MissionList.ScrollIntoView(moved);
        MarkProjectEdited();
        UpdateMissionButtons();
        RefreshBranchPickers();
        Status.Text = offset < 0 ? "Mission moved up." : "Mission moved down.";
    }

    private void AcceptSelectedMapUpdate(object sender, RoutedEventArgs e)
    {
        if (IsBusy || Project is null) return;
        if (MissionList.SelectedItem is not MissionRow row) return;
        var map = FindUpdatedMapForRow(row);
        if (map is null) return;

        int updated = Project.AcceptMapUpdate(map);
        if (updated == 0) return;
        ClearMissionProblems();
        MarkProjectEdited();
        UpdateMissionButtons();
        Status.Text = $"Accepted update for map pack '{map.Id}' ({updated} mission(s) updated).";
    }

    // Repairs a mission whose map was removed, or one from the browser tool that never recorded
    // its map mission, without losing the mission's own text.
    private void UseChosenMap(object sender, RoutedEventArgs e)
    {
        if (IsBusy || Project is null) return;
        if (MissionList.SelectedItem is not MissionRow row) return;
        if (MapMissionPicker.SelectedItem is not MapMissionOption chosen) return;

        Project.SetMissionMap(row.Index, chosen.Mission);
        row.NotifyDisplayChanged();
        ClearMissionProblems();
        MarkProjectEdited();
        UpdateMissionButtons();
        Status.Text = $"Mission {row.Position} now uses {row.SourceSummary}.";
    }

    private async void RefreshMaps(object sender, RoutedEventArgs e) => await RefreshMapsAsync();

    private async void CheckProject(object sender, RoutedEventArgs e) => await CheckCurrentAsync();

    private async void ExportProject(object sender, RoutedEventArgs e) =>
        await ExportCurrentAsync();

    private async void InstallProject(object sender, RoutedEventArgs e) =>
        await InstallCurrentAsync();

    private void CancelOperation(object sender, RoutedEventArgs e)
    {
        if (!IsBusy || launchStarting || operationCancellation is null) return;
        operationCancellation.Cancel();
        CancelButton.IsEnabled = false;
        // Only an operation that would have started the game says the game will not start.
        CancellationNote.Text = installationInProgress
            ? "Cancellation requested. Waiting for installation to finish"
                + (launchWillFollow ? "; the game will not start." : ".")
            : "Cancellation requested. Waiting for the current operation to stop.";
    }

    // The install transaction of "From map project…" is over once the flow moves on; its
    // phase flags and cancel note must not stay behind for the refresh step.
    private void ClearInstallPhase()
    {
        installationInProgress = false;
        CancellationNote.Text = "";
        OperationProgress.IsIndeterminate = true;
    }

    private CancellationTokenSource BeginOperation()
    {
        CancelBackgroundMapLoad();
        operationCancellation = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
        installationInProgress = false;
        launchStarting = false;
        launchWillFollow = false;
        CancellationNote.Text = "";
        OperationProgress.Visibility = Visibility.Visible;
        OperationProgress.IsIndeterminate = true;
        ClearFeedback();
        SetBusy(true);
        return operationCancellation;
    }

    private void EndOperation()
    {
        operationCancellation = null;
        installationInProgress = false;
        launchStarting = false;
        launchWillFollow = false;
        OperationProgress.Visibility = Visibility.Collapsed;
        CancellationNote.Text = "";
        SetBusy(false);
    }

    private void OnUi(Action action)
    {
        if (IsClosed || Dispatcher.HasShutdownStarted || Dispatcher.HasShutdownFinished) return;
        try
        {
            Dispatcher.Invoke(() => { if (!IsClosed) action(); });
        }
        catch (TaskCanceledException) { }
        catch (InvalidOperationException) when (IsClosed || Dispatcher.HasShutdownStarted) { }
    }

    private void ShowInstallProgress(PackInstallProgress progress) => OnUi(() =>
    {
        if (launchStarting) return;
        Status.Text = "Installing: " + progress.Stage;
        OperationProgress.IsIndeterminate = progress.TotalBytes <= 0;
        OperationProgress.Value = progress.Percent;
    });

    private void RequireSavedProject(CampaignProject current, string action)
    {
        if (FindFirstMissionFieldError() is { } invalid)
            throw new InvalidOperationException(invalid.Message);
        if (HasUnsavedChanges || current.IsDirty)
            throw new InvalidOperationException($"Save the campaign project before {action}.");
        current.RequireUnchangedOnDisk();
    }

    private (MissionRow Row, string Message)? FindFirstMissionFieldError()
    {
        foreach (var row in missionRows)
        {
            if (!string.IsNullOrEmpty(row.SalvageError))
                return (row, row.SalvageError);
            if (!string.IsNullOrEmpty(row.PilotRosterError))
                return (row, row.PilotRosterError);
        }
        return null;
    }

    private void ApplyProblems(IReadOnlyList<CampaignProblem> problems)
    {
        ClearMissionProblems();
        var byMission = new Dictionary<int, List<string>>();
        var general = new List<string>();
        foreach (var problem in problems)
        {
            if (problem.Mission is int index && index >= 0 && index < missionRows.Count)
            {
                if (!byMission.TryGetValue(index, out var list))
                {
                    list = new List<string>();
                    byMission[index] = list;
                }
                list.Add(problem.Message);
            }
            else
            {
                general.Add(problem.Message);
            }
        }

        foreach (var (index, messages) in byMission)
            missionRows[index].Problem = string.Join("\n", messages);

        if (problems.Count == 0)
        {
            Status.Text = "Campaign check passed. No problems found.";
            Details.Text = "No problems found.";
            return;
        }

        Status.Text = $"Campaign check found {problems.Count} problem(s).";
        Details.Text = general.Count > 0
            ? string.Join("\n", general)
            : "See the mission list for mission problems.";
    }

    private void ClearMissionProblems()
    {
        foreach (var row in missionRows) row.Problem = "";
    }

    private void ReindexMissionRows()
    {
        for (int index = 0; index < missionRows.Count; index++)
            missionRows[index].Index = index;
    }

    private static string FormatOptionalJson(JsonNode? node) =>
        node is null ? "" : node.ToJsonString(PrettyJson);

    private static bool TryParseOptionalJson(
        string text, string fieldName, out JsonNode? parsed, out string? error)
    {
        if (string.IsNullOrWhiteSpace(text))
        {
            parsed = null;
            error = null;
            return true;
        }
        try
        {
            var node = JsonNode.Parse(text);
            MaterializeJsonNode(node);
            parsed = node;
            error = null;
            return true;
        }
        catch (Exception parseError) when (parseError is JsonException or ArgumentException)
        {
            parsed = null;
            error = $"{fieldName} must be valid JSON: {parseError.Message}";
            return false;
        }
    }

    private static void MaterializeJsonNode(JsonNode? node)
    {
        if (node is JsonObject obj)
        {
            foreach (var (_, child) in obj)
                MaterializeJsonNode(child);
        }
        else if (node is JsonArray array)
        {
            foreach (var child in array)
                MaterializeJsonNode(child);
        }
    }

    private sealed class InstallProgress(Action<PackInstallProgress> report)
        : IProgress<PackInstallProgress>
    {
        public void Report(PackInstallProgress value) => report(value);
    }

    internal sealed class MapPackOption(CampaignMap map)
    {
        public CampaignMap Map { get; } = map;

        // Set when another listed pack has the same name, so the ID goes into brackets.
        internal bool ShowIdInBrackets { get; set; }

        public string DisplayText
        {
            get
            {
                var name = string.IsNullOrWhiteSpace(Map.Name) ? Map.Id : Map.Name;
                if (ShowIdInBrackets && !string.IsNullOrWhiteSpace(Map.Name))
                    name = $"{name} ({Map.Id})";
                if (!Map.Usable)
                {
                    var problem = string.IsNullOrWhiteSpace(Map.Problem)
                        ? "cannot be used"
                        : Map.Problem;
                    return $"{name} — unusable: {problem}";
                }
                return string.IsNullOrWhiteSpace(Map.Version)
                    ? name
                    : $"{name} v{Map.Version}";
            }
        }

        public override string ToString() => DisplayText;
    }

    internal sealed class MapMissionOption(CampaignMapMission mission)
    {
        public CampaignMapMission Mission { get; } = mission;
        public string DisplayText => CampaignProject.PlainMissionListText(Mission);
        public override string ToString() => DisplayText;
    }

    /// <summary>One entry of a branch target list: its display text and stored value.</summary>
    internal sealed class BranchTargetOption
    {
        public BranchTargetOption(string display, string? value, bool isMissing = false)
        {
            Display = display;
            Value = value;
            IsMissing = isMissing;
        }

        public string Display { get; }

        // null = the default ("Next in the list" / "No branch"), "end" = end of campaign,
        // anything else = a mission ID.
        public string? Value { get; }

        /// <summary>True for the "Missing: <id>" entry that keeps a removed target visible.</summary>
        public bool IsMissing { get; }
        public override string ToString() => Display;
    }

    internal sealed class MissionRow(CampaignMissionEntry entry, int index)
        : INotifyPropertyChanged
    {
        private int index = index;
        private string problem = "";

        public CampaignMissionEntry Entry { get; } = entry;

        public int Index
        {
            get => index;
            set
            {
                if (index == value) return;
                index = value;
                Notify(nameof(Index));
                Notify(nameof(Position));
                Notify(nameof(Heading));
            }
        }

        public int Position => index + 1;
        public string Title => Entry.Title;

        public string Heading
        {
            get
            {
                var label = string.IsNullOrWhiteSpace(Entry.Title)
                    ? (string.IsNullOrWhiteSpace(Entry.MissionId)
                        ? "(Untitled mission)"
                        : Entry.MissionId)
                    : Entry.Title;
                return $"{Position}. {label}";
            }
        }

        public string SourceSummary
        {
            get
            {
                bool hasTriple = !string.IsNullOrWhiteSpace(Entry.PackId)
                    && !string.IsNullOrWhiteSpace(Entry.World)
                    && Entry.MissionNumber is not null;
                if (hasTriple)
                {
                    return string.Equals(Entry.World, Entry.PackId, StringComparison.Ordinal)
                        ? $"{Entry.PackId}, mission {Entry.MissionNumber}"
                        : $"{Entry.PackId}, {Entry.World} mission {Entry.MissionNumber}";
                }
                if (!string.IsNullOrWhiteSpace(Entry.PackId))
                    return $"{Entry.PackId}, (choose map mission)";
                return "(choose map mission)";
            }
        }

        public string Problem
        {
            get => problem;
            set
            {
                if (problem == value) return;
                problem = value;
                Notify(nameof(Problem));
            }
        }

        internal string? InvalidSalvageText { get; set; }
        internal string? SalvageError { get; set; }
        internal string? InvalidPilotRosterText { get; set; }
        internal string? PilotRosterError { get; set; }

        public void NotifyDisplayChanged()
        {
            Notify(nameof(Title));
            Notify(nameof(Heading));
            Notify(nameof(SourceSummary));
        }

        public event PropertyChangedEventHandler? PropertyChanged;

        private void Notify(string name) =>
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
    }
}
