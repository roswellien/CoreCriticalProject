using System.ComponentModel;
using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Viewer;
using Microsoft.Win32;
using MW3RemasterLauncher.Core;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// Edits, converts, exports and installs one mech project. The window asks before replacing or
/// closing a changed project; the section tracks pending edits until saving succeeds.
/// </summary>
public partial class MechSection : UserControl
{
    // Per-machine settings (the Blender path), stored outside any project folder.
    private ModStudioSettings studioSettings = new();
    private readonly List<ObjectRow>[] objects = [[], []];
    private readonly CancellationTokenSource lifetime = new();
    private ConversionRuns? conversions;
    private DonorImportSummary? donorSummary;
    private CancellationTokenSource? operationCancellation;
    private bool installationInProgress;
    private bool launchStarting;
    private bool loadingEditors;
    private ConversionErrorTarget? errorTarget;
    private string? errorDetails;

    public MechSection()
    {
        InitializeComponent();
        ImportDonorButton.Visibility = DonorImportFeature.Enabled ? Visibility.Visible : Visibility.Collapsed;
        AskDonorImport = () =>
        {
            var dialog = new DonorImportWindow(studioSettings) { Owner = OwnerWindow };
            return dialog.ShowDialog() == true ? dialog.Options : null;
        };
        ShowDonorFit = window =>
        {
            window.Owner = OwnerWindow;
            window.ShowDialog();
        };
        SceneView.ItemPicked += item => ObjectList.SelectedItem = item;
        SceneView.RenderingFailed += ShowError;
    }

    internal event Action? BusyChanged;

    /// <summary>Raised once a project has replaced the previous one.</summary>
    internal event Action<MechProject>? ProjectOpened;

    internal MechProject? Project { get; private set; }
    internal DonorImportSummary? DonorSummary => donorSummary;
    internal ModStudioSettings StudioSettings
    {
        get => studioSettings;
        set => studioSettings = value ?? throw new ArgumentNullException(nameof(value));
    }
    internal Func<DonorImportOptions?> AskDonorImport { get; set; }
    internal Action<DonorFitWindow> ShowDonorFit { get; set; }
    internal bool HasUnsavedChanges { get; set; }
    internal bool IsBusy { get; private set; }
    internal bool IsClosed { get; private set; }
    internal ExportRun? CheckedExport { get; private set; }

    // The tools behind the buttons. Checks replace them with fakes.
    internal ModStudioLayout? Layout { get; set; }
    internal Func<ModStudioLayout, BridgeClient> CreateBridge { get; set; } =
        tools => new BridgeClient(tools);
    internal Func<LauncherInputs>? ResolveLauncherInputs { get; set; }
    internal Func<ExportRun, IProgress<PackInstallProgress>, Action<string>, CancellationToken,
        Task<InstallAndTestResult>>? InstallPack { get; set; }

    // Owns this section's dialogs, and holds the size saved with the project.
    private Window OwnerWindow => Window.GetWindow(this);

    internal IReadOnlyList<ObjectRow> Rows(int lod) => objects[lod];

    internal void StartViewer() => SceneView.Start();

    /// <summary>Releases the viewer. The window calls this once it is certain to close.</summary>
    internal void Shutdown()
    {
        if (IsClosed) return;
        IsClosed = true;
        lifetime.Cancel();
        SceneView.Dispose();
        lifetime.Dispose();
    }

    internal async Task UseProjectAsync(MechProject opened)
    {
        // Read everything that can reject a damaged project before touching the current one,
        // so a failed open leaves the current project, selection and edits as they are.
        string?[] sourcePaths = [SourcePathOf(opened, 0), SourcePathOf(opened, 1)];
        var bones = ReadBones(opened);
        DonorImportLoaded? existingDonor = opened.IsPending && DonorImportFeature.Enabled
            ? DonorImportFlow.LoadExisting(opened)
            : null;
        var openedConversions = Layout is null || opened.IsPending ? null
            : new ConversionRuns(opened, CreateBridge(Layout), studioSettings);

        ClearCheckedExport();
        conversions = openedConversions;
        donorSummary = null;
        Project = opened;
        HasUnsavedChanges = false;
        ClearFeedback();
        LoadEditors(bones);
        objects[0].Clear();
        objects[1].Clear();
        ProjectOpened?.Invoke(opened);
        RestoreView();
        if (opened.IsPending)
        {
            if (existingDonor is not null)
            {
                ApplyDonorPreview(existingDonor);
                SetBusy(false);
                Status.Text = $"Donor import {existingDonor.Summary.RunId} loaded. {existingDonor.Summary.RoutingHint}";
                return;
            }
            RefreshLod();
            SetBusy(false);
            Status.Text = DonorImportFeature.Enabled
                ? "Pending project opened. Use Import donor… to import a local model file."
                : "Pending project opened. Save your settings; donor import and fitting are unavailable in this build.";
            return;
        }
        RefreshLod();
        SetBusy(false);
        Status.Text = "Project opened. Import a GLB or Blender source for each LOD.";
        if (Layout is null) return;
        for (int lod = 0; lod < 2; lod++)
        {
            var path = sourcePaths[lod];
            if (File.Exists(path)) await InspectSourceAsync(path, lod, changeSource: false);
            if (IsClosed || !ReferenceEquals(Project, opened)) return;
        }
    }

    private static string? SourceOf(MechProject project, int lod)
    {
        if (project.IsPending) return null;
        var source = project.Lod(lod)["source"];
        if (source is null) return null;
        if (source is JsonValue value && value.TryGetValue<string>(out var path)) return path;
        throw new InvalidDataException($"project.json lods[{lod}].source must be a file path.");
    }

    private static string? SourcePathOf(MechProject project, int lod)
    {
        var source = SourceOf(project, lod);
        return string.IsNullOrWhiteSpace(source) ? null : Path.GetFullPath(source, project.Folder);
    }

    private void ClearCheckedExport()
    {
        CheckedExport = null;
        if (InstallButton is not null) InstallButton.IsEnabled = false;
    }

    /// <summary>Makes a pack that passed its checks available to Install and test.</summary>
    internal void AcceptCheckedExport(ExportRun export)
    {
        if (Project?.IsPending == true)
        {
            ClearCheckedExport();
            Status.Text = "Confirm a donor fit before exporting or installing this project.";
            return;
        }
        CheckedExport = export;
        SetBusy(IsBusy);
    }

    internal bool SaveProject()
    {
        if (Project is null) return true;
        if (IsBusy) return false;
        try
        {
            if (Project.IsPending) Project.SetModel(ModelEditor.Text);
            else ConversionEditorValues.Parse(ModelEditor.Text, MotionDonorEditor.Text,
                TargetHeightEditor.Text, DonorHeightEditor.Text).Apply(Project);
            // There is no view to save until the project has been framed or the user has
            // moved the camera, so an empty project still gets its first fit later.
            if (SceneView.CurrentView is { } view)
            {
                SetViewPreference(Project, "camera", new JsonObject
                {
                    ["position"] = Array(view.Position),
                    ["look"] = Array(view.Look),
                    ["up"] = Array(view.Up)
                });
            }
            SetViewPreference(Project, "layout", new JsonObject
            {
                ["width"] = OwnerWindow.ActualWidth,
                ["height"] = OwnerWindow.ActualHeight,
                ["objects_width"] = ObjectsColumn.ActualWidth,
                ["lod"] = LodTabs.SelectedIndex
            });
            Project.Save();
            HasUnsavedChanges = false;
            Status.Text = "Project saved.";
            return true;
        }
        catch (Exception error) { ShowError(error); return false; }
    }

    private static JsonArray Array(double[] vector) => new(vector[0], vector[1], vector[2]);

    // studio.json saves through the byte-preserving writer, which refuses to change a value
    // between object, array and scalar. A damaged view entry (the
    // project opened with the default view instead) is left as it is, so it cannot block
    // saving project.json or converting.
    private static void SetViewPreference(MechProject current, string key, JsonObject value)
    {
        bool existed = current.Studio.TryGetPropertyValue(key, out var existing);
        if (existed && !JsonFieldWriter.CanReplace(existing, value)) return;

        // The writer deletes fields missing from the new object, so start from a copy of the
        // saved one: it may hold fields that only a newer version understands.
        var updated = existing is JsonObject saved ? saved.DeepClone().AsObject() : new JsonObject();
        foreach (var (name, setting) in value) updated[name] = setting?.DeepClone();
        current.Studio[key] = updated;
    }

    private void RestoreView()
    {
        if (Project is null) return;
        // Bad app-only preferences must not prevent opening the portable converter
        // project: parsing validates before use and falls back to the default view.
        var settings = StudioViewSettings.Parse(Project.Studio);
        // First, so resizing or changing LOD below cannot act on the previous project's scene.
        SceneView.BeginProject(settings.Camera);
        if (settings.Width is double width) OwnerWindow.Width = Math.Clamp(width, 800, 4000);
        if (settings.Height is double height) OwnerWindow.Height = Math.Clamp(height, 500, 2400);
        if (settings.ObjectsWidth is double objectsWidth)
            ObjectsColumn.Width = new GridLength(Math.Clamp(objectsWidth, 160, 800));
        LodTabs.SelectedIndex = Math.Clamp(settings.Lod, 0, 1);
    }

    internal void SetBlender()
    {
        if (IsBusy) return;
        // The Blender path is a per-machine setting, so this works without an open
        // project and is saved immediately, never into the project's studio.json.
        var picker = new OpenFileDialog
        {
            Title = "Select Blender executable",
            Filter = "Blender|*.exe"
        };
        if (picker.ShowDialog(OwnerWindow) != true) return;
        try
        {
            studioSettings.Blender = picker.FileName;
            studioSettings.Save();
            Status.Text = "Blender saved for this computer.";
        }
        catch (Exception error) { ShowError(error); }
    }

    private async void ImportDonor(object sender, RoutedEventArgs e) =>
        await PromptAndImportDonorAsync();

    internal async Task PromptAndImportDonorAsync()
    {
        if (!DonorImportFeature.Enabled || Project is not { IsPending: true } || IsBusy) return;
        var options = AskDonorImport();
        if (options is null) return;
        await ImportDonorAsync(options);
    }

    internal async Task ImportDonorAsync(DonorImportOptions options)
    {
        if (!DonorImportFeature.Enabled)
        {
            Status.Text = "Donor import is disabled in this Studio process.";
            return;
        }
        if (Project is not { IsPending: true } || IsBusy) return;
        var current = Project;
        bool StillCurrent() => !IsClosed && ReferenceEquals(Project, current);

        if (DonorImportFlow.RequiresBlender(options.SourcePath, options.UvGeneration)
            && (string.IsNullOrWhiteSpace(studioSettings.Blender) || !File.Exists(studioSettings.Blender)))
        {
            Status.Text = DonorImportFlow.SetBlenderMessage;
            Details.Text = DonorImportFlow.SetBlenderMessage;
            return;
        }

        using var cancellation = BeginOperation();
        Status.Text = $"Importing donor model {Path.GetFileName(options.SourcePath)}…";
        try
        {
            Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var client = CreateBridge(Layout);
            // Await directly so Project.Fit updates and Save() execute on the UI thread;
            // only pure candidate file validation runs off-thread inside ImportAsync.
            var loaded = await DonorImportFlow.ImportAsync(
                current, client, studioSettings, options, cancellation.Token);
            if (!StillCurrent()) return;
            ApplyDonorPreview(loaded);
            Status.Text = $"Imported {loaded.Summary.RunId}: {loaded.Summary.TriangleCount:N0} triangles. {loaded.Summary.RoutingHint}";
        }
        catch (TimeoutException)
        {
            if (!StillCurrent()) return;
            Status.Text = "Donor import exceeded its deadline. Previous runs remain intact.";
        }
        catch (OperationCanceledException)
        {
            if (!StillCurrent()) return;
            Status.Text = cancellation.IsCancellationRequested
                ? "Donor import cancelled. Previous runs remain intact."
                : "Donor import exceeded its deadline. Previous runs remain intact.";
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

    private async void FitDonor(object sender, RoutedEventArgs e) => await FitDonorAsync();

    /// <summary>Opens the fitting window, then reads the project again if it was saved there.</summary>
    internal async Task FitDonorAsync()
    {
        if (!FitDonorButton.IsEnabled || Project is not { } current || !SaveProject()) return;
        try
        {
            Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var window = new DonorFitWindow(current, CreateBridge(Layout), studioSettings);
            ShowDonorFit(window);
            if (!window.ProjectChanged) return;
            await UseProjectAsync(MechProject.Open(current.Folder, Layout.InstallRoot));
            if (window.Confirmed) Status.Text = "Fit confirmed. You can convert this mech now.";
        }
        catch (Exception error) { ShowError(error); }
    }

    private void ApplyDonorPreview(DonorImportLoaded loaded)
    {
        donorSummary = loaded.Summary;
        objects[0] = loaded.PreviewParts.Select(part => new ObjectRow(
            part.Name, part.Triangles, part.Materials, part.Geometry.ToList())
        {
            Mapping = loaded.Summary.RoutingHint
        }).ToList();
        objects[1].Clear();
        LodTabs.SelectedIndex = 0;
        RefreshLod();
        SourceLabel.Text = loaded.Summary.RunRelativePath;
        Details.Text = loaded.Summary.FormatReport();
    }

    private async void ImportSource(object sender, RoutedEventArgs e)
    {
        if (Project is null || IsBusy) return;
        var picker = new OpenFileDialog
        {
            Title = $"Import LOD {LodTabs.SelectedIndex}",
            Filter = "Mesh sources|*.glb;*.blend"
        };
        if (picker.ShowDialog(OwnerWindow) != true) return;
        await InspectSourceAsync(picker.FileName, LodTabs.SelectedIndex, changeSource: true);
    }

    internal async Task InspectSourceAsync(string source, int lod, bool changeSource)
    {
        if (Project is null || IsBusy) return;
        if (RefusePendingOperation()) return;
        if (changeSource) ClearCheckedExport();
        var current = Project;
        bool StillCurrent() => !IsClosed && ReferenceEquals(Project, current);
        // Check Blender before calling the bridge so the message names Set Blender…
        // instead of the bridge's CLI wording; the bridge keeps its own message.
        if (BlendImport.RequiresBlender(source, studioSettings.Blender))
        {
            Status.Text = BlendImport.SetBlenderMessage;
            return;
        }
        using var cancellation = BeginOperation();
        Status.Text = $"Inspecting LOD {lod}…";
        // All inspection scratch lives in one owned directory below the system temp folder:
        // the project never gains a build/ folder, and a failed inspection leaves the
        // project model untouched because only the snapshot carries the absolute source.
        InspectionScratch? scratch = null;
        try
        {
            var workspace = InspectionScratch.Create();
            scratch = workspace;
            Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var client = CreateBridge(Layout);
            workspace.WriteSnapshot(current.CreateInspectionSnapshot(lod, source, changeSource));
            var viewFrame = ViewFrame.FromNormalization(current.Project["normalization"]);
            var results = await Task.Run(async () =>
            {
                await client.InspectAsync(workspace.ProjectPath, lod, workspace.GeometryPath,
                    studioSettings.Blender, cancellation.Token);
                var scene = SceneFile.Read(workspace.GeometryPath);
                return scene.Objects.GroupBy(item => item.Name).Select(group => new ObjectRow(
                    group.Key, group.Sum(item => item.Vertices.Count / 3),
                    string.Join(", ", group.Select(item => item.Material).Distinct()),
                    group.Select(item => BuildGeometry(item, viewFrame)).ToList())).ToList();
            }, cancellation.Token);
            // A result for a project that is no longer open must not appear in this one.
            if (IsClosed || !ReferenceEquals(Project, current)) return;
            objects[lod] = results;
            if (changeSource)
            {
                // Persist the import as a project-relative path with '/' separators.
                current.SetSource(lod, source);
                HasUnsavedChanges = true;
            }
            if (changeSource) ClearFeedback();
            RefreshLod();
            Status.Text = $"LOD {lod}: {results.Count} mesh objects loaded.";
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
        {
            // Only the section's own token means the user cancelled the import.
            // A stale inspection must not report into the project that replaced it.
            if (!StillCurrent()) return;
            Status.Text = ImportCancellation.Describe(true, BridgeClient.InspectTimeout);
        }
        catch (OperationCanceledException)
        {
            // The section's token was not cancelled, so the bridge's own deadline expired.
            // A stale inspection must not report into the project that replaced it.
            if (!StillCurrent()) return;
            Status.Text = ImportCancellation.Describe(false, BridgeClient.InspectTimeout);
        }
        catch (Exception error)
        {
            // A stale inspection must not report into the project that replaced it.
            if (!StillCurrent()) return;
            ShowConversionError(error);
        }
        finally
        {
            scratch?.Dispose();
            if (StillCurrent() && scratch is not null && !scratch.CleanupSucceeded)
                Status.Text += " Temporary import files could not be removed.";
            // A newer operation owns the busy state otherwise.
            if (ReferenceEquals(operationCancellation, cancellation)) EndOperation();
        }
    }

    private static MeshGeometry3D BuildGeometry(SceneObject item, ViewFrame viewFrame)
    {
        var geometry = new MeshGeometry3D
        {
            Positions = new(),
            Normals = new(),
            TextureCoordinates = new(),
            Indices = new()
        };
        foreach (var vertex in item.Vertices)
        {
            geometry.Indices.Add(geometry.Positions.Count);
            geometry.Positions.Add(viewFrame.Position(new Vector3(
                vertex.Position[0], vertex.Position[1], vertex.Position[2])));
            geometry.Normals.Add(viewFrame.Normal(new Vector3(
                vertex.Normal[0], vertex.Normal[1], vertex.Normal[2])));
            geometry.TextureCoordinates.Add(new Vector2(vertex.Uv[0], vertex.Uv[1]));
        }
        return geometry;
    }

    private bool RefusePendingOperation()
    {
        if (Project?.IsPending != true) return false;
        Status.Text = "Confirm a donor fit before converting, exporting or installing this project.";
        return true;
    }

    private void SetBusy(bool value)
    {
        IsBusy = value;
        ImportDonorButton.Visibility = DonorImportFeature.Enabled ? Visibility.Visible : Visibility.Collapsed;
        ImportDonorButton.IsEnabled = DonorImportFeature.Enabled && !value && Project is { IsPending: true };
        FitDonorButton.Visibility = ImportDonorButton.Visibility;
        FitDonorButton.IsEnabled = ImportDonorButton.IsEnabled && donorSummary is not null;
        ImportButton.IsEnabled = !value && Project is { IsPending: false };
        LodTabs.IsEnabled = !value;
        ProjectFields.IsEnabled = !value && Project is not null;
        ConvertButton.IsEnabled = !value && Project is { IsPending: false };
        ExportButton.IsEnabled = !value && Project is { IsPending: false } && conversions?.NewestSuccessful is not null;
        InstallButton.IsEnabled = !value && Project is not { IsPending: true } && CheckedExport is not null;
        CancelButton.IsEnabled = value && operationCancellation is not null && !launchStarting
            && !operationCancellation.IsCancellationRequested;
        BoneEditor.IsEnabled = !value && Project is { IsPending: false };
        MotionDonorEditor.IsEnabled = !value && Project is { IsPending: false };
        TargetHeightEditor.IsEnabled = !value && Project is { IsPending: false };
        DonorHeightEditor.IsEnabled = !value && Project is { IsPending: false };
        ObjectList.IsEnabled = !value;
        ViewportHost.IsHitTestVisible = !value;
        UpdateBoneButton();
        BusyChanged?.Invoke();
    }

    private void LodChanged(object sender, SelectionChangedEventArgs e)
    {
        if (ObjectList is not null && e.Source == LodTabs) RefreshLod();
    }

    private void RefreshLod()
    {
        var lod = Math.Clamp(LodTabs.SelectedIndex, 0, 1);
        var selectedName = (ObjectList.SelectedItem as ObjectRow)?.Name;
        if (Project is { IsPending: false })
        {
            foreach (var row in objects[lod]) row.Mapping = MappingFor(lod, row.Name);
        }
        ObjectList.ItemsSource = objects[lod];
        ObjectList.SelectedItem = objects[lod].FirstOrDefault(row => row.Name == selectedName);
        SourceLabel.Text = Project is { IsPending: true }
            ? (donorSummary?.RunRelativePath ?? "No donor imported yet")
            : ((Project is null ? null : SourceOf(Project, lod)) ?? "No source selected");
        SceneView.ShowScene(objects[lod].SelectMany(row =>
            row.Geometry.Select(geometry => new ViewerMesh(geometry, row))));
        RefreshSelection();
    }

    private void ObjectSelected(object sender, SelectionChangedEventArgs e) => RefreshSelection();

    private void RefreshSelection()
    {
        var selected = ObjectList.SelectedItem as ObjectRow;
        SceneView.SelectItem(selected);
        if (Project is { IsPending: true })
        {
            Details.Text = errorDetails ?? (donorSummary is null
                ? ""
                : (selected is null
                    ? donorSummary.FormatReport()
                    : $"{selected.Name}\n{selected.Description}\n\n{donorSummary.FormatReport()}"));
            if (selected is not null) ObjectList.ScrollIntoView(selected);
            BonePicker.SelectedItem = null;
            UpdateBoneButton();
            return;
        }
        Details.Text = errorDetails ?? (selected is null ? "" :
            $"{selected.Name}\n{selected.Description}\n{selected.Mapping}");
        if (selected is not null) ObjectList.ScrollIntoView(selected);
        // A hand-edited part may hold a non-string bone; GetValue<string> would throw on the
        // UI thread and close the app, so read it as MappingFor does.
        var selectedPart = selected is null ? null
            : PartFor(Math.Clamp(LodTabs.SelectedIndex, 0, 1), selected.Name);
        BonePicker.SelectedItem = selectedPart?["bone"] is JsonValue boneValue
            && boneValue.TryGetValue<string>(out var boneName) ? boneName : null;
        UpdateBoneButton();
    }

    // Returns no names, with the reason as the note, while the project has no usable rig.
    private static (IReadOnlyList<string>? Names, string Note) ReadBones(MechProject project)
    {
        try
        {
            var names = project.BoneNames();
            return (names, names.Count == 0 ? "Fit the project's rig before assigning bones." : "");
        }
        catch (InvalidDataException error) { return (null, error.Message); }
    }

    private void LoadEditors((IReadOnlyList<string>? Names, string Note) bones)
    {
        loadingEditors = true;
        try
        {
            ModelEditor.Text = FieldText("model");
            MotionDonorEditor.Text = FieldText("motion_donor");
            TargetHeightEditor.Text = FieldText("target_height");
            DonorHeightEditor.Text = FieldText("donor_height");
            BonePicker.ItemsSource = bones.Names;
            BoneNote.Text = bones.Note;
        }
        finally { loadingEditors = false; }
    }

    private string FieldText(string name)
    {
        var value = Project?.Project[name];
        if (value is JsonValue scalar && scalar.TryGetValue<string>(out var text)) return text;
        return value?.ToJsonString() ?? "";
    }

    private void FieldEdited(object sender, TextChangedEventArgs e)
    {
        if (loadingEditors || Project is null || IsBusy || sender is not TextBox editor) return;
        HasUnsavedChanges = true;
        ClearCheckedExport();
        var field = editor.Tag as string;
        if (errorTarget?.Field == field
            || (field == "donor_height" && errorTarget?.Field == "target_height")) ClearFeedback();
    }

    private JsonObject? PartFor(int lod, string name) =>
        (Project?.Lod(lod)["parts"] as JsonObject)?[name] as JsonObject;

    private string MappingFor(int lod, string name)
    {
        var part = PartFor(lod, name);
        if (part is null) return "Unmapped; visibility must also be hand-authored.";
        var mapping = part["groups"] is not null ? "Vertex groups" :
            part["bone"] is JsonValue bone && bone.TryGetValue<string>(out var nameValue)
                ? $"Bone: {nameValue}" : "Unmapped";
        if (part["visibility"] is null) mapping += "; visibility required";
        return mapping;
    }

    private void BoneChoiceChanged(object sender, SelectionChangedEventArgs e) => UpdateBoneButton();

    private void UpdateBoneButton()
    {
        if (AssignBoneButton is null) return;
        AssignBoneButton.IsEnabled = !IsBusy && Project is not null
            && ObjectList.SelectedItem is ObjectRow && BonePicker.SelectedItem is string;
    }

    private void AssignSelectedBone(object sender, RoutedEventArgs e)
    {
        if (IsBusy || Project is null || ObjectList.SelectedItem is not ObjectRow row
            || BonePicker.SelectedItem is not string bone) return;
        int lod = Math.Clamp(LodTabs.SelectedIndex, 0, 1);
        try
        {
            bool replaceGroups = PartFor(lod, row.Name)?["groups"] is not null;
            if (replaceGroups && MessageBox.Show(OwnerWindow,
                $"Replace {row.Name}'s vertex-group mapping on LOD {lod} with rigid bone {bone}?",
                "Replace group mapping", MessageBoxButton.YesNo, MessageBoxImage.Question)
                != MessageBoxResult.Yes) return;
            var result = replaceGroups ? Project.ReplaceGroupsWithBone(lod, row.Name, bone)
                : Project.AssignBone(lod, row.Name, bone);
            HasUnsavedChanges = true;
            ClearCheckedExport();
            if (errorTarget?.Objects.Any(item => item.Lod == lod && item.Name == row.Name) == true)
                ClearFeedback();
            row.Mapping = MappingFor(lod, row.Name);
            BoneNote.Text = result.Note;
            Status.Text = result.Note;
            RefreshSelection();
        }
        catch (Exception error) { ShowError(error); }
    }

    private async void ConvertProject(object sender, RoutedEventArgs e)
    {
        if (IsBusy || Project is null) return;
        if (RefusePendingOperation()) return;
        ClearCheckedExport();
        if (!SaveProject()) return;
        var current = Project;
        using var cancellation = BeginOperation();
        Status.Text = "Converting both LODs…";
        try
        {
            Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var client = CreateBridge(Layout);
            var result = await Task.Run(async () =>
            {
                var runs = new ConversionRuns(current, client, studioSettings);
                var run = await runs.ConvertAsync(cancellation.Token);
                return (Runs: runs, Run: run, Cleanup: runs.CleanupWarnings.ToArray());
            }, cancellation.Token);
            conversions = result.Runs;
            ClearFeedback();
            Status.Text = $"Conversion succeeded: {result.Run.Directory}";
            var warnings = result.Run.Warnings.Concat(result.Cleanup).ToList();
            Details.Text = $"Output: {result.Run.Directory}\n"
                + (warnings.Count == 0 ? "No conversion warnings." : string.Join("\n", warnings));
        }
        catch (OperationCanceledException)
        {
            ShowConversionError(new IOException(cancellation.IsCancellationRequested
                ? "Conversion cancelled. The previous successful run remains selected."
                : $"Conversion exceeded its {BridgeClient.ConvertTimeout.TotalMinutes:0}-minute deadline. "
                    + "The previous successful run remains selected."));
        }
        catch (Exception error) { ShowConversionError(error); }
        finally { EndOperation(); }
    }

    private CancellationTokenSource BeginOperation()
    {
        operationCancellation = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
        installationInProgress = false;
        launchStarting = false;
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
        OperationProgress.Visibility = Visibility.Collapsed;
        CancellationNote.Text = "";
        SetBusy(false);
    }

    private void CancelOperation(object sender, RoutedEventArgs e)
    {
        if (!IsBusy || launchStarting || operationCancellation is null) return;
        operationCancellation.Cancel();
        CancelButton.IsEnabled = false;
        CancellationNote.Text = installationInProgress
            ? "Cancellation requested. Waiting for installation to finish; the game will not start."
            : "Cancellation requested. Waiting for the current operation to stop.";
    }

    // The session observer outlives the window. Ignore its late logs and tolerate dispatcher
    // shutdown without letting a UI callback break observation or dispose the process early.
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
            CancellationNote.Text = "Installation finishes its transaction before cancellation takes effect.";
        }
        if (phase == "Starting")
        {
            launchStarting = true;
            CancelButton.IsEnabled = false;
            CancellationNote.Text = "Starting the game; cancellation is no longer available.";
        }
    });

    private void ShowInstallProgress(PackInstallProgress progress) => OnUi(() =>
    {
        if (launchStarting) return;
        Status.Text = "Installing: " + progress.Stage;
        OperationProgress.IsIndeterminate = progress.TotalBytes <= 0;
        OperationProgress.Value = progress.Percent;
    });

    private void RequireSavedExportInput()
    {
        if (Project is null) throw new InvalidOperationException("Open a project first.");
        const string message = "Save and convert again.";
        if (HasUnsavedChanges) throw new InvalidOperationException(message);
        var path = Path.Combine(Project.Folder, "project.json");
        ExportSource.RequireUnlinkedPath(path);
        var saved = JsonFieldWriter.Parse(File.ReadAllBytes(path), "project.json").Model;
        if (!JsonNode.DeepEquals(Project.Project, saved))
            throw new InvalidOperationException(message);
        try
        {
            var pending = ConversionEditorValues.Parse(ModelEditor.Text, MotionDonorEditor.Text,
                TargetHeightEditor.Text, DonorHeightEditor.Text);
            if (pending.Model != saved["model"]?.GetValue<string>()
                || pending.MotionDonor != saved["motion_donor"]?.GetValue<string>()
                || pending.TargetHeight != saved["target_height"]?.GetValue<double>()
                || pending.DonorHeight != saved["donor_height"]?.GetValue<double>())
                throw new InvalidOperationException(message);
        }
        catch (Exception error) when (error is BridgeException or InvalidOperationException
            or FormatException)
        {
            throw new InvalidOperationException(message, error);
        }
    }

    private async void ExportProject(object sender, RoutedEventArgs e) => await ExportCurrentAsync();

    internal async Task ExportCurrentAsync()
    {
        if (IsBusy || Project is null) return;
        if (RefusePendingOperation()) return;
        ClearCheckedExport();
        try { RequireSavedExportInput(); }
        catch (Exception error) { ShowError(error); return; }
        var current = Project;
        using var cancellation = BeginOperation();
        ShowPhase("Preparing");
        try
        {
            Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            conversions ??= new ConversionRuns(current, CreateBridge(Layout), studioSettings);
            var exports = new PackExports(new ExportSource(current, conversions), CreateBridge(Layout),
                Layout, LauncherPaths.DataRoot, ResolveLauncherInputs);
            var export = await Task.Run(() => exports.ExportAsync(cancellation.Token, ShowPhase));
            AcceptCheckedExport(export);
            Status.Text = "Export checked: " + export.Archive;
            Details.Text = "Checked archive: " + export.Archive + "\nSHA-256: "
                + export.Sha256 + "\nPack runs, including failed or cancelled runs, are retained. "
                + "Remove unneeded pack-run folders manually when no operation is running.";
        }
        catch (OperationCanceledException)
        {
            ShowError(new IOException("Export cancelled. No pack is ready to install."));
        }
        catch (Exception error) { ShowError(error); }
        finally { EndOperation(); }
    }

    private async void InstallProject(object sender, RoutedEventArgs e) => await InstallCurrentAsync();

    internal async Task InstallCurrentAsync()
    {
        if (RefusePendingOperation()) return;
        if (IsBusy || CheckedExport is null) return;
        var export = CheckedExport;
        using var cancellation = BeginOperation();
        ShowPhase("Checking");
        var progress = new InstallProgress(ShowInstallProgress);
        void Log(string message) => OnUi(() => Details.AppendText(message + "\n"));
        try
        {
            var layout = Layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var service = new InstallAndTest(layout, LauncherPaths.DataRoot, CreateBridge(layout),
                loadInputs: ResolveLauncherInputs,
                createInstaller: (data, library) => new WindowPackInstaller(
                    new PackManager(data, packLibraryRoot: library), () => ShowPhase("Installing")),
                launch: (settings, directories, log, arguments) =>
                {
                    // This callback is synchronous, before Launch, so Cancel cannot race a
                    // queued progress notification and remain enabled after startup begins.
                    ShowPhase("Starting");
                    var runner = new NativeGameRunner(layout.InstallRoot, LauncherPaths.DataRoot);
                    var process = runner.Launch(settings, directories, log, extraArguments: arguments);
                    return new StudioLaunch(process, runner.LastSessionCompletion);
                });
            var installPack = InstallPack;
            var result = await Task.Run(() => installPack is null
                ? service.InstallAsync(export, progress, Log, cancellation.Token)
                : installPack(export, progress, Log, cancellation.Token));
            ClearCheckedExport();
            Status.Text = result.Message;
            Details.AppendText(result.Message + "\n");
            foreach (var warning in result.Warnings)
                Details.AppendText(warning.EntryId + ": " + warning.Reason + "\n");
            if (result.Launched)
            {
                Status.Text += " Game process started; Instant Action arrival is not yet confirmed.";
                Details.AppendText("Game process started with --open-ia; arrival is not confirmed.\n");
            }
            // InstallAndTest owns SessionObservation and the Process. Busy ends when launch
            // returns; closing Studio does not cancel that observer or dispose its process.
        }
        catch (OperationCanceledException)
        {
            ShowError(new IOException("Install cancelled before installation. No game was started."));
        }
        catch (Exception error) { ShowError(error); }
        finally { EndOperation(); }
    }

    private sealed class InstallProgress(Action<PackInstallProgress> report)
        : IProgress<PackInstallProgress>
    {
        public void Report(PackInstallProgress value) => report(value);
    }

    public sealed class WindowPackInstaller(PackManager manager, Action starting)
        : IStudioPackInstaller
    {
        public void Refresh(List<string> activePacks) => manager.RefreshPacks(activePacks);
        public IReadOnlyList<string> ActiveDirectories => manager.GetActivePackDirectories();
        public Task<PackManifest> InstallAsync(string archive, IProgress<PackInstallProgress>? progress)
        {
            starting();
            return manager.InstallPackAsync(archive, progress);
        }
        public Task<PackManifest> InstallAsync(ExportRun export, LocalStudioDevelopmentRequest? development,
            IProgress<PackInstallProgress>? progress)
        {
            starting();
            return development is null
                ? manager.InstallPackAsync(export.Archive, progress)
                : manager.InstallLocalModStudioDevelopmentAsync(export.Archive, development, progress);
        }
    }

    private void ClearFeedback()
    {
        if (errorDetails is not null) Status.Text = "Feedback cleared.";
        errorTarget = null;
        errorDetails = null;
        foreach (var rows in objects)
            foreach (var row in rows) row.Error = "";
        if (ModelError is null) return;
        ModelError.Text = MotionDonorError.Text = TargetHeightError.Text = DonorHeightError.Text = "";
        Details.Text = "";
    }

    internal void ShowError(Exception error) => DisplayError(error, conversion: false);

    internal void ShowConversionError(Exception error) => DisplayError(error, conversion: true);

    private void DisplayError(Exception error, bool conversion)
    {
        ClearFeedback();
        errorDetails = error.ToString();
        if (conversion && error is BridgeException bridgeError)
        {
            errorTarget = ConversionErrorTarget.Resolve(bridgeError.Context,
                objects[0].Select(row => row.Name).ToArray(),
                objects[1].Select(row => row.Name).ToArray());
            if (errorTarget.Field is string field)
            {
                var (editor, message) = FieldControls(field);
                message.Text = bridgeError.Detail;
                void FocusEditor() { editor.Focus(); editor.SelectAll(); }
                if (Dispatcher.CheckAccess()) Dispatcher.InvokeAsync(FocusEditor);
                else OnUi(FocusEditor);
            }
            foreach (var target in errorTarget.Objects)
                foreach (var row in objects[target.Lod].Where(row => row.Name == target.Name))
                    row.Error = bridgeError.Detail;
            if (errorTarget.Objects.FirstOrDefault() is { } first)
            {
                LodTabs.SelectedIndex = first.Lod;
                ObjectList.SelectedItem = objects[first.Lod].First(row => row.Name == first.Name);
                ObjectList.ScrollIntoView(ObjectList.SelectedItem);
                RefreshSelection();
            }
            if (errorTarget.IsAmbiguous)
                errorDetails += "\nAmbiguous object name: all matching rows in both LODs are marked.";
            else if (!errorTarget.IsKnown)
                errorDetails += "\nNo matching field or mesh row; context has been kept without selecting a target.";
        }
        Status.Text = error.Message + (errorTarget?.IsAmbiguous == true
            ? " Ambiguous name: matching rows in both LODs are marked." : "");
        Details.Text = errorDetails;
    }

    private (TextBox Editor, TextBlock Message) FieldControls(string field) => field switch
    {
        "model" => (ModelEditor, ModelError),
        "motion_donor" => (MotionDonorEditor, MotionDonorError),
        "target_height" => (TargetHeightEditor, TargetHeightError),
        "donor_height" => (DonorHeightEditor, DonorHeightError),
        _ => throw new ArgumentOutOfRangeException(nameof(field))
    };

    internal sealed class ObjectRow(string name, int triangles, string materials,
        List<MeshGeometry3D> geometry) : INotifyPropertyChanged
    {
        public string Name { get; } = name;
        public string Description => $"{triangles:N0} triangles · {materials}";
        public List<MeshGeometry3D> Geometry { get; } = geometry;
        private string mapping = "";
        private string error = "";
        public string Mapping
        {
            get => mapping;
            set { mapping = value; PropertyChanged?.Invoke(this, new(nameof(Mapping))); }
        }
        public string Error
        {
            get => error;
            set { error = value; PropertyChanged?.Invoke(this, new(nameof(Error))); }
        }
        public event PropertyChangedEventHandler? PropertyChanged;
    }
}
