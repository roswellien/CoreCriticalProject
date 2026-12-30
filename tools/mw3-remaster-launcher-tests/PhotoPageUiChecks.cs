using System.IO;
using System.Reflection;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using MW3RemasterLauncher;
using MW3RemasterLauncher.Core;
using static PhotoLibraryChecks;

/// <summary>The Photo Mode page and its controls window, in the real launcher window.</summary>
internal static class PhotoPageUiChecks
{
    // Program.cs has a local Check, which would otherwise win over the imported one.
    private static void Check(bool condition, string message) =>
        PhotoLibraryChecks.Check(condition, message);

    /// <summary>The photo page in the real launcher window, inside the caller's app.</summary>
    public static void ExecuteUi(App app, string dataRoot) => RunOnDispatcher(app, () =>
    {
        CheckControlsWindowText();
        CheckControlsButton(app, Path.Combine(dataRoot, "controls"));
        CheckFooterButton(Path.Combine(dataRoot, "footer"));
        CheckGallery(Path.Combine(dataRoot, "gallery"));
        CheckManyPhotos(Path.Combine(dataRoot, "many"));
        CheckTallWindow(Path.Combine(dataRoot, "tall"));
        CheckInstantReplayIsKept(Path.Combine(dataRoot, "settings"));
        Console.WriteLine("Photo page WPF checks passed.");
    });

    // The page awaits background work and then changes the window. That only returns to this
    // thread when the caller runs on the dispatcher, as every WPF event handler does.
    private static void RunOnDispatcher(App app, Action body) =>
        app.Dispatcher.Invoke(body, DispatcherPriority.Normal);

    private static void CheckControlsWindowText()
    {
        var guide = PhotoKeyGuide.Resolve(CustomKeys, modularProfileSelected: false,
            runtimeReadsPhotoKeys: true);
        var window = new PhotoControlsWindow(guide);
        var text = TextOf(window);
        window.Close();
        // Every control the page listed before it moved here, with this player's own keys.
        string[] expected =
        [
            $"{guide.PhotoModeKey}: Enter or leave photo mode", "Esc: Leave photo mode",
            "C: Switch free / orbit camera", "H: Toggle HUD and cockpit", "F1: Toggle the key list",
            "W/A/S/D: Fly", "Q/E: Down/up", "Mouse or arrows: Look", "Z/X: Roll",
            "PgUp/PgDn or wheel: Change FOV", "Shift / Ctrl: Fast / slow",
            "+ / -: Change fly speed",
            "R: Reset roll and entry FOV", "Tab or ]: Next target", "[: Previous target",
            $"{guide.ScreenshotKey}: Save a PNG", "screenshots/", "left out of screenshots",
            "Change these keys in Controls", "F10 is reserved"
        ];
        foreach (var line in expected)
            Check(text.Contains(line), "The controls window doesn't say: " + line);
        Check(!text.Contains("F11") && !text.Contains("F9:"),
            "The window names keys that aren't in use");
    }

    // The button reads the saved controls from disk. This checks folder has no runtime beside it,
    // so the window must fall back to the game's own keys and say why.
    private static void CheckControlsButton(App app, string dataRoot)
    {
        var store = new ControlProfiles(dataRoot);
        var controls = store.Load();
        var profile = controls.Profiles[0];
        profile.PhotoHotkeys = CustomKeys;
        controls.ActiveId = profile.Id;
        store.Save(controls);

        var window = OpenPhotoPage(dataRoot);
        try
        {
            var text = "";
            ClickThenUseDialog(app, (Button)window.FindName("BtnPhotoControls"),
                dialog => text = TextOf(dialog));
            Check(text.Contains("F11: Enter") && text.Contains("need a newer MW3-RE runtime"),
                "The button didn't show the keys the game will use: " + text);
        }
        finally { window.Close(); }
    }

    // It once opened a folder in the MechWarrior 3 install, where MW3-RE never saves photos.
    private static void CheckFooterButton(string dataRoot)
    {
        var folder = ScreenshotsFolder(dataRoot, NativeGameRunner.ProfileId);
        WritePhoto(folder, "photo.png", FirstSaved);
        var window = OpenPhotoPage(dataRoot);
        try
        {
            var opened = "";
            typeof(MainWindow).GetField("_photoActions",
                BindingFlags.Instance | BindingFlags.NonPublic)!
                .SetValue(window, new PhotoFileActions { OpenFolder = path => opened = path });
            var button = LogicalButtons(window).Single(item => item.Content is "Screenshots");
            button.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
            Check(opened == folder, "The footer button opened the wrong folder: " + opened);
        }
        finally { window.Close(); }
    }

    private static IEnumerable<Button> LogicalButtons(DependencyObject parent)
    {
        foreach (var child in LogicalTreeHelper.GetChildren(parent).OfType<DependencyObject>())
        {
            if (child is Button button) yield return button;
            foreach (var nested in LogicalButtons(child)) yield return nested;
        }
    }

    private static void CheckGallery(string dataRoot)
    {
        var folder = ScreenshotsFolder(dataRoot, NativeGameRunner.ProfileId);
        string[] paths = [.. Enumerable.Range(0, 4).Select(index =>
            WritePhoto(folder, $"photo-{index}.png", FirstSaved.AddMinutes(-index)))];
        var damaged = Path.Combine(folder, "damaged.png");
        File.WriteAllText(damaged, "authored text");
        File.SetLastWriteTimeUtc(damaged, FirstSaved.AddHours(-1));

        var confirmDelete = false;
        var recycled = new List<string>();
        BitmapSource copied = null!;
        var shown = "";
        var actions = new PhotoFileActions
        {
            ConfirmDelete = _ => confirmDelete,
            Recycle = (path, _) => { recycled.Add(path); File.Delete(path); return true; },
            CopyImage = image => copied = image,
            ShowInFolder = path => shown = path
        };
        var window = OpenPhotoPage(dataRoot, actions);
        try
        {
            var page = new Page(window);
            WaitFor(() => page.Tiles.Count == 5 && page.Tiles.All(tile => tile.IsLoaded),
                "The tiles didn't load");
            Check(page.TilePaths().SequenceEqual([.. paths, damaged]),
                "Tiles are in the wrong order");
            Check(page.Tiles.Select(tile => tile.IsUnreadable).SequenceEqual(
                [false, false, false, false, true]), "Only the damaged photo should be unreadable");

            // A photo the game saves while the page is open.
            var untouchedTile = page.Tiles[0];
            var newest = WritePhoto(folder, "newest.png", FirstSaved.AddMinutes(1));
            WaitFor(() => page.Tiles.Count == 6, "A new photo didn't appear within five seconds");
            Check(page.Tiles[0].Photo.Path == newest && page.Tiles[1] == untouchedTile,
                "A new photo should be first and leave the other tiles alone");

            page.ClickTile(1);
            page.WaitForOpen(position: 2, of: 6);
            Check(page.FullImage.Source is BitmapSource { PixelWidth: PhotoWidth },
                "Not the full image");
            Check(page.Focused == page.Gallery.FindName("Carousel"), "The arrow keys go elsewhere");
            page.Press(Key.Right);
            page.WaitForOpen(position: 3, of: 6);
            page.Press(Key.Left);
            page.Press(Key.Left);
            page.WaitForOpen(position: 1, of: 6);
            Check(!page.Button("BtnPrevious").IsEnabled && page.Button("BtnNext").IsEnabled,
                "Previous should be off at the first photo");
            page.Press(Key.Left);
            page.WaitForOpen(position: 1, of: 6);

            page.Click("BtnCopy");
            Check(copied is { PixelWidth: PhotoWidth, PixelHeight: PhotoHeight },
                "Copied a small image");
            page.Click("BtnShowInFolder");
            Check(shown == newest, "Showed the wrong file in its folder");

            page.Click("BtnDelete");
            Check(recycled.Count == 0 && page.Tiles.Count == 6, "Deleted a photo after a No");
            confirmDelete = true;
            page.Click("BtnDelete");
            Check(recycled.SequenceEqual([newest]), "Deleted the wrong photo");
            page.WaitForOpen(position: 1, of: 5);
            Check(page.Tiles[0] == untouchedTile, "The deleted photo kept its tile");

            // Deleted outside the launcher while it is open.
            File.Delete(paths[0]);
            page.WaitForOpen(position: 1, of: 4);

            foreach (var _ in paths) page.Press(Key.Right);
            WaitFor(() => page.IsVisible("TxtUnreadable"), "The damaged photo didn't say so");
            Check(!page.Button("BtnNext").IsEnabled && !page.Button("BtnCopy").IsEnabled,
                "Next and Copy should be off at an unreadable last photo");
            page.Press(Key.Escape);
            Check(page.IsVisible("TilesView") && !page.IsVisible("Carousel"), "Esc didn't go back");
            Check((page.Focused as Button)?.DataContext == page.Tiles[3],
                "Esc should put the keyboard on the photo just seen");

            page.ClickTile(3);
            page.Click("BtnDelete");
            page.WaitForOpen(position: 3, of: 3);
            page.Click("BtnBack");
            Check(page.IsVisible("TilesView"), "Back didn't go back");

            page.ClickTile(0);
            foreach (var _ in Enumerable.Range(0, 3)) page.Press(Key.Delete);
            Check(!page.IsVisible("Carousel") && page.IsVisible("TxtEmpty"),
                "Deleting the last photo should show the empty page");
            WaitFor(() => page.Text("TxtEmpty").Contains("Press F9"),
                "The empty page names no key");

            CheckNothingRunsOnAnotherTab(window, page, folder);
        }
        finally { window.Close(); }
    }

    private static void CheckNothingRunsOnAnotherTab(MainWindow window, Page page, string folder)
    {
        var timer = (DispatcherTimer)typeof(PhotoGalleryPanel).GetField("_refreshTimer",
            BindingFlags.Instance | BindingFlags.NonPublic)!.GetValue(page.Gallery)!;
        Check(timer.IsEnabled, "The page isn't refreshing");
        ((RadioButton)window.FindName("TabMods")).IsChecked = true;
        Check(!timer.IsEnabled, "The page still reads the disk from another tab");
        WritePhoto(folder, "while-away.png", FirstSaved);
        ((RadioButton)window.FindName("TabPhotoReplay")).IsChecked = true;
        WaitFor(() => page.Tiles.Count == 1, "Coming back didn't list the photos again");
    }

    private static string WriteManyPhotos(string dataRoot, int count)
    {
        var folder = ScreenshotsFolder(dataRoot, NativeGameRunner.ProfileId);
        var source = WritePhoto(folder, "photo-000.png", FirstSaved);
        for (var index = 1; index < count; index++)
        {
            var path = Path.Combine(folder, $"photo-{index:000}.png");
            File.Copy(source, path);
            File.SetLastWriteTimeUtc(path, FirstSaved.AddMinutes(-index));
        }
        return folder;
    }

    // A window that fits every tile never scrolls, so new photos alone must bring more tiles.
    private static void CheckTallWindow(string dataRoot)
    {
        var folder = WriteManyPhotos(dataRoot, 60);
        var window = OpenPhotoPage(dataRoot, size: new Size(3440, 1400));
        try
        {
            var page = new Page(window);
            var scroll = (ScrollViewer)page.Gallery.FindName("TileScroll");
            WaitFor(() => page.Tiles.Count == 60, "The tiles didn't load");
            Pump();
            Check(scroll.ScrollableHeight == 0, "This check needs a window that fits every tile");

            WritePhoto(folder, "newer.png", FirstSaved.AddMinutes(1));
            WaitFor(() => page.Tiles.Count == 61, "A new photo hid the oldest one");

            page.ClickTile(0);
            WritePhoto(folder, "newest.png", FirstSaved.AddMinutes(2));
            page.WaitForOpen(position: 2, of: 62);
            page.Press(Key.Escape);
            Check(page.Tiles.Count == 62, "A photo saved behind the open one hid the oldest one");
        }
        finally { window.Close(); }
    }

    // The page keeps a hidden box for this setting, and saving any setting writes it back.
    private static void CheckInstantReplayIsKept(string dataRoot)
    {
        // Without the data root, SettingsManager would use the player's real settings.
        var saved = new SettingsManager(AppContext.BaseDirectory, dataRoot);
        saved.Current.InstantReplay = true;
        saved.Current.PerformanceMonitor = false;
        saved.Save();

        const BindingFlags hidden = BindingFlags.Instance | BindingFlags.NonPublic;
        var window = OpenPhotoPage(dataRoot);
        try
        {
            typeof(MainWindow).GetMethod("LoadSettingsIntoUi", hidden)!.Invoke(window, null);
            typeof(MainWindow).GetField("_isInitializing", hidden)!.SetValue(window, false);
            ((CheckBox)window.FindName("ChkPerformanceMonitor")).IsChecked = true;
        }
        finally { window.Close(); }

        var reloaded = new SettingsManager(AppContext.BaseDirectory, dataRoot).Current;
        Check(reloaded.PerformanceMonitor, "Changing a setting didn't save it");
        Check(reloaded.InstantReplay, "Saving another setting lost the instant replay setting");
    }

    private static void CheckManyPhotos(string dataRoot)
    {
        const int photoCount = 130;
        WriteManyPhotos(dataRoot, photoCount);
        var window = OpenPhotoPage(dataRoot);
        try
        {
            var page = new Page(window);
            WaitFor(() => page.Tiles.Count > 0, "The tiles didn't load");
            Pump();
            Check(page.Tiles.Count == 60, "Added every tile at once: " + page.Tiles.Count);

            // The arrow keys can go past the tiles added so far.
            page.ClickTile(59);
            page.Press(Key.Right);
            page.Press(Key.Right);
            page.WaitForOpen(position: 62, of: photoCount);
            page.Press(Key.Escape);
            Check(page.Tiles.Count >= 62, "The photo just seen has no tile to go back to");

            var scroll = (ScrollViewer)page.Gallery.FindName("TileScroll");
            WaitFor(() =>
            {
                scroll.ScrollToEnd();
                return page.Tiles.Count == photoCount;
            }, "Scrolling didn't add the rest of the photos");
            // A place in the middle, with the tile at its top: showing that tile again can't
            // bring the page back here by itself.
            const int tileIndex = 64;
            page.TileButton(tileIndex).BringIntoView();
            Pump();
            var tileTop = page.TileButton(tileIndex).TranslatePoint(new Point(), scroll).Y;
            scroll.ScrollToVerticalOffset(scroll.VerticalOffset + tileTop);
            Pump();
            var placeBefore = scroll.VerticalOffset;
            page.ClickTile(tileIndex);
            page.WaitForOpen(position: tileIndex + 1, of: photoCount);
            page.Press(Key.Escape);
            Pump();
            Check(placeBefore > 0 && Math.Abs(scroll.VerticalOffset - placeBefore) < 1,
                "Going back lost the place in the tiles");
        }
        finally { window.Close(); }
    }

    /// <summary>
    /// Save pictures of the page on a data folder to look at, and of the page with no photos.
    /// </summary>
    public static void CapturePage(App app, string dataRoot, string outputFolder) =>
        RunOnDispatcher(app, () => CapturePageOnDispatcher(app, dataRoot, outputFolder));

    private static void CapturePageOnDispatcher(App app, string dataRoot, string outputFolder)
    {
        Directory.CreateDirectory(outputFolder);
        var emptyRoot = Directory.CreateTempSubdirectory("MW3PhotoEmpty-");
        try
        {
            foreach (var size in new[] { new Size(1080, 720), new Size(960, 640) })
            {
                string OutputPath(string name) =>
                    Path.Combine(outputFolder, $"{name}-{size.Width}.png");
                var window = OpenPhotoPage(Path.GetFullPath(dataRoot), size: size);
                try
                {
                    var page = new Page(window);
                    WaitFor(() => page.Tiles.Count > 0 && page.Tiles.All(tile => tile.IsLoaded),
                        "The tiles didn't load", seconds: 60);
                    Capture(window, OutputPath("tiles"));
                    page.ClickTile(0);
                    page.WaitForOpen(position: 1, of: page.Tiles.Count);
                    Capture(window, OutputPath("carousel"));
                    ClickThenUseDialog(app, (Button)window.FindName("BtnPhotoControls"),
                        dialog => Capture(dialog, OutputPath("controls")));
                }
                finally { window.Close(); }

                window = OpenPhotoPage(emptyRoot.FullName, size: size);
                try
                {
                    var page = new Page(window);
                    WaitFor(() => page.Text("TxtEmpty").Contains("Press"), "No empty page text");
                    Capture(window, OutputPath("empty"));
                }
                finally { window.Close(); }
            }
        }
        finally { emptyRoot.Delete(recursive: true); }
    }

    // What a player can see and do on the photo page.
    private sealed class Page(MainWindow window)
    {
        public PhotoGalleryPanel Gallery { get; } =
            (PhotoGalleryPanel)window.FindName("PhotoGallery");
        public ItemCollection TileItems => ((ItemsControl)Gallery.FindName("Tiles")).Items;
        public IReadOnlyList<PhotoTile> Tiles => [.. TileItems.Cast<PhotoTile>()];
        public Image FullImage => (Image)Gallery.FindName("FullImage");
        public Button Button(string name) => (Button)Gallery.FindName(name);
        public string Text(string name) => ((TextBlock)Gallery.FindName(name)).Text;
        public bool IsVisible(string name) => ((UIElement)Gallery.FindName(name)).IsVisible;
        public IInputElement Focused => FocusManager.GetFocusedElement(window);
        public IEnumerable<string> TilePaths() => Tiles.Select(tile => tile.Photo.Path);

        public void Click(string name)
        {
            Check(Button(name).IsEnabled && Button(name).IsVisible, name + " can't be clicked");
            Button(name).RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        }

        public Button TileButton(int index)
        {
            Gallery.UpdateLayout();
            var tiles = (ItemsControl)Gallery.FindName("Tiles");
            var container = tiles.ItemContainerGenerator.ContainerFromIndex(index);
            return (Button)VisualTreeHelper.GetChild(container, 0);
        }

        public void ClickTile(int index) =>
            TileButton(index).RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));

        public void Press(Key key)
        {
            var carousel = (Grid)Gallery.FindName("Carousel");
            Check(carousel.IsVisible, $"Pressed {key} with no photo open");
            carousel.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice,
                PresentationSource.FromVisual(carousel)!, timestamp: 0, key)
            {
                RoutedEvent = Keyboard.PreviewKeyDownEvent
            });
        }

        public void WaitForOpen(int position, int of)
        {
            // Copy is on only once the full image has loaded.
            WaitFor(() => IsVisible("Carousel") && Button("BtnCopy").IsEnabled &&
                Text("TxtPosition").StartsWith($"{position} of {of} "),
                $"Photo {position} of {of} didn't open");
        }
    }

    private static void WaitFor(Func<bool> condition, string failure, int seconds = 5)
    {
        var deadline = DateTime.UtcNow.AddSeconds(seconds);
        while (!condition())
        {
            if (DateTime.UtcNow > deadline) throw new Exception(failure);
            Pump();
            Thread.Sleep(5);
        }
    }

    // Lets WPF do its waiting work: layout, timers and finished background loads.
    private static void Pump()
    {
        var frame = new DispatcherFrame();
        Dispatcher.CurrentDispatcher.BeginInvoke(DispatcherPriority.ApplicationIdle,
            () => frame.Continue = false);
        Dispatcher.PushFrame(frame);
    }

    // Without test actions the page keeps the connection the window itself made.
    private static MainWindow OpenPhotoPage(string dataRoot, PhotoFileActions actions = null,
        Size? size = null)
    {
        var window = new MainWindow(dataRoot)
        {
            ShowActivated = false,
            ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.Manual,
            Left = -10000
        };
        // Leave out startup networking, game discovery and setup dialogs.
        var startup = typeof(MainWindow).GetMethod("MainWindow_Loaded",
            BindingFlags.Instance | BindingFlags.NonPublic)!;
        window.Loaded -= startup.CreateDelegate<RoutedEventHandler>(window);
        if (actions != null)
        {
            ((PhotoGalleryPanel)window.FindName("PhotoGallery")).Connect(dataRoot,
                () => PhotoKeyGuide.Read(new LauncherSettings(), AppContext.BaseDirectory,
                    dataRoot),
                actions);
        }
        if (size is { } wanted) (window.Width, window.Height) = (wanted.Width, wanted.Height);
        window.Show();
        ((RadioButton)window.FindName("TabPhotoReplay")).IsChecked = true;
        window.UpdateLayout();
        return window;
    }

    // ShowDialog blocks, so a timer uses and closes the window from inside it.
    private static void ClickThenUseDialog(App app, Button button, Action<PhotoControlsWindow> use)
    {
        Exception failure = null!;
        var finished = false;
        var deadline = DateTime.UtcNow.AddSeconds(10);
        var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(25) };
        timer.Tick += (_, _) =>
        {
            var dialog = app.Windows.OfType<PhotoControlsWindow>().FirstOrDefault();
            if (dialog == null && DateTime.UtcNow < deadline) return;
            timer.Stop();
            try
            {
                if (dialog == null) throw new Exception("The controls window didn't open");
                Check(!button.IsEnabled, "The button could open a second window");
                use(dialog);
            }
            catch (Exception error) { failure = error; }
            finally
            {
                dialog?.Close();
                finished = true;
            }
        };
        timer.Start();
        button.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        while (!finished || !button.IsEnabled)
        {
            Pump();
            if (failure != null) throw failure;
        }
    }

    private static string TextOf(DependencyObject parent)
    {
        var own = parent is TextBlock block ? block.Text + "\n" : "";
        var children = LogicalTreeHelper.GetChildren(parent).OfType<DependencyObject>();
        return own + string.Concat(children.Select(TextOf));
    }

    private static void Capture(Window window, string path)
    {
        window.UpdateLayout();
        var root = (FrameworkElement)window.Content;
        var picture = new DrawingVisual();
        var bounds = new Rect(0, 0, window.ActualWidth, window.ActualHeight);
        using (var drawing = picture.RenderOpen())
        {
            drawing.DrawRectangle(window.Background, null, bounds);
            var offset = root.TranslatePoint(new Point(), window);
            drawing.DrawRectangle(new VisualBrush(root) { Stretch = Stretch.None }, null,
                new Rect(offset, root.RenderSize));
        }
        var bitmap = new RenderTargetBitmap((int)bounds.Width, (int)bounds.Height, 96, 96,
            PixelFormats.Pbgra32);
        bitmap.Render(picture);
        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(bitmap));
        using var file = File.Create(path);
        encoder.Save(file);
    }
}
