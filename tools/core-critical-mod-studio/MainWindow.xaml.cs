using System.ComponentModel;
using System.IO;
using System.Globalization;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;
using HelixToolkit.Maths;
using HelixToolkit.SharpDX;
using HelixToolkit.Wpf.SharpDX;
using Microsoft.Win32;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;
using PerspectiveCamera = HelixToolkit.Wpf.SharpDX.PerspectiveCamera;

namespace CoreCriticalModStudio;

public partial class MainWindow : Window
{
    private ModStudioLayout? layout;
    private MechProject? project;
    // Per-machine settings (the Blender path), stored outside any project folder.
    private readonly ModStudioSettings studioSettings = new();
    private Viewport3DX? viewport;
    private DefaultEffectsManager? effects;
    private readonly GroupModel3D meshes = new();
    private readonly List<ObjectRow>[] objects = [[], []];
    private readonly CancellationTokenSource lifetime = new();
    private readonly PhongMaterial normalMaterial = new()
    {
        DiffuseColor = new Color4(0.55f, 0.65f, 0.73f, 1)
    };
    private readonly PhongMaterial selectedMaterial = new()
    {
        DiffuseColor = new Color4(1, 0.65f, 0.15f, 1)
    };
    private bool busy;
    private bool edited;
    private bool loadingEditors;
    private ConversionErrorTarget? errorTarget;
    private string? errorDetails;

    public MainWindow() => InitializeComponent();

    private void WindowLoaded(object sender, RoutedEventArgs e)
    {
        try { layout = ModStudioLayout.Discover(AppContext.BaseDirectory); }
        catch (Exception error) { ShowError(error); }
        try
        {
            effects = new DefaultEffectsManager();
            viewport = new Viewport3DX
            {
                EffectsManager = effects,
                Camera = new PerspectiveCamera
                {
                    Position = new Point3D(20, 12, 20),
                    LookDirection = new Vector3D(-20, -8, -20),
                    UpDirection = new Vector3D(0, 1, 0)
                },
                BackgroundColor = Colors.DarkSlateGray,
                ShowCoordinateSystem = true
            };
            viewport.RenderExceptionOccurred += (_, error) =>
            {
                error.Handled = true;
                Dispatcher.InvokeAsync(() => DisableViewport(error.Exception));
            };
            viewport.Items.Add(new AmbientLight3D { Color = Colors.Gray });
            viewport.Items.Add(new DirectionalLight3D
            {
                Color = Colors.White,
                Direction = new Vector3D(-1, -2, -1)
            });
            viewport.Items.Add(CreateGrid());
            viewport.Items.Add(meshes);
            ViewportHost.Child = viewport;
        }
        catch (Exception error) { DisableViewport(error); }
    }

    private static LineGeometryModel3D CreateGrid()
    {
        var grid = new LineBuilder();
        for (int offset = -20; offset <= 20; offset++)
        {
            grid.AddLine(new Vector3(offset, 0, -20), new Vector3(offset, 0, 20));
            grid.AddLine(new Vector3(-20, 0, offset), new Vector3(20, 0, offset));
        }
        return new LineGeometryModel3D
        {
            Geometry = grid.ToLineGeometry3D(),
            Color = Colors.DimGray,
            Thickness = 0.5,
            IsHitTestVisible = false
        };
    }

    private void DisableViewport(Exception error)
    {
        ViewportHost.Child = new TextBlock
        {
            Text = "The 3D view is unavailable. Mesh objects are still listed on the left.",
            Foreground = Brushes.White,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(20)
        };
        viewport?.Dispose();
        viewport = null;
        ShowError(error);
    }

    private async void NewProject(object sender, RoutedEventArgs e)
    {
        if (!ConfirmDiscard()) return;
        var picker = new OpenFolderDialog { Title = "Choose an empty folder for the new project" };
        if (picker.ShowDialog(this) != true) return;
        try
        {
            layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            await UseProject(MechProject.Create(picker.FolderName, layout.TemplatePath));
        }
        catch (Exception error) { ShowError(error); }
    }

    private async void OpenProject(object sender, RoutedEventArgs e)
    {
        if (!ConfirmDiscard()) return;
        var picker = new OpenFolderDialog { Title = "Open a mech project folder" };
        if (picker.ShowDialog(this) != true) return;
        try { await UseProject(MechProject.Open(picker.FolderName)); }
        catch (Exception error) { ShowError(error); }
    }

    private async Task UseProject(MechProject opened)
    {
        project = opened;
        edited = false;
        ClearFeedback();
        LoadEditors();
        Title = $"{Path.GetFileName(opened.Folder)} — Core Critical Mod Studio";
        objects[0].Clear();
        objects[1].Clear();
        RestoreView();
        RefreshLod();
        SetBusy(false);
        Status.Text = "Project opened. Import a GLB or Blender source for each LOD.";
        if (layout is null) return;
        for (int lod = 0; lod < 2; lod++)
        {
            var source = opened.Lod(lod)["source"]?.GetValue<string>();
            if (string.IsNullOrWhiteSpace(source)) continue;
            var path = Path.GetFullPath(source, opened.Folder);
            if (File.Exists(path)) await InspectSource(path, lod, changeSource: false);
        }
    }

    private void SaveProject(object sender, RoutedEventArgs e) => SaveCurrentProject();

    private bool SaveCurrentProject()
    {
        if (project is null) return true;
        if (busy) return false;
        try
        {
            ConversionEditorValues.Parse(ModelEditor.Text, MotionDonorEditor.Text,
                TargetHeightEditor.Text, DonorHeightEditor.Text).Apply(project);
            if (viewport?.Camera is PerspectiveCamera camera)
            {
                SetViewPreference(project, "camera", new JsonObject
                {
                    ["position"] = Array(camera.Position.X, camera.Position.Y, camera.Position.Z),
                    ["look"] = Array(camera.LookDirection.X, camera.LookDirection.Y,
                        camera.LookDirection.Z),
                    ["up"] = Array(camera.UpDirection.X, camera.UpDirection.Y, camera.UpDirection.Z)
                });
            }
            SetViewPreference(project, "layout", new JsonObject
            {
                ["width"] = ActualWidth,
                ["height"] = ActualHeight,
                ["objects_width"] = ObjectsColumn.ActualWidth,
                ["lod"] = LodTabs.SelectedIndex
            });
            project.Save();
            edited = false;
            Status.Text = "Project saved.";
            return true;
        }
        catch (Exception error) { ShowError(error); return false; }
    }

    private static JsonArray Array(double x, double y, double z) => new(x, y, z);

    // studio.json saves through the byte-preserving writer, which refuses to change a value
    // between object, array and scalar or an array's length. A damaged view entry (the
    // project opened with the default view instead) is left as it is, so it cannot block
    // saving project.json or converting.
    private static void SetViewPreference(MechProject current, string key, JsonObject value)
    {
        bool existed = current.Studio.TryGetPropertyValue(key, out var existing);
        if (existed && !JsonFieldWriter.CanReplace(existing, value)) return;
        current.Studio[key] = value;
    }

    private void RestoreView()
    {
        if (project is null) return;
        // Bad app-only preferences must not prevent opening the portable converter
        // project: parsing validates before use and falls back to the default view.
        var settings = StudioViewSettings.Parse(project.Studio);
        if (settings.Width is double width) Width = Math.Clamp(width, 800, 4000);
        if (settings.Height is double height) Height = Math.Clamp(height, 500, 2400);
        if (settings.ObjectsWidth is double objectsWidth)
            ObjectsColumn.Width = new GridLength(Math.Clamp(objectsWidth, 160, 800));
        LodTabs.SelectedIndex = Math.Clamp(settings.Lod, 0, 1);
        if (viewport?.Camera is PerspectiveCamera camera && settings.Camera is { } saved)
        {
            var look = new Vector3D(saved.Look[0], saved.Look[1], saved.Look[2]);
            var up = new Vector3D(saved.Up[0], saved.Up[1], saved.Up[2]);
            if (look.LengthSquared == 0 || up.LengthSquared == 0) return;
            camera.Position = new Point3D(
                saved.Position[0], saved.Position[1], saved.Position[2]);
            camera.LookDirection = look;
            camera.UpDirection = up;
        }
    }

    private void SetBlender(object sender, RoutedEventArgs e)
    {
        // The Blender path is a per-machine setting, so this works without an open
        // project and is saved immediately, never into the project's studio.json.
        var picker = new OpenFileDialog
        {
            Title = "Select Blender 4.2–5.x",
            Filter = "Blender|*.exe"
        };
        if (picker.ShowDialog(this) != true) return;
        try
        {
            studioSettings.Blender = picker.FileName;
            studioSettings.Save();
            Status.Text = "Blender saved for this computer.";
        }
        catch (Exception error) { ShowError(error); }
    }

    private async void ImportSource(object sender, RoutedEventArgs e)
    {
        if (project is null || busy) return;
        var picker = new OpenFileDialog
        {
            Title = $"Import LOD {LodTabs.SelectedIndex}",
            Filter = "Mesh sources|*.glb;*.blend"
        };
        if (picker.ShowDialog(this) != true) return;
        await InspectSource(picker.FileName, LodTabs.SelectedIndex, changeSource: true);
    }

    private async Task InspectSource(string source, int lod, bool changeSource)
    {
        if (project is null) return;
        var current = project;
        // Check Blender before calling the bridge so the message names Set Blender…
        // instead of the bridge's CLI wording; the bridge keeps its own message.
        if (BlendImport.RequiresBlender(source, studioSettings.Blender))
        {
            Status.Text = BlendImport.SetBlenderMessage;
            return;
        }
        SetBusy(true);
        Status.Text = $"Inspecting LOD {lod}…";
        // All inspection scratch lives in one owned directory below the system temp folder:
        // the project never gains a build/ folder, and a failed inspection leaves the
        // project model untouched because only the snapshot carries the absolute source.
        InspectionScratch? scratch = null;
        try
        {
            var workspace = InspectionScratch.Create();
            scratch = workspace;
            layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var client = new BridgeClient(layout);
            workspace.WriteSnapshot(current.CreateInspectionSnapshot(lod, source, changeSource));
            var viewFrame = ViewFrame.FromNormalization(current.Project["normalization"]);
            var results = await Task.Run(async () =>
            {
                await client.InspectAsync(workspace.ProjectPath, lod, workspace.GeometryPath,
                    studioSettings.Blender, lifetime.Token);
                var scene = SceneFile.Read(workspace.GeometryPath);
                return scene.Objects.GroupBy(item => item.Name).Select(group => new ObjectRow(
                    group.Key, group.Sum(item => item.Vertices.Count / 3),
                    string.Join(", ", group.Select(item => item.Material).Distinct()),
                    group.Select(item => BuildGeometry(item, viewFrame)).ToList())).ToList();
            }, lifetime.Token);
            objects[lod] = results;
            if (changeSource)
            {
                // Persist the import as a project-relative path with '/' separators.
                current.SetSource(lod, source);
                edited = true;
            }
            if (changeSource) ClearFeedback();
            RefreshLod();
            if (viewport is not null && current.Studio["camera"] is not JsonObject { Count: > 0 })
                viewport.ZoomExtents();
            Status.Text = $"LOD {lod}: {results.Count} mesh objects loaded.";
        }
        catch (OperationCanceledException) when (lifetime.IsCancellationRequested)
        {
            // Only the window's own token means the user cancelled the import.
            Status.Text = ImportCancellation.Describe(true, BridgeClient.InspectTimeout);
        }
        catch (OperationCanceledException)
        {
            // The window token was not cancelled, so the bridge's own deadline expired.
            Status.Text = ImportCancellation.Describe(false, BridgeClient.InspectTimeout);
        }
        catch (Exception error)
        {
            ShowError(error);
        }
        finally
        {
            scratch?.Dispose();
            if (scratch is not null && !scratch.CleanupSucceeded)
                Status.Text += " Temporary import files could not be removed.";
            SetBusy(false);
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

    private void SetBusy(bool value)
    {
        busy = value;
        ProjectMenu.IsEnabled = !value;
        ImportButton.IsEnabled = !value && project is not null;
        LodTabs.IsEnabled = !value;
        ProjectFields.IsEnabled = !value && project is not null;
        ConvertButton.IsEnabled = !value && project is not null;
        BoneEditor.IsEnabled = !value && project is not null;
        ObjectList.IsEnabled = !value;
        ViewportHost.IsHitTestVisible = !value;
        UpdateBoneButton();
    }

    private void LodChanged(object sender, SelectionChangedEventArgs e)
    {
        if (ObjectList is not null && e.Source == LodTabs) RefreshLod();
    }

    private void RefreshLod()
    {
        var lod = Math.Clamp(LodTabs.SelectedIndex, 0, 1);
        var selectedName = (ObjectList.SelectedItem as ObjectRow)?.Name;
        foreach (var row in objects[lod]) row.Mapping = MappingFor(lod, row.Name);
        ObjectList.ItemsSource = objects[lod];
        ObjectList.SelectedItem = objects[lod].FirstOrDefault(row => row.Name == selectedName);
        SourceLabel.Text = project?.Lod(lod)["source"]?.GetValue<string>() ?? "No source selected";
        meshes.Children.Clear();
        foreach (var row in objects[lod])
        {
            foreach (var geometry in row.Geometry)
            {
                var mesh = new MeshGeometryModel3D
                {
                    Geometry = geometry,
                    Material = normalMaterial
                };
                mesh.MouseDown3D += (_, args) =>
                {
                    if (args is Mouse3DEventArgs mouse
                        && mouse.OriginalInputEventArgs is MouseButtonEventArgs
                        { ChangedButton: MouseButton.Left }) ObjectList.SelectedItem = row;
                };
                mesh.Tag = row;
                meshes.Children.Add(mesh);
            }
        }
        RefreshSelection();
    }

    private void ObjectSelected(object sender, SelectionChangedEventArgs e) => RefreshSelection();

    private void RefreshSelection()
    {
        var selected = ObjectList.SelectedItem as ObjectRow;
        foreach (var mesh in meshes.Children.OfType<MeshGeometryModel3D>())
            mesh.Material = ReferenceEquals(mesh.Tag, selected) ? selectedMaterial : normalMaterial;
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

    private void LoadEditors()
    {
        loadingEditors = true;
        try
        {
            ModelEditor.Text = FieldText("model");
            MotionDonorEditor.Text = FieldText("motion_donor");
            TargetHeightEditor.Text = FieldText("target_height");
            DonorHeightEditor.Text = FieldText("donor_height");
            try
            {
                BonePicker.ItemsSource = project?.BoneNames();
                BoneNote.Text = BonePicker.Items.Count == 0
                    ? "Fit the project's rig before assigning bones." : "";
            }
            catch (InvalidDataException error)
            {
                BonePicker.ItemsSource = null;
                BoneNote.Text = error.Message;
            }
        }
        finally { loadingEditors = false; }
    }

    private string FieldText(string name)
    {
        var value = project?.Project[name];
        if (value is JsonValue scalar && scalar.TryGetValue<string>(out var text)) return text;
        return value?.ToJsonString() ?? "";
    }

    private void FieldEdited(object sender, TextChangedEventArgs e)
    {
        if (loadingEditors || project is null || busy || sender is not TextBox editor) return;
        edited = true;
        var field = editor.Tag as string;
        if (errorTarget?.Field == field
            || (field == "donor_height" && errorTarget?.Field == "target_height")) ClearFeedback();
    }

    private JsonObject? PartFor(int lod, string name) =>
        (project?.Lod(lod)["parts"] as JsonObject)?[name] as JsonObject;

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
        AssignBoneButton.IsEnabled = !busy && project is not null
            && ObjectList.SelectedItem is ObjectRow && BonePicker.SelectedItem is string;
    }

    private void AssignSelectedBone(object sender, RoutedEventArgs e)
    {
        if (busy || project is null || ObjectList.SelectedItem is not ObjectRow row
            || BonePicker.SelectedItem is not string bone) return;
        int lod = Math.Clamp(LodTabs.SelectedIndex, 0, 1);
        try
        {
            bool replaceGroups = PartFor(lod, row.Name)?["groups"] is not null;
            if (replaceGroups && MessageBox.Show(this,
                $"Replace {row.Name}'s vertex-group mapping on LOD {lod} with rigid bone {bone}?",
                "Replace group mapping", MessageBoxButton.YesNo, MessageBoxImage.Question)
                != MessageBoxResult.Yes) return;
            var result = replaceGroups ? project.ReplaceGroupsWithBone(lod, row.Name, bone)
                : project.AssignBone(lod, row.Name, bone);
            edited = true;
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
        if (busy || project is null || !SaveCurrentProject()) return;
        var current = project;
        SetBusy(true);
        Status.Text = "Converting both LODs…";
        try
        {
            layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var client = new BridgeClient(layout);
            var result = await Task.Run(async () =>
            {
                var runs = new ConversionRuns(current, client, studioSettings);
                var run = await runs.ConvertAsync(lifetime.Token);
                return (Run: run, Cleanup: runs.CleanupWarnings.ToArray());
            }, lifetime.Token);
            ClearFeedback();
            Status.Text = $"Conversion succeeded: {result.Run.Directory}";
            var warnings = result.Run.Warnings.Concat(result.Cleanup).ToList();
            Details.Text = $"Output: {result.Run.Directory}\n"
                + (warnings.Count == 0 ? "No conversion warnings." : string.Join("\n", warnings));
        }
        catch (OperationCanceledException)
        {
            ShowError(new IOException(lifetime.IsCancellationRequested
                ? "Conversion cancelled. The previous successful run remains selected."
                : $"Conversion exceeded its {BridgeClient.ConvertTimeout.TotalMinutes:0}-minute deadline. "
                    + "The previous successful run remains selected."));
        }
        catch (Exception error) { ShowError(error); }
        finally { SetBusy(false); }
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

    private void ShowError(Exception error)
    {
        ClearFeedback();
        errorDetails = error.ToString();
        if (error is BridgeException bridgeError)
        {
            errorTarget = ConversionErrorTarget.Resolve(bridgeError.Context,
                objects[0].Select(row => row.Name).ToArray(),
                objects[1].Select(row => row.Name).ToArray());
            if (errorTarget.Field is string field)
            {
                var (editor, message) = FieldControls(field);
                message.Text = bridgeError.Detail;
                Dispatcher.InvokeAsync(() => { editor.Focus(); editor.SelectAll(); });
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

    private bool ConfirmDiscard()
    {
        if (!edited) return true;
        var answer = MessageBox.Show(this, "Save changes to the current project?", "Mod Studio",
            MessageBoxButton.YesNoCancel, MessageBoxImage.Question);
        return answer == MessageBoxResult.No
            || (answer == MessageBoxResult.Yes && SaveCurrentProject());
    }

    private void WindowClosing(object? sender, CancelEventArgs e)
    {
        if (busy)
        {
            e.Cancel = true;
            Status.Text = "Wait for the current operation to finish before closing.";
            return;
        }
        if (!ConfirmDiscard()) { e.Cancel = true; return; }
        lifetime.Cancel();
        viewport?.Dispose();
        effects?.Dispose();
        lifetime.Dispose();
    }

    private sealed class ObjectRow(string name, int triangles, string materials,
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
