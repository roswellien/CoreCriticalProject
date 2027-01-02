using System.Numerics;
using System.Windows;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Viewer;

/// <summary>Where a camera stands. Width is the metres shown across an orthographic view.</summary>
public sealed record MapCameraPose(Point3D Position, Vector3D Look, Vector3D Up, double Width);

/// <summary>
/// Camera and overlay positions for a map, without a graphics device. Y is up. North
/// is +Z with east at -X, or -Z with east at +X, as <see cref="MapRecon.IsNorthPositiveZ"/> tells.
/// </summary>
public static class MapCamera
{
    public const double FieldOfView = 45;
    private const double Margin = 1.05;

    // Higher than any ground, and close enough that depth values stay exact.
    private const double TopHeight = 5000;

    // A narrow window would need more distance than the view draws. The map's edges are cut there.
    private const double MaxFreeDistance = 25000;

    // How far the isometric view falls for each metre it looks sideways. The author turns this
    // view,
    // but its tilt never changes.
    private static readonly double IsometricDrop = 0.816 / Math.Sqrt(2);

    // Two views within this angle have the same tilt. Saved numbers are rounded.
    private const double SameTiltDegrees = 0.01;

    /// <summary>A view that shows the whole area in a window of this width-to-height ratio.</summary>
    public static MapCameraPose Fit(MapViewMode mode, MapArea area, double groundHeight,
        double aspect, bool isNorthPositiveZ)
    {
        double north = isNorthPositiveZ ? 1 : -1;
        double width = area.MaxX - area.MinX, depth = area.MaxZ - area.MinZ;
        double usableAspect = aspect > 0 && double.IsFinite(aspect) ? aspect : 1;
        var centre = new Point3D(
            (area.MinX + area.MaxX) / 2, groundHeight, (area.MinZ + area.MaxZ) / 2);
        if (mode == MapViewMode.Top)
        {
            return new MapCameraPose(new Point3D(centre.X, groundHeight + TopHeight, centre.Z),
                new Vector3D(0, -TopHeight, 0), new Vector3D(0, 0, north),
                Math.Max(width, depth * usableAspect) * Margin);
        }
        // From the south: north stays at the top of the picture, as in the top view.
        var direction = mode == MapViewMode.Isometric
            ? IsometricLook(new Vector3D(north, 0, north)) : new Vector3D(0, -0.8, north);
        direction.Normalize();
        double radius = Math.Sqrt(width * width + depth * depth) / 2 * Margin;
        double halfVertical = FieldOfView / 2 * Math.PI / 180;
        double halfSmallest = Math.Min(halfVertical,
            Math.Atan(Math.Tan(halfVertical) * usableAspect));
        // Distance doesn't change the size in the isometric view. It only has to clear the hills.
        double distance = mode == MapViewMode.Isometric ? radius + TopHeight
            : Math.Min(radius / Math.Sin(halfSmallest), MaxFreeDistance);
        return new MapCameraPose(centre - direction * distance, direction * distance,
            new Vector3D(0, 1, 0), 2 * radius * Math.Max(1, usableAspect));
    }

    /// <summary>
    /// The same view direction, aimed at a point with about <paramref name="size"/> metres around
    /// it in the picture.
    /// </summary>
    public static MapCameraPose Aim(
        MapCameraPose pose, Point3D target, double size, MapViewMode mode)
    {
        var direction = pose.Look;
        direction.Normalize();
        // Distance changes the size only in the free view. The other two stay above every hill and
        // above the mission map picture.
        double distance = mode == MapViewMode.Free ? Math.Max(size * 1.5, 100) : TopHeight;
        return pose with
        {
            Position = target - direction * distance, Look = direction * distance, Width = size
        };
    }

    /// <summary>
    /// The view with the isometric tilt and without any roll, still turned the same way and aimed
    /// at the same place. A view that already has both stays as it is.
    /// </summary>
    public static MapCameraPose LockIsometricTilt(MapCameraPose pose)
    {
        var up = new Vector3D(0, 1, 0);
        var heading = new Vector3D(pose.Look.X, 0, pose.Look.Z);
        // Straight down has no heading of its own, but the top of the picture shows one.
        if (heading.Length < 1e-6 * pose.Look.Length)
            heading = new Vector3D(pose.Up.X, 0, pose.Up.Z);
        if (heading.Length == 0) heading = new Vector3D(1, 0, 1);
        var look = IsometricLook(heading);
        if (Vector3D.AngleBetween(look, pose.Look) < SameTiltDegrees) return pose with { Up = up };

        var target = pose.Position + pose.Look;
        double distance = Math.Max(pose.Look.Length, TopHeight);
        look *= distance;
        return new MapCameraPose(target - look, look, up, pose.Width);
    }

    /// <summary>
    /// The view after turning around the vertical line through <paramref name="middle"/>. A
    /// positive angle moves what lies in front of the middle to the left.
    /// </summary>
    public static MapCameraPose Turn(MapCameraPose pose, Point3D middle, double degrees)
    {
        var turn = new RotateTransform3D(
            new AxisAngleRotation3D(new Vector3D(0, 1, 0), degrees), middle);
        return pose with
        {
            Position = turn.Transform(pose.Position), Look = turn.Transform(pose.Look)
        };
    }

    private static Vector3D IsometricLook(Vector3D heading)
    {
        heading.Normalize();
        var look = new Vector3D(heading.X, -IsometricDrop, heading.Z);
        look.Normalize();
        return look;
    }

    /// <summary>The line of sight through a point of the window, in world metres.</summary>
    public static (Vector3 Origin, Vector3 Direction) RayThrough(
        MapCameraPose pose, MapViewMode mode, Point point, Size window)
    {
        var (forward, right, up) = Axes(pose);
        // From -1 to 1 across and up the window.
        double across = point.X / window.Width * 2 - 1;
        double upwards = 1 - point.Y / window.Height * 2;
        var (halfWidth, halfHeight) = HalfSizeAtOneMetre(pose, mode, window);
        var sideways = right * (across * halfWidth) + up * (upwards * halfHeight);
        var origin = mode == MapViewMode.Free ? pose.Position : pose.Position + sideways;
        var direction = mode == MapViewMode.Free ? forward + sideways : forward;
        direction.Normalize();
        return (new Vector3((float)origin.X, (float)origin.Y, (float)origin.Z),
            new Vector3((float)direction.X, (float)direction.Y, (float)direction.Z));
    }

    /// <summary>Where a place shows in the window, or null when it is behind the camera.</summary>
    public static Point? ToScreen(
        MapCameraPose pose, MapViewMode mode, Point3D place, Size window)
    {
        var (forward, right, up) = Axes(pose);
        var offset = place - pose.Position;
        double depth = Vector3D.DotProduct(offset, forward);
        if (depth <= 0) return null;
        var (halfWidth, halfHeight) = HalfSizeAtOneMetre(pose, mode, window);
        double scale = mode == MapViewMode.Free ? depth : 1;
        double across = Vector3D.DotProduct(offset, right) / (halfWidth * scale);
        double upwards = Vector3D.DotProduct(offset, up) / (halfHeight * scale);
        return new Point((across + 1) / 2 * window.Width, (1 - upwards) / 2 * window.Height);
    }

    /// <summary>World metres that one unit of the window covers at a place.</summary>
    public static double MetresPerUnit(
        MapCameraPose pose, MapViewMode mode, Point3D place, Size window)
    {
        var (halfWidth, _) = HalfSizeAtOneMetre(pose, mode, window);
        // The same depth as ToScreen uses. The straight distance is longer towards the edges.
        double depth = mode == MapViewMode.Free
            ? Vector3D.DotProduct(place - pose.Position, Axes(pose).Forward) : 1;
        return 2 * halfWidth * depth / window.Width;
    }

    private static (Vector3D Forward, Vector3D Right, Vector3D Up) Axes(MapCameraPose pose)
    {
        var forward = pose.Look;
        forward.Normalize();
        var right = Vector3D.CrossProduct(forward, pose.Up);
        right.Normalize();
        return (forward, right, Vector3D.CrossProduct(right, forward));
    }

    // Half of what the window shows: one metre ahead for the perspective camera, whose field of
    // view is the vertical one, and at any distance for the other two.
    private static (double Width, double Height) HalfSizeAtOneMetre(
        MapCameraPose pose, MapViewMode mode, Size window)
    {
        double aspect = window.Width / window.Height;
        if (mode != MapViewMode.Free) return (pose.Width / 2, pose.Width / 2 / aspect);
        double halfHeight = Math.Tan(FieldOfView / 2 * Math.PI / 180);
        return (halfHeight * aspect, halfHeight);
    }

    /// <summary>
    /// The corners of the mission map picture on the ground, in the picture's own order: top left,
    /// top right, bottom right, bottom left.
    /// </summary>
    public static Point3D[] ReconCorners(MapRecon recon, int pixelWidth, int pixelHeight,
        double height)
    {
        double left = recon.OffsetX, top = recon.OffsetZ;
        double right = left - pixelWidth * recon.MetresPerPixel;
        double bottom = top - pixelHeight * recon.MetresPerPixel;
        return
        [
            new(left, height, top),
            new(right, height, top),
            new(right, height, bottom),
            new(left, height, bottom)
        ];
    }
}
