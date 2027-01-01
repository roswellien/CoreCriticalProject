using System.IO;
using System.Numerics;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using CoreCriticalModStudio.Viewer;
using HelixToolkit.SharpDX;
using HelixToolkit.Wpf.SharpDX;

/// <summary>
/// Draws the map view into memory with the software renderer, so a surface that the viewer silently
/// leaves out is noticed on a computer without a graphics card too.
/// </summary>
internal static class MapDrawingChecks
{
    private const int PictureSize = 200;

    public static Task RunLeavingAsync(Application application, string folder)
    {
        var view = new MapViewport();
        return WithViewAsync(application, view, view, async () =>
        {
            view.ShowMap(MapViewChecks.SlopeData(folder));
            int before = await GroundPixelsAsync(view);
            // The Map section does this when another section is chosen and when it is chosen again.
            view.Stop();
            view.Start();
            RequireSameGround(before, await GroundPixelsAsync(view), "leaving the section");
            CheckTurningWithMouse(view);
        });
    }

    // No check holds a real mouse button. This looks at how the view is wired instead, and sends
    // the move that comes when the button went up without the view noticing.
    private static void CheckTurningWithMouse(MapViewport view)
    {
        var viewport = (Viewport3DX)view.Content;
        view.SetMode(MapViewMode.Isometric);
        bool hasRightButton = viewport.InputBindings.OfType<MouseBinding>().Any(binding =>
            binding.Gesture is MouseGesture { MouseAction: MouseAction.RightClick });
        if (hasRightButton || viewport.IsRotationEnabled || viewport.IsTouchRotateEnabled
            || viewport.UseDefaultGestures || viewport.ShowViewCube)
            throw new Exception("The library can turn the isometric view, and so tilt it.");
        view.BeginTurn(0);
        view.TurnTo(40);
        var turned = view.CurrentPose;
        viewport.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0)
        {
            RoutedEvent = Mouse.PreviewMouseMoveEvent
        });
        view.TurnTo(300);
        if (view.CurrentPose != turned)
            throw new Exception("The view goes on turning with no button held.");
        view.SetMode(MapViewMode.Top);
    }

    /// <summary>A stroke with the brush shows the sculpted ground, and then the checked one.</summary>
    public static Task RunStrokeAsync(Application application, string folder)
    {
        var data = MapViewChecks.SlopeData(Path.Combine(folder, "data"));
        var section = new MapSection();
        section.MapView.LoadGround = (_, _, _) => Task.FromResult(data);
        section.TerrainPanel.CheckGround = (_, _) =>
            Task.FromResult((new MapTerrainCheck("", 1, [], []), data.Terrain));
        var view = section.MapView.View;
        return WithViewAsync(application, section, view, async () =>
        {
            await section.UseProjectAsync(MapProject.Create(Path.Combine(folder, "map"),
                MapProject.NewDocument("slope", "Slope", "c1")));
            section.LoadBaseInView();
            int before = await GroundPixelsAsync(view);
            // No real button is down, and the panel would end the stroke.
            section.TerrainPanel.IsButtonHeld = () => true;
            section.TerrainPanel.Press(new Vector3(90, 45, 10));
            section.TerrainPanel.Paint(0.1);
            int during = await GroundPixelsAsync(view);
            section.TerrainPanel.Release();
            await section.TerrainPanel.LastCheck!;
            RequireSameGround(before, during, "starting a stroke");
            RequireSameGround(before, await GroundPixelsAsync(view), "a stroke");

            // Another window takes the mouse away, and no event says that the button went up.
            section.TerrainPanel.Press(new Vector3(90, 45, 10));
            ((UIElement)view.Content).RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0)
            {
                RoutedEvent = Mouse.LostMouseCaptureEvent
            });
            if (section.TerrainPanel.IsPainting)
                throw new Exception("A stroke goes on after the view lost the mouse.");
            await section.TerrainPanel.LastCheck!;
            section.Shutdown();
        });
    }

    private static async Task WithViewAsync(
        Application application, FrameworkElement content, MapViewport view, Func<Task> check)
    {
        var usualEffects = MapViewport.CreateEffects;
        MapViewport.CreateEffects = () => new DefaultEffectsManager(
            new EffectsManagerConfiguration { EnableSoftwareRendering = true });
        // The usual way into WPF is a Direct3D 9 surface, which the software renderer doesn't have.
        var swapChain = new Style(typeof(Viewport3DX));
        swapChain.Setters.Add(new Setter(Viewport3DX.EnableSwapChainRenderingProperty, true));
        application.Resources[typeof(Viewport3DX)] = swapChain;
        var window = new Window
        {
            Content = content, Width = 1000, Height = 700, Left = -20000, Top = -20000,
            WindowStartupLocation = WindowStartupLocation.Manual, ShowActivated = false,
            ShowInTaskbar = false
        };
        try
        {
            window.Show();
            view.Start();
            await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
            await check();
        }
        finally
        {
            window.Close();
            view.Dispose();
            application.Resources.Remove(typeof(Viewport3DX));
            MapViewport.CreateEffects = usualEffects;
        }
    }

    /// <summary>How many pixels of a picture from above show something other than the background.</summary>
    private static async Task<int> GroundPixelsAsync(MapViewport view)
    {
        view.UpdateLayout();
        if (view.HasFailed || view.Content is not Viewport3DX viewport)
            throw new InvalidOperationException("The map view doesn't draw.");
        // The renderer starts with the first frames of the window, and gives no picture before.
        for (int turn = 0; viewport.RenderHost is not { IsRendering: true }; turn++)
        {
            if (turn == 200) throw new TimeoutException("The renderer didn't start.");
            await Task.Delay(50);
        }
        await Task.Delay(300);
        var picture = new FormatConvertedBitmap(
            viewport.RenderBitmap(PictureSize, PictureSize), PixelFormats.Bgra32, null, 0);
        var pixels = new byte[PictureSize * PictureSize * 4];
        picture.CopyPixels(pixels, PictureSize * 4, 0);
        var background = viewport.BackgroundColor;
        int count = 0;
        for (int start = 0; start < pixels.Length; start += 4)
        {
            bool isBackground = pixels[start] == background.B && pixels[start + 1] == background.G
                && pixels[start + 2] == background.R;
            if (!isBackground) count++;
        }
        return count;
    }

    private static void RequireSameGround(int before, int after, string what)
    {
        if (before < PictureSize * PictureSize / 10)
            throw new InvalidOperationException($"The ground wasn't drawn at all ({before} pixels).");
        if (after < before * 0.98)
            throw new InvalidOperationException(
                $"The ground is gone after {what}: {after} of {before} pixels are left.");
    }
}
