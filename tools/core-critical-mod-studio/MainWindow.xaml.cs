using System.ComponentModel;
using System.IO;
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
        Title = $"{Path.GetFileName(opened.Folder)} — Core Critical Mod Studio";
        objects[0].Clear();
        objects[1].Clear();
        RestoreView();
        RefreshLod();
        ImportButton.IsEnabled = true;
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
        try
        {
            if (viewport?.Camera is PerspectiveCamera camera)
            {
                project.Studio["camera"] = new JsonObject
                {
                    ["position"] = Array(camera.Position.X, camera.Position.Y, camera.Position.Z),
                    ["look"] = Array(camera.LookDirection.X, camera.LookDirection.Y,
                        camera.LookDirection.Z),
                    ["up"] = Array(camera.UpDirection.X, camera.UpDirection.Y, camera.UpDirection.Z)
                };
            }
            project.Studio["layout"] = new JsonObject
            {
                ["width"] = ActualWidth,
                ["height"] = ActualHeight,
                ["objects_width"] = ObjectsColumn.ActualWidth,
                ["lod"] = LodTabs.SelectedIndex
            };
            project.Save();
            edited = false;
            Status.Text = "Project saved.";
            return true;
        }
        catch (Exception error) { ShowError(error); return false; }
    }

    private static JsonArray Array(double x, double y, double z) => new(x, y, z);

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
        string? temporary = null;
        SetBusy(true);
        Status.Text = $"Inspecting LOD {lod}…";
        try
        {
            layout ??= ModStudioLayout.Discover(AppContext.BaseDirectory);
            var client = new BridgeClient(layout);
            var snapshot = (JsonObject)current.Project.DeepClone();
            var snapshotLod = (JsonObject)snapshot["lods"]![lod]!;
            snapshotLod["source"] = Path.GetFullPath(source);
            if (changeSource) MechProject.RemoveBlenderSelectorsUnlessBlend(snapshotLod, source);
            // A snapshot allows a failed Blender/version check to leave the project untouched.
            temporary = Path.Combine(current.Folder, "build",
                "inspect-" + Guid.NewGuid().ToString("N"));
            var results = await Task.Run(async () =>
            {
                Directory.CreateDirectory(temporary);
                var snapshotPath = Path.Combine(temporary, "project.json");
                var geometryPath = Path.Combine(temporary, "scene.json");
                File.WriteAllText(snapshotPath, snapshot.ToJsonString());
                await client.InspectAsync(snapshotPath, lod, geometryPath, studioSettings.Blender,
                    lifetime.Token);
                var scene = SceneFile.Read(geometryPath);
                return scene.Objects.GroupBy(item => item.Name).Select(group => new ObjectRow(
                    group.Key, group.Sum(item => item.Vertices.Count / 3),
                    string.Join(", ", group.Select(item => item.Material).Distinct()),
                    group.Select(BuildGeometry).ToList())).ToList();
            }, lifetime.Token);
            objects[lod] = results;
            if (changeSource)
            {
                current.Lod(lod)["source"] = Path.GetRelativePath(current.Folder, source);
                MechProject.RemoveBlenderSelectorsUnlessBlend(current.Lod(lod), source);
                edited = true;
            }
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
            if (error is BridgeException bridgeError) SelectErrorObject(bridgeError.Context, lod);
            ShowError(error);
        }
        finally
        {
            if (temporary is not null && Directory.Exists(temporary))
            {
                try { Directory.Delete(temporary, recursive: true); }
                catch (IOException)
                {
                    Status.Text += " Temporary import files could not be removed.";
                }
                catch (UnauthorizedAccessException)
                {
                    Status.Text += " Temporary import files could not be removed.";
                }
            }
            SetBusy(false);
        }
    }

    private static MeshGeometry3D BuildGeometry(SceneObject item)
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
            geometry.Positions.Add(new Vector3(
                vertex.Position[0], vertex.Position[1], vertex.Position[2]));
            geometry.Normals.Add(new Vector3(vertex.Normal[0], vertex.Normal[1], vertex.Normal[2]));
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
    }

    private void LodChanged(object sender, SelectionChangedEventArgs e)
    {
        if (ObjectList is not null && e.Source == LodTabs) RefreshLod();
    }

    private void RefreshLod()
    {
        var lod = Math.Clamp(LodTabs.SelectedIndex, 0, 1);
        ObjectList.ItemsSource = objects[lod];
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
    }

    private void ObjectSelected(object sender, SelectionChangedEventArgs e)
    {
        var selected = ObjectList.SelectedItem as ObjectRow;
        foreach (var mesh in meshes.Children.OfType<MeshGeometryModel3D>())
            mesh.Material = ReferenceEquals(mesh.Tag, selected) ? selectedMaterial : normalMaterial;
        Details.Text = selected is null ? "" : $"{selected.Name}\n{selected.Description}";
        if (selected is not null) ObjectList.ScrollIntoView(selected);
    }

    private void SelectErrorObject(string context, int lod)
    {
        // The bridge reports "LOD n, object X, material Y", "LOD n, object X" or a bare
        // object name; ErrorContext keeps only the object name so the row is selected.
        var name = ErrorContext.ObjectName(context);
        LodTabs.SelectedIndex = lod;
        ObjectList.SelectedItem = objects[lod].FirstOrDefault(row => row.Name == name);
    }

    private void ShowError(Exception error)
    {
        Status.Text = error.Message;
        Details.Text = error.ToString();
    }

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
            Status.Text = "Wait for the current import to finish before closing.";
            return;
        }
        if (!ConfirmDiscard()) { e.Cancel = true; return; }
        lifetime.Cancel();
        viewport?.Dispose();
        effects?.Dispose();
        lifetime.Dispose();
    }

    private sealed record ObjectRow(string Name, int Triangles, string Materials,
        List<MeshGeometry3D> Geometry)
    {
        public string Description => $"{Triangles:N0} triangles · {Materials}";
    }
}
