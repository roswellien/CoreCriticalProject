using System.IO;
using System.Numerics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;
using HelixToolkit;
using HelixToolkit.Geometry;
using HelixToolkit.Maths;
using HelixToolkit.SharpDX;
using HelixToolkit.Wpf.SharpDX;
using DiffuseMaterial = HelixToolkit.Wpf.SharpDX.DiffuseMaterial;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;
using OrthographicCamera = HelixToolkit.Wpf.SharpDX.OrthographicCamera;
using PerspectiveCamera = HelixToolkit.Wpf.SharpDX.PerspectiveCamera;
using ProjectionCamera = HelixToolkit.Wpf.SharpDX.ProjectionCamera;

namespace CoreCriticalModStudio.Viewer;

/// <summary>One thing shown on the map. Key is the editor's own object for it.</summary>
public sealed record MapViewItem(object Key, string Type, Vector3 Position, double YawDegrees,
    System.Windows.Media.Color Colour, bool Selected, double? Radius = null);

/// <summary>
/// Where the pointer is: the ground under it, the item it is on, and the part of the original
/// map whose surface it meets first, when that part is shown.
/// </summary>
public sealed record MapPointer(
    Vector3? Ground, object? Item, ModifierKeys Modifiers, MapOriginalPart? Original);

/// <summary>
/// The 3D view of a map: ground, mission map picture, objects, and top, free and isometric
/// cameras. The editor owns the project and decides what a click means. Creating the control uses
/// no graphics device; <see cref="Start"/> does.
/// </summary>
public sealed class MapViewport : ContentControl, IDisposable
{
    private const double NearPlane = 1;
    private const double FarPlane = 30000;
    private const double PickDistancePixels = 12;
    private const double PlainGridSize = 4000;

    // The same speed as the 3D view's own turning.
    private const double TurnDegreesPerUnit = 0.5;
    private const int RingSegments = 64;

    private static readonly PhongMaterial PlainGround = new()
    {
        DiffuseColor = new Color4(0.42f, 0.46f, 0.38f, 1), SpecularColor = new Color4(0, 0, 0, 1)
    };

    // Neutral blue-grey and brown-grey, so that both differ from the placed objects' light
    // grey, green, blue, red, gold, purple and orange.
    private static readonly Color4 CertainPartColour = new(0.45f, 0.50f, 0.56f, 1);
    private static readonly Color4 UncertainPartColour = new(0.56f, 0.48f, 0.40f, 1);

    // Floors are drawn a little higher, so that they don't flicker with ground at the same
    // height. The heights in the ground stay exact; only the drawing lifts them.
    private const float FloorDrawLift = 0.05f;

    private readonly GroupModel3D ground = new() { IsHitTestVisible = false };
    private readonly GroupModel3D originalParts = new() { IsHitTestVisible = false };
    private readonly GroupModel3D picture = new() { IsHitTestVisible = false };
    private readonly GroupModel3D objects = new() { IsHitTestVisible = false };
    private readonly GroupModel3D overlay = new() { IsHitTestVisible = false };
    private readonly GroupModel3D ghost = new() { IsHitTestVisible = false };
    private readonly GroupModel3D brush = new() { IsHitTestVisible = false };
    private readonly Dictionary<string, PhongMaterial> groundMaterials = [];
    private readonly TopMostGroup3D raised = new() { EnableTopMost = false };
    private readonly AmbientLight3D ambient = new();
    private readonly DirectionalLight3D sun = new();
    private readonly Dictionary<string, MeshGeometry3D> shapes = new(StringComparer.Ordinal);
    private readonly Dictionary<MapViewMode, MapCameraPose> lastPoses = [];
    private readonly List<GroundPart> groundParts = [];

    private Viewport3DX? viewport;
    private DefaultEffectsManager? effects;
    private MapData? data;
    private MapGround? terrain;
    // One ground of all the original parts, for the pointer's part and for PartAbove.
    private MapGround? parts;
    private IReadOnlyList<MapViewItem> items = [];
    private MapViewMode mode = MapViewMode.Top;
    private MapLight? light;
    private bool showPictureInTop;
    private bool showPictureInOthers;
    private bool showOriginalParts = true;
    private bool renderingFailed;
    private bool disposed;

    // The isometric view while the author turns it: where the drag began, and around what.
    private (double X, MapCameraPose Pose, Point3D Middle)? turning;

    public MapViewport()
    {
        Focusable = true;
        HorizontalContentAlignment = HorizontalAlignment.Stretch;
        VerticalContentAlignment = VerticalAlignment.Stretch;
        raised.Children.Add(objects);
        raised.Children.Add(overlay);
        raised.Children.Add(ghost);
        raised.Children.Add(brush);
        SizeChanged += (_, _) => ShowPose(CurrentOrFittedPose());
    }

    // The triangles of the ground that share one texture, and their corners in that mesh.
    private sealed record GroundPart(MeshGeometryModel3D Model, int[] Corners);

    public event Action<MapPointer>? PointerMoved;
    public event Action<MapPointer>? PointerPressed;
    public event Action<MapPointer>? PointerReleased;

    /// <summary>Raised once if the 3D view cannot start or stops working.</summary>
    public event Action<Exception>? RenderingFailed;

    public MapViewMode Mode => mode;
    public MapGround? Ground => terrain;
    public bool HasFailed => renderingFailed;

    /// <summary>Why the mission map picture can't be shown although it is on, or null.</summary>
    public string? PictureProblem { get; private set; }

    /// <summary>
    /// Whether this view shows the mission map picture. The top view and the other two remember
    /// their own choice. It starts off, because the picture covers the ground.
    /// </summary>
    public bool ShowPicture
    {
        get => mode == MapViewMode.Top ? showPictureInTop : showPictureInOthers;
        set
        {
            if (mode == MapViewMode.Top) showPictureInTop = value;
            else showPictureInOthers = value;
            PlacePicture();
        }
    }

    /// <summary>
    /// Whether the game's own buildings and floors are drawn. It only hides and shows their
    /// group: hidden floors still count as ground, for the pointer and for the objects'
    /// heights.
    /// </summary>
    public bool ShowOriginalParts
    {
        get => showOriginalParts;
        set
        {
            showOriginalParts = value;
            originalParts.IsRendering = value;
        }
    }

    /// <summary>
    /// The first original part that a line straight up from 0.5 m above the place meets, or
    /// null when no part is above it.
    /// </summary>
    public MapOriginalPart? PartAbove(Vector3 position)
    {
        if (parts is null || data is null) return null;
        var origin = position with { Y = position.Y + 0.5f };
        return parts.FirstTriangleHit(origin, Vector3.UnitY) is { } hit
            ? data.Original.PartOf(hit.Triangle)
            : null;
    }

    /// <summary>Makes the renderer. A check replaces it to draw without a graphics card.</summary>
    internal static Func<DefaultEffectsManager> CreateEffects { get; set; } = () => new();

    public void Start()
    {
        if (disposed || renderingFailed || viewport is not null) return;
        try
        {
            // Assign each owned object before configuring it, so a failure can release it.
            effects = CreateEffects();
            viewport = new Viewport3DX();
            viewport.RenderExceptionOccurred += (_, e) =>
            {
                e.Handled = true;
                // Rendering is still on the call stack, so release its resources afterwards.
                Dispatcher.InvokeAsync(() => FailRendering(e.Exception));
            };
            viewport.EffectsManager = effects;
            viewport.ModelUpDirection = new Vector3D(0, 1, 0);
            viewport.BackgroundColor = ViewerTheme.Background;
            viewport.ShowViewCube = false;
            viewport.UseDefaultGestures = false;
            var topLevel = new Element3D[]
            {
                ambient, sun, ground, picture, originalParts, raised
            };
            foreach (var item in topLevel) viewport.Items.Add(item);
            viewport.PreviewMouseRightButtonDown += (_, e) =>
            {
                if (mode != MapViewMode.Isometric) return;
                e.Handled = true;
                // Both buttons share the mouse capture, so a turn would end a stroke or a drag.
                if (e.LeftButton == MouseButtonState.Pressed) return;
                Focus();
                // Without the capture, letting go outside the view would go unnoticed.
                if (viewport.CaptureMouse()) BeginTurn(e.GetPosition(viewport).X);
            };
            viewport.PreviewMouseRightButtonUp += (_, _) => EndTurn();
            viewport.LostMouseCapture += (_, _) => turning = null;
            viewport.PreviewMouseMove += (_, e) =>
            {
                if (e.RightButton == MouseButtonState.Pressed) TurnTo(e.GetPosition(viewport).X);
                else EndTurn();
            };
            viewport.MouseMove += (_, e) => PointerMoved?.Invoke(PointerAt(e.GetPosition(viewport)));
            viewport.PreviewMouseLeftButtonDown += (_, e) =>
            {
                if (IgnoreWhileTurning(e)) return;
                Focus();
                // The button can be let go outside the view, which must end a stroke or a drag too.
                viewport.CaptureMouse();
                PointerPressed?.Invoke(PointerAt(e.GetPosition(viewport)));
            };
            viewport.PreviewMouseLeftButtonUp += (_, e) =>
            {
                if (IgnoreWhileTurning(e)) return;
                PointerReleased?.Invoke(PointerAt(e.GetPosition(viewport)));
                viewport.ReleaseMouseCapture();
            };
            // Another window can take the mouse away in the middle of a stroke. After a normal
            // release this comes as well, and then there is nothing left to end.
            viewport.LostMouseCapture += (_, e) =>
                PointerReleased?.Invoke(PointerAt(e.GetPosition(viewport)));
            Content = viewport;
            ApplyMode();
        }
        catch (Exception error) { FailRendering(error); }
    }

    /// <summary>Frees the graphics device and keeps the scene and the cameras.</summary>
    public void Stop()
    {
        if (viewport is null) return;
        RememberPose();
        // Detach what is kept, because disposing the viewport disposes the items still in it.
        viewport.Items.Clear();
        ReleaseGraphics();
    }

    /// <summary>Shows another base operation, or the plain grid when there is no data.</summary>
    public void ShowMap(MapData? shown)
    {
        if (disposed) return;
        EndTurn();
        data = shown;
        // The floors go into the ground too, so objects and the pointer can stand on them.
        terrain = shown is null
            ? null
            : new MapGround(shown.Terrain.Mesh, shown.Original.FloorMesh());
        // One ground of all the original parts. The parts never move, so sculpting the ground
        // doesn't build this again.
        parts = shown is null ? null : new MapGround(shown.Original.Mesh);
        shapes.Clear();
        groundMaterials.Clear();
        lastPoses.Clear();
        BuildGround();
        BuildOriginalParts();
        PlacePicture();
        ShowItems([]);
        ShowPose(CurrentOrFittedPose());
    }

    /// <summary>
    /// Shows other ground of the same base, such as sculpted ground. The camera and the objects
    /// stay as they are.
    /// </summary>
    public void ShowTerrain(MapTerrain shown)
    {
        if (data is null) return;
        data = data with { Terrain = shown };
        // The floors stay in the ground; only the terrain's heights changed.
        terrain = new MapGround(shown.Mesh, data.Original.FloorMesh());
        BuildGround();
        // The picture lies above the highest hill, which can be a new one.
        PlacePicture();
    }

    /// <summary>Shows a ring of a brush's size on the ground, or nothing.</summary>
    public void ShowBrush(Vector3? middle, double radius)
    {
        brush.Children.Clear();
        if (middle is not { } place || disposed || renderingFailed) return;
        brush.Children.Add(CreateRing(place, radius, Colors.Cyan));
    }

    /// <summary>Shows changed heights after <see cref="MapGround.SetHeight"/>.</summary>
    public void RefreshGround()
    {
        if (terrain is null || data is null) return;
        var normals = VertexNormals();
        foreach (var part in groundParts)
        {
            var geometry = (MeshGeometry3D)part.Model.Geometry!;
            for (int corner = 0; corner < part.Corners.Length; corner++)
            {
                geometry.Positions![corner] = terrain.Vertices[part.Corners[corner]];
                geometry.Normals![corner] = normals[part.Corners[corner]];
            }
            geometry.UpdateVertices();
            geometry.UpdateBounds();
        }
    }

    public void ShowItems(IReadOnlyList<MapViewItem> shown)
    {
        items = shown;
        objects.Children.Clear();
        overlay.Children.Clear();
        if (disposed || renderingFailed) return;
        foreach (var item in shown)
        {
            var colour = item.Selected ? Colors.Orange : item.Colour;
            objects.Children.Add(new MeshGeometryModel3D
            {
                Geometry = ShapeFor(item.Type),
                Material = new PhongMaterial
                {
                    DiffuseColor = colour.ToColor4(), SpecularColor = new Color4(0, 0, 0, 1),
                    // A little light of its own keeps the shaded side readable.
                    EmissiveColor = new Color4(colour.R / 1020f, colour.G / 1020f,
                        colour.B / 1020f, 1)
                },
                Transform = PlacementOf(item)
            });
            if (item.Radius is { } radius)
                overlay.Children.Add(CreateRing(item.Position, radius, colour));
        }
        // A building is less than a pixel wide when the whole map shows, so each item also gets a
        // dot that keeps its size on the screen.
        foreach (var group in shown.GroupBy(item => item.Selected ? Colors.Orange : item.Colour))
        {
            overlay.Children.Add(new PointGeometryModel3D
            {
                Geometry = new PointGeometry3D
                {
                    Positions = new Vector3Collection(group.Select(item => item.Position))
                },
                Color = group.Key, Size = new Size(9, 9), Figure = PointFigure.Ellipse
            });
        }
    }

    /// <summary>Shows where the next object would go, or nothing.</summary>
    public void ShowGhost(MapViewItem? item)
    {
        ghost.Children.Clear();
        if (item is null || disposed || renderingFailed) return;
        ghost.Children.Add(new MeshGeometryModel3D
        {
            Geometry = ShapeFor(item.Type), Transform = PlacementOf(item), IsTransparent = true,
            Material = new PhongMaterial
            {
                DiffuseColor = new Color4(item.Colour.R / 255f, item.Colour.G / 255f,
                    item.Colour.B / 255f, 0.5f)
            }
        });
    }

    /// <summary>Joins points with a line, for the route from the start to each nav point.</summary>
    public void ShowRoute(IReadOnlyList<Vector3> points)
    {
        if (disposed || renderingFailed || points.Count < 2) return;
        var line = new LineBuilder();
        for (int index = 1; index < points.Count; index++)
            line.AddLine(points[index - 1], points[index]);
        overlay.Children.Add(new LineGeometryModel3D
        {
            Geometry = line.ToLineGeometry3D(), Color = Colors.Gold, Thickness = 1.5
        });
    }

    /// <summary>
    /// Starts turning the isometric view around the middle of what it shows. Only the pointer's
    /// way across the window counts, so the tilt can't change.
    /// </summary>
    internal void BeginTurn(double pointerX)
    {
        if (mode != MapViewMode.Isometric) return;
        var pose = CurrentPose;
        turning = (pointerX, pose, MiddleOf(pose));
    }

    internal void TurnTo(double pointerX)
    {
        if (turning is not { } start) return;
        // From the pose at the start of the drag, so that rounding can't add up.
        ShowPose(MapCamera.Turn(
            start.Pose, start.Middle, (start.X - pointerX) * TurnDegreesPerUnit));
    }

    // The left button edits the map, which must not happen in the middle of a turn.
    private bool IgnoreWhileTurning(MouseButtonEventArgs e)
    {
        if (turning is null) return false;
        e.Handled = true;
        return true;
    }

    internal void EndTurn()
    {
        if (turning is null) return;
        turning = null;
        viewport?.ReleaseMouseCapture();
    }

    // Where the middle line of sight meets the ground, or sea level beside the map.
    private Point3D MiddleOf(MapCameraPose pose)
    {
        var origin = new Vector3(
            (float)pose.Position.X, (float)pose.Position.Y, (float)pose.Position.Z);
        var direction = Vector3.Normalize(
            new Vector3((float)pose.Look.X, (float)pose.Look.Y, (float)pose.Look.Z));
        var middle = terrain?.FirstHit(origin, direction) ?? HitPlainGrid(origin, direction);
        return middle is { } hit
            ? new Point3D(hit.X, hit.Y, hit.Z) : pose.Position + pose.Look;
    }

    public void SetMode(MapViewMode next)
    {
        if (disposed || next == mode) return;
        EndTurn();
        RememberPose();
        mode = next;
        PlacePicture();
        ApplyMode();
    }

    /// <summary>
    /// Shows a map's own light in the 3D and isometric views. Null, and the top view, have an even
    /// light in which everything can be seen.
    /// </summary>
    public void SetLight(MapLight? shown)
    {
        light = shown;
        ApplyLight();
    }

    // A turn starts from the camera it began with, so moving the camera has to end the turn.
    public void FitMap()
    {
        EndTurn();
        ShowPose(FittedPose());
    }

    public void LookAt(Vector3 target, double size)
    {
        EndTurn();
        ShowPose(MapCamera.Aim(
            CurrentOrFittedPose(), new Point3D(target.X, target.Y, target.Z), size, mode));
    }

    /// <summary>The camera to save with the project.</summary>
    public MapCameraPose CurrentPose => CurrentOrFittedPose();

    public void Restore(MapViewMode savedMode, MapCameraPose pose)
    {
        if (disposed) return;
        EndTurn();
        mode = savedMode;
        lastPoses[savedMode] = WithLockedTilt(pose);
        PlacePicture();
        ApplyMode();
    }

    /// <summary>
    /// The item nearest to a point on the screen: one whose dot is close, or else one whose shape
    /// the pointer is on.
    /// </summary>
    internal static object? ItemAt(IEnumerable<MapViewItem> shown, Point pointer,
        Func<Vector3, Point?> toScreen, Func<MapViewItem, double> radiusInPixels)
    {
        object? nearest = null;
        double nearestScore = double.PositiveInfinity;
        foreach (var item in shown)
        {
            if (toScreen(item.Position) is not { } screen) continue;
            double distance = (screen - pointer).Length;
            double reach = Math.Max(PickDistancePixels, radiusInPixels(item));
            // Compared with its own size, so a small object in front of a large one can be picked.
            double score = distance / reach;
            if (distance <= reach && score < nearestScore) (nearest, nearestScore) = (item.Key, score);
        }
        return nearest;
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        PointerMoved = null;
        PointerPressed = null;
        PointerReleased = null;
        RenderingFailed = null;
        ReleaseGraphics();
        foreach (var group in new[] { ground, picture, originalParts, objects, overlay })
            group.Children.Clear();
        groundParts.Clear();
        shapes.Clear();
        data = null;
        terrain = null;
        parts = null;
        items = [];
    }

    internal MapPointer PointerAt(Point position)
    {
        if (ActualWidth <= 0 || ActualHeight <= 0)
            return new MapPointer(null, null, Keyboard.Modifiers, null);
        var (origin, direction) = MapCamera.RayThrough(
            CurrentPose, mode, position, new Size(ActualWidth, ActualHeight));
        var hit = terrain is null
            ? HitPlainGrid(origin, direction) : terrain.FirstHit(origin, direction);
        var item = ItemAt(items, position, ToScreen, ShownRadius);
        return new MapPointer(hit, item, Keyboard.Modifiers, OriginalAt(origin, direction, hit));
    }

    // The part whose surface the pointer meets first, when the parts are shown and that part is
    // not behind the ground the pointer otherwise meets.
    private MapOriginalPart? OriginalAt(Vector3 origin, Vector3 direction, Vector3? hit)
    {
        if (!showOriginalParts || parts is null || data is null) return null;
        if (parts.FirstTriangleHit(origin, direction) is not { } partHit) return null;
        // The part counts when the pointer meets it at or before the ground, so a floor that
        // is the ground itself is named too.
        var part = data.Original.PartOf(partHit.Triangle);
        // A floor is drawn this much higher than it is, so it can show through ground that lies
        // just above it. The pointer then names what the picture shows.
        float allowance = part is { IsFloor: true } ? FloorDrawLift : 0;
        if (hit is { } ground
            && Vector3.Distance(origin, partHit.Point)
                > Vector3.Distance(origin, ground) + allowance)
            return null;
        return part;
    }

    private static Vector3? HitPlainGrid(Vector3 origin, Vector3 direction)
    {
        if (Math.Abs(direction.Y) < 1e-6) return null;
        float distance = -origin.Y / direction.Y;
        return distance >= 0 ? origin + direction * distance : null;
    }

    private Point? ToScreen(Vector3 position) => MapCamera.ToScreen(CurrentPose, mode,
        new Point3D(position.X, position.Y, position.Z), new Size(ActualWidth, ActualHeight));

    private double ShownRadius(MapViewItem item)
    {
        var bounds = ShapeFor(item.Type).Bound;
        float radius = Math.Max(bounds.Width, bounds.Depth) / 2;
        double metres = MapCamera.MetresPerUnit(CurrentPose, mode,
            new Point3D(item.Position.X, item.Position.Y, item.Position.Z),
            new Size(ActualWidth, ActualHeight));
        return metres > 0 ? radius / metres : 0;
    }

    private void ApplyMode()
    {
        raised.EnableTopMost = mode == MapViewMode.Top;
        ApplyLight();
        if (viewport is null) return;
        // The library's own turning also tilts, so only the 3D view uses it.
        bool isFree = mode == MapViewMode.Free;
        viewport.IsRotationEnabled = viewport.IsTouchRotateEnabled = isFree;
        viewport.InputBindings.Clear();
        if (mode != MapViewMode.Isometric)
        {
            viewport.InputBindings.Add(new MouseBinding(
                isFree ? ViewportCommands.Rotate : ViewportCommands.Pan,
                new MouseGesture(MouseAction.RightClick)));
        }
        viewport.InputBindings.Add(new MouseBinding(
            ViewportCommands.Pan, new MouseGesture(MouseAction.MiddleClick)));
        viewport.Camera = mode == MapViewMode.Free
            ? new PerspectiveCamera { FieldOfView = MapCamera.FieldOfView }
            : new OrthographicCamera();
        ShowPose(lastPoses.TryGetValue(mode, out var pose) ? pose : FittedPose());
    }

    private void ApplyLight()
    {
        if (disposed) return;
        var own = mode == MapViewMode.Top ? null : light;
        ambient.Color = own is null ? Colors.DimGray : ToColour(own.Ambient);
        sun.Color = own is null ? Colors.White : ToColour(own.Sun);
        // The light shines from the sun to the ground.
        sun.Direction = own is null ? new Vector3D(-1, -2, -1)
            : new Vector3D(-own.ToSun.X, -own.ToSun.Y, -own.ToSun.Z);
        if (viewport is not null)
            viewport.BackgroundColor = own is null ? ViewerTheme.Background : ToColour(own.Sky);
    }

    private static System.Windows.Media.Color ToColour(double[] parts) =>
        System.Windows.Media.Color.FromRgb((byte)Math.Round(parts[0] * 255),
            (byte)Math.Round(parts[1] * 255), (byte)Math.Round(parts[2] * 255));

    private void RememberPose() => lastPoses[mode] = CurrentOrFittedPose();

    private MapCameraPose CurrentOrFittedPose()
    {
        if (viewport?.Camera is ProjectionCamera camera && camera.LookDirection.Length > 0
            && lastPoses.ContainsKey(mode))
        {
            double width = camera is OrthographicCamera orthographic ? orthographic.Width : 0;
            return new MapCameraPose(
                camera.Position, camera.LookDirection, camera.UpDirection, width);
        }
        return lastPoses.TryGetValue(mode, out var pose) ? pose : FittedPose();
    }

    private MapCameraPose FittedPose()
    {
        double half = PlainGridSize / 2;
        var area = data?.Terrain.Area ?? new MapArea(-half, half, -half, half);
        return MapCamera.Fit(mode, area, 0, ActualHeight > 0 ? ActualWidth / ActualHeight : 1,
            data?.Recon.IsNorthPositiveZ ?? true);
    }

    // An older project can hold an isometric view that was tilted by hand.
    private MapCameraPose WithLockedTilt(MapCameraPose pose) =>
        mode == MapViewMode.Isometric ? MapCamera.LockIsometricTilt(pose) : pose;

    private void ShowPose(MapCameraPose pose)
    {
        pose = WithLockedTilt(pose);
        // Before the control has a size, a fitted view would be wrong and then be remembered.
        if (ActualWidth > 0 && ActualHeight > 0) lastPoses[mode] = pose;
        if (viewport?.Camera is not ProjectionCamera camera) return;
        camera.Position = pose.Position;
        camera.LookDirection = pose.Look;
        camera.UpDirection = pose.Up;
        camera.NearPlaneDistance = NearPlane;
        camera.FarPlaneDistance = FarPlane;
        if (camera is OrthographicCamera orthographic) orthographic.Width = pose.Width;
    }

    private void BuildGround()
    {
        ground.Children.Clear();
        groundParts.Clear();
        if (disposed || renderingFailed) return;
        if (data is null || terrain is null)
        {
            ground.Children.Add(CreatePlainGrid());
            return;
        }
        var normals = VertexNormals();
        var source = data.Terrain;
        var byTexture = Enumerable.Range(0, source.Mesh.Triangles.Length / 3)
            .GroupBy(triangle => source.TriangleTextures[triangle]);
        foreach (var group in byTexture)
        {
            var corners = group.SelectMany(triangle => new[]
            {
                source.Mesh.Triangles[triangle * 3], source.Mesh.Triangles[triangle * 3 + 1],
                source.Mesh.Triangles[triangle * 3 + 2]
            }).ToArray();
            var coordinates = group.SelectMany(triangle =>
                source.TriangleTextureCoordinates[triangle] ?? new Vector2[3]);
            var geometry = new MeshGeometry3D
            {
                Positions = new Vector3Collection(corners.Select(corner => terrain.Vertices[corner])),
                Normals = new Vector3Collection(corners.Select(corner => normals[corner])),
                TextureCoordinates = new Vector2Collection(coordinates),
                Indices = new IntCollection(Enumerable.Range(0, corners.Length))
            };
            var model = new MeshGeometryModel3D
            {
                Geometry = geometry, Material = GroundMaterial(group.Key),
                // The game also shows some ground from behind, such as the inside of a tunnel.
                CullMode = SharpDX.Direct3D11.CullMode.None
            };
            groundParts.Add(new GroundPart(model, corners));
            ground.Children.Add(model);
        }
    }

    /// <summary>What is drawn of the original parts.</summary>
    internal IEnumerable<MeshGeometryModel3D> OriginalPartModels =>
        originalParts.Children.OfType<MeshGeometryModel3D>();

    // Built in ShowMap only, so that a sculpt stroke doesn't build the parts again.
    private void BuildOriginalParts()
    {
        originalParts.Children.Clear();
        originalParts.IsRendering = showOriginalParts;
        if (disposed || renderingFailed || data is null) return;
        var original = data.Original;
        if (original.Parts.Count == 0) return;
        // Each scenery vertex belongs to one part only, so lifting the floors' vertices can't
        // touch a building's corners.
        var vertices = (Vector3[])original.Mesh.Vertices.Clone();
        var isLifted = new bool[vertices.Length];
        foreach (var part in original.Parts)
        {
            if (!part.IsFloor) continue;
            int first = part.FirstTriangle * 3;
            int last = (part.FirstTriangle + part.TriangleCount) * 3;
            for (int corner = first; corner < last; corner++)
            {
                int vertex = original.Mesh.Triangles[corner];
                // Triangles share vertices, and each vertex is lifted once.
                if (isLifted[vertex]) continue;
                isLifted[vertex] = true;
                var point = vertices[vertex];
                vertices[vertex] = new Vector3(point.X, point.Y + FloorDrawLift, point.Z);
            }
        }
        // Two models at most: the certain parts and the uncertain ones, each in its own colour.
        foreach (var group in original.Parts.GroupBy(part => part.IsUncertain))
        {
            var triangles = group.SelectMany(part => Enumerable.Range(
                    part.FirstTriangle * 3, part.TriangleCount * 3)
                .Select(corner => original.Mesh.Triangles[corner])).ToArray();
            var colour = group.Key ? UncertainPartColour : CertainPartColour;
            originalParts.Children.Add(new MeshGeometryModel3D
            {
                Geometry = ToGeometry(new MapMesh(vertices, triangles)),
                Material = new PhongMaterial
                {
                    DiffuseColor = colour,
                    // As for the placed objects: a wall that faces away from the sun would
                    // otherwise be pure black.
                    EmissiveColor = new Color4(
                        colour.Red / 4, colour.Green / 4, colour.Blue / 4, 1),
                    SpecularColor = new Color4(0, 0, 0, 1)
                },
                CullMode = SharpDX.Direct3D11.CullMode.None
            });
        }
    }

    private PhongMaterial GroundMaterial(string? texture)
    {
        var file = texture is null ? null : data!.TextureFile(texture);
        if (file is null) return PlainGround;
        // Sculpting builds the ground again after each stroke, with the same textures.
        if (groundMaterials.TryGetValue(file, out var known)) return known;
        return groundMaterials[file] = new PhongMaterial
        {
            DiffuseColor = new Color4(1, 1, 1, 1), SpecularColor = new Color4(0, 0, 0, 1),
            DiffuseMap = ImageTexture.Create(File.ReadAllBytes(file))
        };
    }

    private Vector3[] VertexNormals()
    {
        var normals = new Vector3[terrain!.Vertices.Count];
        var triangles = data!.Terrain.Mesh.Triangles;
        for (int first = 0; first < triangles.Length; first += 3)
        {
            int a = triangles[first], b = triangles[first + 1], c = triangles[first + 2];
            var normal = Vector3.Cross(terrain.Vertices[b] - terrain.Vertices[a],
                terrain.Vertices[c] - terrain.Vertices[a]);
            // Ground faces up whichever way its corners are listed.
            if (normal.Y < 0) normal = -normal;
            normals[a] += normal;
            normals[b] += normal;
            normals[c] += normal;
        }
        for (int index = 0; index < normals.Length; index++)
            normals[index] = normals[index].LengthSquared() > 0
                ? Vector3.Normalize(normals[index]) : Vector3.UnitY;
        return normals;
    }

    // The picture is read again for each view, and its file can be gone or damaged by then.
    private void PlacePicture()
    {
        picture.Children.Clear();
        PictureProblem = null;
        if (disposed || renderingFailed || data is null || !ShowPicture) return;
        try { AddPicture(data.Recon); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException
            or NotSupportedException or FileFormatException or ArgumentException)
        {
            PictureProblem = "The mission map picture can't be shown: " + error.Message;
        }
    }

    private void AddPicture(MapRecon recon)
    {
        var image = new BitmapImage();
        using (var stream = File.OpenRead(recon.ImageFile))
        {
            image.BeginInit();
            image.CacheOption = BitmapCacheOption.OnLoad;
            image.StreamSource = stream;
            image.EndInit();
        }
        // Above every hill, so none can cover it in the top view. The objects are drawn over it.
        double height = mode == MapViewMode.Top
            ? terrain!.Vertices.Max(vertex => vertex.Y) + 10 : 0;
        var corners = MapCamera.ReconCorners(
            recon, image.PixelWidth, image.PixelHeight, height);
        picture.Children.Add(new MeshGeometryModel3D
        {
            Geometry = new MeshGeometry3D
            {
                Positions = new Vector3Collection(corners.Select(ToVector)),
                Normals = new Vector3Collection(Enumerable.Repeat(Vector3.UnitY, 4)),
                TextureCoordinates = new Vector2Collection(
                    [new(0, 0), new(1, 0), new(1, 1), new(0, 1)]),
                Indices = new IntCollection([0, 2, 1, 0, 3, 2])
            },
            Material = new DiffuseMaterial
            {
                DiffuseColor = new Color4(1, 1, 1, 0.5f), EnableUnLit = true,
                DiffuseMap = ImageTexture.Create(File.ReadAllBytes(recon.ImageFile))
            },
            IsTransparent = true, CullMode = SharpDX.Direct3D11.CullMode.None
        });
        // The edge shows where the original mission's area ends.
        var edge = new LineBuilder();
        for (int index = 0; index < corners.Length; index++)
        {
            var next = corners[(index + 1) % corners.Length];
            edge.AddLine(ToVector(corners[index]), ToVector(next));
        }
        picture.Children.Add(new LineGeometryModel3D
        {
            Geometry = edge.ToLineGeometry3D(), Color = Colors.White, Thickness = 1
        });
    }

    private static Vector3 ToVector(Point3D point) =>
        new((float)point.X, (float)point.Y, (float)point.Z);

    private MeshGeometry3D ShapeFor(string type)
    {
        if (shapes.TryGetValue(type, out var known)) return known;
        return shapes[type] = data is not null && data.ObjectShapes.TryGetValue(type, out var mesh)
            ? ToGeometry(mesh) : MarkerFor(type);
    }

    private static MeshGeometry3D ToGeometry(MapMesh mesh)
    {
        var positions = mesh.Triangles.Select(corner => mesh.Vertices[corner]).ToArray();
        var normals = new Vector3[positions.Length];
        for (int first = 0; first < positions.Length; first += 3)
        {
            var normal = Vector3.Cross(positions[first + 1] - positions[first],
                positions[first + 2] - positions[first]);
            normal = normal.LengthSquared() > 0 ? Vector3.Normalize(normal) : Vector3.UnitY;
            normals[first] = normals[first + 1] = normals[first + 2] = normal;
        }
        return new MeshGeometry3D
        {
            Positions = new Vector3Collection(positions), Normals = new Vector3Collection(normals),
            Indices = new IntCollection(Enumerable.Range(0, positions.Length))
        };
    }

    // Shapes for what has no model in the prepared data. They are as tall as a mech, about 12 m.
    private static MeshGeometry3D MarkerFor(string type)
    {
        var builder = new MeshBuilder();
        if (type == "spawn")
        {
            builder.AddCone(new Vector3(0, 12, 0), new Vector3(0, -1, 0), 5, 0, 12, true, true, 24);
            builder.AddArrow(new Vector3(0, 1, 0), new Vector3(0, 1, -14), 1.5f);
        }
        else if (type == "nav")
        {
            builder.AddCylinder(Vector3.Zero, new Vector3(0, 14, 0), 0.5f, 12);
            builder.AddSphere(new Vector3(0, 16, 0), 3);
        }
        else if (type.StartsWith("trig_", StringComparison.Ordinal))
            builder.AddOctahedron(new Vector3(0, 6, 0), Vector3.UnitX, Vector3.UnitY, 6, 10);
        else if (type.StartsWith("mech_", StringComparison.Ordinal))
        {
            builder.AddBox(new Vector3(0, 8, 0), 7, 7, 5);
            builder.AddBox(new Vector3(-2, 2, 0), 2, 4, 2);
            builder.AddBox(new Vector3(2, 2, 0), 2, 4, 2);
        }
        else builder.AddBox(new Vector3(0, 4, 0), 8, 8, 8);
        return builder.ToMeshGeometry3D();
    }

    private static MatrixTransform3D PlacementOf(MapViewItem item)
    {
        var matrix = Matrix3D.Identity;
        matrix.Rotate(new System.Windows.Media.Media3D.Quaternion(
            new Vector3D(0, 1, 0), item.YawDegrees));
        matrix.Translate(new Vector3D(item.Position.X, item.Position.Y, item.Position.Z));
        return new MatrixTransform3D(matrix);
    }

    private LineGeometryModel3D CreateRing(
        Vector3 centre, double radius, System.Windows.Media.Color colour)
    {
        var points = Enumerable.Range(0, RingSegments + 1).Select(step =>
        {
            double angle = step * 2 * Math.PI / RingSegments;
            double x = centre.X + Math.Cos(angle) * radius, z = centre.Z + Math.Sin(angle) * radius;
            // Just above the ground, so the ring follows hills without sinking into them.
            double y = (terrain?.HeightAt(x, z) ?? centre.Y) + 0.5;
            return new Vector3((float)x, (float)y, (float)z);
        }).ToArray();
        var line = new LineBuilder();
        for (int index = 1; index < points.Length; index++)
            line.AddLine(points[index - 1], points[index]);
        return new LineGeometryModel3D
        {
            Geometry = line.ToLineGeometry3D(), Color = colour, Thickness = 1.5
        };
    }

    private static LineGeometryModel3D CreatePlainGrid()
    {
        const int step = 100;
        int half = (int)PlainGridSize / 2;
        var grid = new LineBuilder();
        for (int offset = -half; offset <= half; offset += step)
        {
            grid.AddLine(new Vector3(offset, 0, -half), new Vector3(offset, 0, half));
            grid.AddLine(new Vector3(-half, 0, offset), new Vector3(half, 0, offset));
        }
        return new LineGeometryModel3D
        {
            Geometry = grid.ToLineGeometry3D(), Color = Colors.DimGray, Thickness = 0.5
        };
    }

    private void FailRendering(Exception error)
    {
        if (disposed || renderingFailed) return;
        renderingFailed = true;
        ReleaseGraphics();
        Content = new TextBlock
        {
            Text = "The 3D view is unavailable. The rest of the Map section still works.",
            Foreground = Brushes.White, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(20)
        };
        RenderingFailed?.Invoke(error);
    }

    private void ReleaseGraphics()
    {
        if (viewport is not null)
        {
            Content = null;
            viewport.Dispose();
            viewport = null;
        }
        effects?.Dispose();
        effects = null;
    }
}
