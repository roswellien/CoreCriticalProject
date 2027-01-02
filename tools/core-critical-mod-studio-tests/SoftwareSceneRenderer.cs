using System.Numerics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using CoreCriticalModStudio.Viewer;

/// <summary>
/// Draws the scene and camera that a StudioViewport holds, without a graphics card. Checks use it
/// for pictures of a window that is never shown; the program itself draws with Direct3D.
/// </summary>
internal static class SoftwareSceneRenderer
{
    private static readonly Color Background = Color.FromRgb(24, 27, 30);
    private static readonly Color Unselected = Color.FromRgb(190, 190, 190);
    private static readonly Color Selected = Color.FromRgb(255, 150, 30);

    private sealed record View(Vector3 Eye, Vector3 Right, Vector3 Up, Vector3 Forward,
        float Scale, int Width, int Height)
    {
        /// <summary>Screen X and Y in pixels, and the distance in front of the camera.</summary>
        public Vector3 Project(Vector3 point)
        {
            var offset = point - Eye;
            float depth = Vector3.Dot(offset, Forward);
            return new Vector3(
                Width / 2f + Vector3.Dot(offset, Right) / depth * Scale,
                Height / 2f - Vector3.Dot(offset, Up) / depth * Scale, depth);
        }
    }

    /// <summary>Puts a drawing of the current scene where the Direct3D view normally is.</summary>
    public static void ShowIn(StudioViewport viewport)
    {
        int width = (int)viewport.ActualWidth;
        int height = (int)viewport.ActualHeight;
        viewport.ViewportFrame.Child = new Image
        {
            Source = Draw(viewport, width, height), Stretch = Stretch.Fill
        };
        viewport.UpdateLayout();
    }

    private static BitmapSource Draw(StudioViewport viewport, int width, int height)
    {
        // Drawing at twice the size and letting WPF shrink it smooths the edges.
        const int detail = 2;
        var view = ReadView(viewport, width * detail, height * detail);
        var pixels = new byte[view.Width * view.Height * 4];
        var depths = new float[view.Width * view.Height];
        Array.Fill(depths, float.PositiveInfinity);
        for (int pixel = 0; pixel < depths.Length; pixel++) SetPixel(pixels, pixel, Background, 1);

        foreach (var mesh in viewport.ShownMeshes)
        {
            bool isSelected = ReferenceEquals(mesh.Item, viewport.SelectedItem);
            var colour = isSelected ? Selected : mesh.Color ?? Unselected;
            var positions = mesh.Geometry.Positions!;
            var indices = mesh.Geometry.Indices!;
            for (int corner = 0; corner + 2 < indices.Count; corner += 3)
                FillTriangle(view, pixels, depths, colour, positions[indices[corner]],
                    positions[indices[corner + 1]], positions[indices[corner + 2]]);
        }
        if (viewport.ShownSkeleton is { } skeleton)
        {
            foreach (var (from, to) in skeleton.Bones) DrawLine(view, pixels, from, to);
            foreach (var joint in skeleton.Joints) DrawDot(view, pixels, view.Project(joint), 5);
        }
        return BitmapSource.Create(
            view.Width, view.Height, 96, 96, PixelFormats.Bgra32, null, pixels, view.Width * 4);
    }

    private static View ReadView(StudioViewport viewport, int width, int height)
    {
        var camera = viewport.Camera;
        var forward = Vector3.Normalize(new Vector3((float)camera.LookDirection.X,
            (float)camera.LookDirection.Y, (float)camera.LookDirection.Z));
        var up = new Vector3((float)camera.UpDirection.X,
            (float)camera.UpDirection.Y, (float)camera.UpDirection.Z);
        // The viewer is right-handed, so right is forward x up. Swapping them would mirror the
        // mech.
        var right = Vector3.Normalize(Vector3.Cross(forward, up));
        var eye = new Vector3(
            (float)camera.Position.X, (float)camera.Position.Y, (float)camera.Position.Z);
        double halfAngle = camera.FieldOfView * Math.PI / 360;
        return new View(eye, right, Vector3.Cross(right, forward), forward,
            (float)(height / 2.0 / Math.Tan(halfAngle)), width, height);
    }

    private static void FillTriangle(View view, byte[] pixels, float[] depths, Color colour,
        Vector3 first, Vector3 second, Vector3 third)
    {
        var normal = Vector3.Cross(second - first, third - first);
        if (normal.LengthSquared() == 0) return;
        normal = Vector3.Normalize(normal);
        // Faces that point away are left out, so a model with its faces inside out looks wrong
        // here.
        if (Vector3.Dot(normal, first - view.Eye) >= 0) return;
        var a = view.Project(first);
        var b = view.Project(second);
        var c = view.Project(third);
        if (a.Z <= 0.01f || b.Z <= 0.01f || c.Z <= 0.01f) return;

        float area = Edge(a, b, c.X, c.Y);
        if (area == 0) return;
        var light = Vector3.Normalize(-view.Forward + view.Up * 0.8f - view.Right * 0.5f);
        float brightness = 0.25f + 0.75f * Math.Max(0, Vector3.Dot(normal, light));
        int left = Math.Max(0, (int)MathF.Floor(Math.Min(a.X, Math.Min(b.X, c.X))));
        int right = Math.Min(view.Width - 1, (int)MathF.Ceiling(Math.Max(a.X, Math.Max(b.X, c.X))));
        int top = Math.Max(0, (int)MathF.Floor(Math.Min(a.Y, Math.Min(b.Y, c.Y))));
        int bottom = Math.Min(
            view.Height - 1, (int)MathF.Ceiling(Math.Max(a.Y, Math.Max(b.Y, c.Y))));
        for (int y = top; y <= bottom; y++)
        {
            for (int x = left; x <= right; x++)
            {
                float shareA = Edge(b, c, x + 0.5f, y + 0.5f) / area;
                float shareB = Edge(c, a, x + 0.5f, y + 0.5f) / area;
                float shareC = 1 - shareA - shareB;
                if (shareA < 0 || shareB < 0 || shareC < 0) continue;
                float depth = 1 / (shareA / a.Z + shareB / b.Z + shareC / c.Z);
                int pixel = y * view.Width + x;
                if (depth >= depths[pixel]) continue;
                depths[pixel] = depth;
                SetPixel(pixels, pixel, colour, brightness);
            }
        }
    }

    private static float Edge(Vector3 from, Vector3 to, float x, float y) =>
        (to.X - from.X) * (y - from.Y) - (to.Y - from.Y) * (x - from.X);

    private static void DrawLine(View view, byte[] pixels, Vector3 from, Vector3 to)
    {
        var start = view.Project(from);
        var end = view.Project(to);
        int steps = (int)Math.Clamp(Vector3.Distance(start, end), 1, 10_000);
        for (int step = 0; step <= steps; step++)
            DrawDot(view, pixels, Vector3.Lerp(start, end, step / (float)steps), 1);
    }

    // Joints are drawn over everything, as the program does.
    private static void DrawDot(View view, byte[] pixels, Vector3 centre, int radius)
    {
        if (centre.Z <= 0) return;
        for (int y = (int)centre.Y - radius; y <= (int)centre.Y + radius; y++)
            for (int x = (int)centre.X - radius; x <= (int)centre.X + radius; x++)
                if (x >= 0 && y >= 0 && x < view.Width && y < view.Height)
                    SetPixel(pixels, y * view.Width + x, Colors.White, 1);
    }

    private static void SetPixel(byte[] pixels, int pixel, Color colour, float brightness)
    {
        pixels[pixel * 4] = (byte)(colour.B * brightness);
        pixels[pixel * 4 + 1] = (byte)(colour.G * brightness);
        pixels[pixel * 4 + 2] = (byte)(colour.R * brightness);
        pixels[pixel * 4 + 3] = 255;
    }
}
