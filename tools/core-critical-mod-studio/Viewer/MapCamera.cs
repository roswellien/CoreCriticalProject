using System.Numerics;
using System.Windows;
using System.Windows.Media.Media3D;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Viewer;

/// <summary>Where a camera stands. Width is the metres shown across an orthographic view.</summary>
public sealed record MapCameraPose(Point3D Position, Vector3D Look, Vector3D Up, double Width);

/// <summary>
/// Camera and overlay positions for a map, without a graphics device. Y is up, north is -Z and
/// east is +X, as in the game.
/// </summary>
public static class MapCamera
{
    public const double FieldOfView = 45;
    private const double Margin = 1.05;

    // Higher than any ground, and close enough that depth values stay exact.
    private const double TopHeight = 5000;

    /// <summary>A view that shows the whole area in a window of this width-to-height ratio.</summary>
    public static MapCameraPose Fit(MapViewMode mode, MapArea area, double groundHeight,
        double aspect)
    {
        double width = area.MaxX - area.MinX, depth = area.MaxZ - area.MinZ;
        double usableAspect = aspect > 0 && double.IsFinite(aspect) ? aspect : 1;
        var centre = new Point3D(
            (area.MinX + area.MaxX) / 2, groundHeight, (area.MinZ + area.MaxZ) / 2);
        if (mode == MapViewMode.Top)
        {
            return new MapCameraPose(new Point3D(centre.X, groundHeight + TopHeight, centre.Z),
                new Vector3D(0, -TopHeight, 0), new Vector3D(0, 0, -1),
                Math.Max(width, depth * usableAspect) * Margin);
        }
        // From the south: north stays at the top of the picture, as in the top view.
        var direction = mode == MapViewMode.Isometric
            ? new Vector3D(-1, -0.816, -1) : new Vector3D(0, -0.8, -1);
        direction.Normalize();
        double radius = Math.Sqrt(width * width + depth * depth) / 2 * Margin;
        double halfVertical = FieldOfView / 2 * Math.PI / 180;
        double halfSmallest = Math.Min(halfVertical,
            Math.Atan(Math.Tan(halfVertical) * usableAspect));
        double distance = radius / Math.Sin(halfSmallest);
        return new MapCameraPose(centre - direction * distance, direction * distance,
            new Vector3D(0, 1, 0), 2 * radius * Math.Max(1, usableAspect));
    }

    /// <summary>
    /// The same view direction, aimed at a point with about <paramref name="size"/> metres around
    /// it in the picture.
    /// </summary>
    public static MapCameraPose Aim(MapCameraPose pose, Point3D target, double size)
    {
        var direction = pose.Look;
        direction.Normalize();
        // Far enough to stay above nearby hills when the view is orthographic, where distance
        // doesn't change the size of anything.
        double distance = Math.Max(size * 1.5, 100);
        return pose with
        {
            Position = target - direction * distance, Look = direction * distance, Width = size
        };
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
        double distance = mode == MapViewMode.Free ? (place - pose.Position).Length : 1;
        return 2 * halfWidth * distance / window.Width;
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
        // With a negative scale both sides swap, which turns the picture by 180 degrees.
        double halfWidth = pixelWidth * recon.MetresPerPixel / 2;
        double halfDepth = pixelHeight * recon.MetresPerPixel / 2;
        return
        [
            new(recon.CentreX - halfWidth, height, recon.CentreZ - halfDepth),
            new(recon.CentreX + halfWidth, height, recon.CentreZ - halfDepth),
            new(recon.CentreX + halfWidth, height, recon.CentreZ + halfDepth),
            new(recon.CentreX - halfWidth, height, recon.CentreZ + halfDepth)
        ];
    }
}
