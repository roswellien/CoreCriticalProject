using System.Numerics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;
using HelixToolkit.Maths;
using HelixToolkit.SharpDX;
using HelixToolkit.SharpDX.Utilities;
using HelixToolkit.Wpf.SharpDX;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;
using PerspectiveCamera = HelixToolkit.Wpf.SharpDX.PerspectiveCamera;

namespace CoreCriticalModStudio.Viewer;

/// <summary>Geometry already in the viewer's frame, and the editor item it belongs to.</summary>
public sealed record ViewerMesh(MeshGeometry3D Geometry, object Item);

/// <summary>
/// The 3D view shared by Studio editors. It owns the graphics resources and the live camera;
/// the editor owns the project and decides when to save the camera.
/// Creating the control uses no graphics device; <see cref="Start"/> does.
/// </summary>
public partial class StudioViewport : UserControl, IDisposable
{
    // Wide enough for a whole map. Helix's own far plane may be infinite, which leaves the
    // fitting calculation without a depth limit to check.
    private const double NearPlane = 0.1;
    private const double FarPlane = 100000;

    // Far beyond the far plane, yet small enough that the sums and squared distances in a
    // bounding sphere stay within the range of a 32-bit float.
    private const float LargestCoordinate = 1e15f;

    private readonly GroupModel3D meshes = new();
    private readonly PhongMaterial normalMaterial = new()
    {
        DiffuseColor = new Color4(0.55f, 0.65f, 0.73f, 1)
    };
    private readonly PhongMaterial selectedMaterial = new()
    {
        DiffuseColor = new Color4(1, 0.65f, 0.15f, 1)
    };
    private readonly ViewBasis basis;
    private Viewport3DX? viewport;
    private DefaultEffectsManager? effects;
    private PerspectiveCamera camera;
    private StudioCamera placeholder;
    private Rect3D sceneBounds = Rect3D.Empty;
    private bool fitRequested;
    // True once the camera shows a restored, fitted or user-chosen view worth saving.
    private bool settled;
    private bool renderingFailed;
    private bool disposed;

    public StudioViewport() : this(ViewBasis.YUp) { }

    public StudioViewport(ViewBasis basis)
    {
        this.basis = basis;
        camera = CreateCamera();
        placeholder = Snapshot(camera);
        InitializeComponent();
    }

    /// <summary>Raised with a mesh's editor item when the user left-clicks it.</summary>
    public event Action<object>? ItemPicked;

    /// <summary>Raised once if the 3D view cannot start or stops working.</summary>
    public event Action<Exception>? RenderingFailed;

    public PerspectiveCamera Camera => camera;

    /// <summary>
    /// The view to save, or null while the camera is only a placeholder. Saving a placeholder
    /// would stop the project from being framed the next time it opens.
    /// </summary>
    public StudioCamera? CurrentView =>
        !renderingFailed && (settled || UserMovedCamera()) ? Snapshot(camera) : null;

    public void Start()
    {
        if (disposed || renderingFailed || viewport is not null) return;
        try
        {
            // Assign each owned object before configuring it, so a failure can release it.
            effects = new DefaultEffectsManager();
            viewport = new Viewport3DX();
            viewport.RenderExceptionOccurred += RenderExceptionOccurred;
            viewport.EffectsManager = effects;
            viewport.Camera = camera;
            viewport.ModelUpDirection = basis.Up;
            viewport.BackgroundColor = ViewerTheme.Background;
            viewport.ShowCoordinateSystem = true;
            viewport.Items.Add(new AmbientLight3D { Color = Colors.Gray });
            viewport.Items.Add(new DirectionalLight3D
            {
                Color = Colors.White,
                Direction = basis.Direction(right: -1, up: -2, forward: 1)
            });
            viewport.Items.Add(CreateGrid());
            viewport.Items.Add(meshes);
            ViewportFrame.Child = viewport;
        }
        catch (Exception error) { FailRendering(error); }
    }

    /// <summary>
    /// Frees the graphics device but keeps the scene and the camera, so that
    /// <see cref="Start"/> can show the same view again.
    /// </summary>
    public void Stop()
    {
        if (disposed || viewport is null) return;
        viewport.StopSpin();
        // Detach what is kept, because disposing the viewport disposes the items still in it.
        viewport.Items.Remove(meshes);
        ReleaseGraphics();
    }

    /// <summary>
    /// Forgets the previous project's scene and camera, then restores the saved view or
    /// requests one automatic fit when meshes and a view size are both available.
    /// </summary>
    public void BeginProject(StudioCamera? savedView)
    {
        if (disposed) return;
        ClearScene();
        viewport?.StopSpin();
        // A new camera also drops any animation still running on the old one.
        camera = CreateCamera();
        placeholder = Snapshot(camera);
        settled = savedView is not null;
        fitRequested = savedView is null;
        if (savedView is not null)
            SetView(ToPoint(savedView.Position), ToVector(savedView.Look), ToVector(savedView.Up));
        if (viewport is not null) viewport.Camera = camera;
    }

    /// <summary>Replaces the visible meshes. Only these can satisfy a waiting fit.</summary>
    public void ShowScene(IEnumerable<ViewerMesh> scene)
    {
        ClearScene();
        if (disposed || renderingFailed) return;
        var visible = scene.Where(item => HasUsablePositions(item.Geometry)).ToList();
        foreach (var item in visible)
        {
            var mesh = new MeshGeometryModel3D
            {
                Geometry = item.Geometry,
                Material = normalMaterial,
                Tag = item.Item
            };
            mesh.MouseDown3D += (_, args) =>
            {
                if (args is Mouse3DEventArgs mouse
                    && mouse.OriginalInputEventArgs is MouseButtonEventArgs
                    { ChangedButton: MouseButton.Left }) ItemPicked?.Invoke(item.Item);
            };
            meshes.Children.Add(mesh);
        }
        sceneBounds = MeasureBounds(visible);
        FitWhenReady();
    }

    public void SelectItem(object? selected)
    {
        foreach (var mesh in meshes.Children.OfType<MeshGeometryModel3D>())
            mesh.Material = ReferenceEquals(mesh.Tag, selected) ? selectedMaterial : normalMaterial;
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        ItemPicked = null;
        RenderingFailed = null;
        ClearScene();
        ReleaseGraphics();
    }

    private void ViewportSizeChanged(object sender, SizeChangedEventArgs e) => FitWhenReady();

    // Meshes and layout can become ready in either order, so both call this.
    private void FitWhenReady()
    {
        if (disposed || !fitRequested) return;
        if (UserMovedCamera())
        {
            // The user chose a view while waiting; a late fit would snap away from it.
            FinishFraming();
            return;
        }
        if (sceneBounds.IsEmpty || ActualWidth <= 0 || ActualHeight <= 0) return;
        // Both Helix's projection and CameraFit use the vertical field of view. ViewerChecks
        // compares the result with Helix's own projection matrix.
        bool fitted = CameraFit.TryFit(sceneBounds, camera.LookDirection, basis.Up,
            camera.FieldOfView, ActualWidth / ActualHeight, camera.NearPlaneDistance,
            camera.FarPlaneDistance, out var position, out var look, out var up);
        // Leave the request open when the bounds are unusable, so a later valid load can fit.
        if (!fitted) return;
        SetView(position, look, up);
        FinishFraming();
    }

    private void FinishFraming()
    {
        fitRequested = false;
        settled = true;
    }

    // Comparing the camera covers every way Helix can move it: mouse, wheel, touch, keyboard
    // and the view cube. Nothing else changes the placeholder.
    private bool UserMovedCamera() =>
        camera.Position != ToPoint(placeholder.Position)
        || camera.LookDirection != ToVector(placeholder.Look)
        || camera.UpDirection != ToVector(placeholder.Up);

    private PerspectiveCamera CreateCamera() => new()
    {
        Position = new Point3D() + basis.Direction(right: 20, up: 12, forward: -20),
        LookDirection = basis.Direction(right: -20, up: -8, forward: 20),
        UpDirection = basis.Up,
        NearPlaneDistance = NearPlane,
        FarPlaneDistance = FarPlane
    };

    private void SetView(Point3D position, Vector3D look, Vector3D up)
    {
        camera.Position = position;
        camera.LookDirection = look;
        camera.UpDirection = up;
    }

    private static StudioCamera Snapshot(PerspectiveCamera source) => new(
        [source.Position.X, source.Position.Y, source.Position.Z],
        [source.LookDirection.X, source.LookDirection.Y, source.LookDirection.Z],
        [source.UpDirection.X, source.UpDirection.Y, source.UpDirection.Z]);

    private static Point3D ToPoint(double[] values) => new(values[0], values[1], values[2]);

    private static Vector3D ToVector(double[] values) => new(values[0], values[1], values[2]);

    // Helix measures geometry as soon as it is attached and throws if the result is not finite,
    // so such a mesh must be left out before that. The comparison is also false for NaN.
    private static bool HasUsablePositions(MeshGeometry3D geometry) =>
        geometry.Positions is null || geometry.Positions.All(position =>
            Math.Abs(position.X) <= LargestCoordinate
            && Math.Abs(position.Y) <= LargestCoordinate
            && Math.Abs(position.Z) <= LargestCoordinate);

    // Measures only the attached meshes. The viewport's own bounds include the 40-unit grid.
    private static Rect3D MeasureBounds(IEnumerable<ViewerMesh> scene)
    {
        var minimum = new Vector3(float.PositiveInfinity);
        var maximum = new Vector3(float.NegativeInfinity);
        bool found = false;
        foreach (var item in scene)
        {
            if (item.Geometry.Positions is null) continue;
            foreach (var position in item.Geometry.Positions)
            {
                minimum = Vector3.Min(minimum, position);
                maximum = Vector3.Max(maximum, position);
                found = true;
            }
        }
        if (!found) return Rect3D.Empty;
        // Subtract as doubles so that large coordinates keep their precision.
        return new Rect3D(minimum.X, minimum.Y, minimum.Z, (double)maximum.X - minimum.X,
            (double)maximum.Y - minimum.Y, (double)maximum.Z - minimum.Z);
    }

    private LineGeometryModel3D CreateGrid()
    {
        var grid = new LineBuilder();
        for (int offset = -20; offset <= 20; offset++)
        {
            grid.AddLine(GridPoint(offset, -20), GridPoint(offset, 20));
            grid.AddLine(GridPoint(-20, offset), GridPoint(20, offset));
        }
        return new LineGeometryModel3D
        {
            Geometry = grid.ToLineGeometry3D(),
            Color = Colors.DimGray,
            Thickness = 0.5,
            IsHitTestVisible = false
        };
    }

    private Vector3 GridPoint(double right, double forward)
    {
        var point = basis.Direction(right, up: 0, forward);
        return new Vector3((float)point.X, (float)point.Y, (float)point.Z);
    }

    private void ClearScene()
    {
        meshes.Children.Clear();
        sceneBounds = Rect3D.Empty;
    }

    private void RenderExceptionOccurred(object? sender, RelayExceptionEventArgs e)
    {
        e.Handled = true;
        // Rendering is still on the call stack, so release its resources afterwards.
        Dispatcher.InvokeAsync(() => FailRendering(e.Exception));
    }

    private void FailRendering(Exception error)
    {
        if (disposed || renderingFailed) return;
        renderingFailed = true;
        ClearScene();
        ViewportFrame.Child = new TextBlock
        {
            Text = "The 3D view is unavailable. Mesh objects are still listed on the left.",
            Foreground = Brushes.White,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(20)
        };
        ReleaseGraphics();
        RenderingFailed?.Invoke(error);
    }

    private void ReleaseGraphics()
    {
        if (viewport is not null)
        {
            viewport.RenderExceptionOccurred -= RenderExceptionOccurred;
            if (ReferenceEquals(ViewportFrame.Child, viewport)) ViewportFrame.Child = null;
            viewport.Dispose();
            viewport = null;
        }
        effects?.Dispose();
        effects = null;
    }
}
