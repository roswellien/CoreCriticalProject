using System.IO;
using System.Runtime.ExceptionServices;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using MW3RemasterLauncher;
using MW3RemasterLauncher.Core;

static class GraphicsSetupUiChecks
{
    public static void RunHeadlights(string root) => RunWithWpfApp(app => ExecuteHeadlights(app, root));

    public static void RunControlsUi(string root) => RunWithWpfApp(app => ExecuteControlsUi(app, root));

    // The default run's UI checks share one application: a process can create only one.
    public static void RunDefaultUi(string headlightsRoot, string controlsRoot, string photoRoot,
        string packFolderRoot) => RunWithWpfApp(app =>
    {
        ExecuteHeadlights(app, headlightsRoot);
        ExecuteControlsUi(app, controlsRoot);
        PhotoPageUiChecks.ExecuteUi(app, photoRoot);
        ServerBrowserChecks.ExecuteUi(app, Path.Combine(photoRoot, "servers"), null);
        PackLibraryChecks.ExecuteFolderUi(packFolderRoot);
        ExecuteModsLayout(Path.Combine(packFolderRoot, "layout"), null);
        ExecuteSettingsTabs(Path.Combine(packFolderRoot, "tabs"), null);
        MoviePlayerChecks.ExecuteUi();
    });

    public static void RunModsLayout(string capturePath) => RunWithWpfApp(app =>
    {
        var root = Directory.CreateTempSubdirectory("ModsLayout-");
        try { ExecuteModsLayout(root.FullName, Path.GetFullPath(capturePath)); }
        finally { root.Delete(recursive: true); }
    });

    private static void ExecuteModsLayout(string root, string capturePath)
    {
        var window = new MainWindow(root)
        {
            ShowActivated = false, ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.Manual, Left = -10000
        };
        // Exercise the real visual tree without startup discovery, networking or setup dialogs.
        var startup = typeof(MainWindow).GetMethod("MainWindow_Loaded",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!;
        window.Loaded -= (RoutedEventHandler)startup.CreateDelegate(typeof(RoutedEventHandler), window);
        var view = (Grid)window.FindName("ViewMods");
        foreach (UIElement sibling in ((Panel)view.Parent).Children)
            sibling.Visibility = Visibility.Collapsed;
        view.Visibility = Visibility.Visible;
        var tab = (RadioButton)window.FindName("TabMods");
        var tabChecked = typeof(MainWindow).GetMethod("Tab_Checked",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!;
        tab.Checked -= (RoutedEventHandler)tabChecked.CreateDelegate(typeof(RoutedEventHandler), window);
        tab.IsChecked = true;
        ((TextBlock)window.FindName("TxtPackFolder")).Text =
            @"C:\Content packs\" + new string('W', 220);
        try
        {
            window.Show();
            foreach (var size in new[] { new Size(1080, 720), new Size(window.MinWidth, window.MinHeight) })
            {
                window.Width = size.Width;
                window.Height = size.Height;
                window.UpdateLayout();
                var viewBounds = view.TransformToAncestor(window).TransformBounds(new Rect(view.RenderSize));
                Check(viewBounds.Left >= 0 && viewBounds.Top >= 0 &&
                    viewBounds.Right <= window.ActualWidth && viewBounds.Bottom <= window.ActualHeight,
                    $"Mods view overflows the window at {size}: {viewBounds}.");
                var topBar = (FrameworkElement)view.Children[0];
                // Keep at least a quarter of the view for packs, including the update controls.
                Console.WriteLine($"Mods layout {size}: view={view.RenderSize}, top bar={topBar.ActualHeight}");
                Check(topBar.ActualHeight > 0 && topBar.ActualHeight < view.ActualHeight * 0.75,
                    $"Mods top bar consumes the pack list at {size}.");
                foreach (var name in new[] { "ListPacks", "BtnInstallPack", "BtnChangePackFolder" })
                {
                    var control = (FrameworkElement)window.FindName(name);
                    var bounds = control.TransformToAncestor(view).TransformBounds(new Rect(control.RenderSize));
                    Check(control.IsVisible && bounds.Width > 0 && bounds.Height > 0 &&
                        bounds.Left >= 0 && bounds.Top >= 0 &&
                        bounds.Right <= view.ActualWidth + 1 && bounds.Bottom <= view.ActualHeight + 1,
                        $"{name} is outside the visible Mods view at {size}: {bounds}.");
                }
                if (capturePath != null && size == new Size(1080, 720))
                {
                    Directory.CreateDirectory(Path.GetDirectoryName(capturePath)!);
                    Capture(window, capturePath);
                }
            }
        }
        finally { window.Close(); }
        Console.WriteLine("Mods WPF layout passed at default and minimum window sizes.");
    }

    /// <summary>Opens every Settings tab, checks what it shows and saves a picture of each.</summary>
    public static void RunSettingsTabs(string captureFolder) => RunWithWpfApp(app =>
    {
        var root = Directory.CreateTempSubdirectory("SettingsTabs-");
        try { ExecuteSettingsTabs(root.FullName, Path.GetFullPath(captureFolder)); }
        finally { root.Delete(recursive: true); }
    });

    /// <summary>Checks every Settings tab; saves pictures only when given a folder for them.</summary>
    private static void ExecuteSettingsTabs(string root, string captureFolder)
    {
        if (captureFolder != null) Directory.CreateDirectory(captureFolder);
        void SavePicture(Window shown, string fileName)
        {
            if (captureFolder != null) Capture(shown, Path.Combine(captureFolder, fileName));
        }
        // app.Run normally does this. Opening the Benchmark tab reads its results in the
        // background and must come back to this thread.
        SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext());
        void LetWindowSettle() => Dispatcher.CurrentDispatcher.Invoke(() => { }, DispatcherPriority.ApplicationIdle);
        var window = new MainWindow(root)
        {
            ShowActivated = false, ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.Manual, Left = -10000
        };
        // Exercise the real visual tree without startup discovery, networking or setup dialogs.
        var startup = typeof(MainWindow).GetMethod("MainWindow_Loaded",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!;
        window.Loaded -= (RoutedEventHandler)startup.CreateDelegate(typeof(RoutedEventHandler), window);
        RadioButton Tab(string name) => (RadioButton)window.FindName(name);
        var nativeTabs = new[] { "Display", "Effects", "Gameplay", "Accessibility" };
        var tabs = new Dictionary<string, string[]>
        {
            ["Display"] = ["ComboWindowMode", "ComboResolution", "ChkVsync", "ChkPerformanceMonitor"],
            ["Graphics"] = ["ComboUpscaler", "ComboUpscaleMode", "ComboUpscaleSharpness",
                "ComboFsrVersion", "ComboAA", "ComboAF", "ComboDrawDist", "ChkDynamicLighting",
                "ChkShadows", "ComboPomQuality", "ComboMechNormalMaps", "ChkLoadCache", "ChkRenderThread"],
            ["Effects"] = ["ChkEnhancedExplosions", "ChkMissileExhaust", "ChkWorldRain", "ChkCanopyDrops",
                "ChkWaterDetail", "ChkCloudDetail"],
            ["Gameplay"] = ["ChkHeadlights", "ChkUpscaledCutscenes",
                "ComboAmmoMultiplier", "ChkCdAudio"],
            ["Accessibility"] = ["ComboNightVisibility", "ChkDaytimeLighting"],
            ["System"] = ["TxtGamePath", "BtnImportMedia", "ChkAutomaticUpdateChecks", "BtnAddToSteam"],
            ["Support"] = ["Open Logs", "Export Report...", "Save Backups...", "ChkAutomaticCrashReports",
                "BtnAiArena"],
            ["Benchmark"] = ["RadioBenchmarkCurrent", "RadioBenchmarkStock", "BtnRunBenchmark"]
        };
        // These two appear only while a benchmark runs or once it has results.
        string[] shownLater = ["BtnCancelBenchmark", "BtnBenchmarkHistory"];
        // Startup, which this check skips, normally fills in the saved choices and then
        // starts accepting changes.
        typeof(MainWindow).GetMethod("LoadSettingsIntoUi",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!.Invoke(window, null);
        typeof(MainWindow).GetField("_isInitializing",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!.SetValue(window, false);
        try
        {
            window.Show();
            Tab("TabSettings").IsChecked = true;
            var scroll = (ScrollViewer)window.FindName("SettingsScroll");
            var originalPanel = (Panel)window.FindName("PanelD7vkGraphics");
            var originalControls = LogicalChildren<Control>(originalPanel).ToHashSet();
            var settings = LogicalChildren<Control>(scroll)
                .Where(control => control is CheckBox or ComboBox or RadioButton or Button or TextBox)
                .Where(control => !originalControls.Contains(control) && !shownLater.Contains(control.Name))
                // First-run setup's tabs, which this page replaces with its own.
                .Where(control => !(control is RadioButton && control.Name.StartsWith("Tab", StringComparison.Ordinal)))
                .ToList();
            var timesShown = settings.ToDictionary(control => control, _ => 0);

            foreach (var (tabName, expected) in tabs)
            {
                Tab("SettingsTab" + tabName).IsChecked = true;
                // Resizing before the new tab is laid out would keep the previous tab's height.
                LetWindowSettle();
                foreach (var size in new[] { new Size(1080, 1250), new Size(window.MinWidth, window.MinHeight) })
                {
                    window.Width = size.Width;
                    window.Height = size.Height;
                    LetWindowSettle();
                    SavePicture(window, $"{tabName.ToLowerInvariant()}-{(int)size.Width}.png");
                }
                foreach (var control in settings.Where(control => control.IsVisible)) timesShown[control]++;
                foreach (var name in expected)
                    Check(settings.Any(control => IsCalled(control, name) && control.IsVisible),
                        $"{name} is not shown on the {tabName} tab.");
                foreach (var control in settings.Where(control => control.IsVisible))
                    Check(IsInsideParents(control, scroll),
                        $"{control.Name} is cut off on the {tabName} tab.");
                Check(scroll.ScrollableWidth == 0 && scroll.ActualHeight > window.MinHeight / 3,
                    $"The {tabName} tab leaves too little room for its settings at the smallest window size.");
                Console.WriteLine($"{tabName}: {settings.Count(control => control.IsVisible)} controls, " +
                    $"{scroll.ExtentHeight / scroll.ViewportHeight:0.0} screens at the smallest window size");
                if (tabName == "Graphics" || nativeTabs.Contains(tabName))
                    CheckChoicesAreSaved(window, settings.Where(control => control.IsVisible));
            }
            // Tabs must all fit on one row at the smallest window size.
            var tabRow = (WrapPanel)window.FindName("SettingsTabs");
            Check(tabRow.ActualHeight < Tab("SettingsTabDisplay").ActualHeight * 1.5,
                "The Settings tabs wrap onto a second row at the smallest window size.");
            foreach (var (control, count) in timesShown)
                Check(count == 1, $"Setting '{control.Name}{(control as ContentControl)?.Content}' is on {count} tabs instead of one.");

            // The original game has only its own graphics settings.
            Tab("SettingsTabAccessibility").IsChecked = true;
            Tab("RadioGfxD7vk").IsChecked = true;
            LetWindowSettle();
            Check(originalPanel.IsVisible && Tab("SettingsTabGraphics").IsChecked == true &&
                nativeTabs.All(name => !Tab("SettingsTab" + name).IsVisible) &&
                !((FrameworkElement)window.FindName("PanelRemasterGraphics")).IsVisible,
                "Choosing the original game did not lead to its own graphics settings.");
            SavePicture(window, "original-game.png");
            foreach (var name in new[] { "ComboD7vkResolution", "ComboD7vkAA", "ComboD7vkAF", "ChkD7vkAiTextures" })
                Check(((UIElement)window.FindName(name)).IsVisible, $"{name} is not shown for the original game.");
            Tab("SettingsTabSupport").IsChecked = true;
            Check(((UIElement)window.FindName("BtnAiArena")).IsVisible,
                "AI Arena cannot be opened while the original game is selected.");
            Tab("SettingsTabSystem").IsChecked = true;
            Check(!originalPanel.IsVisible, "The original game's graphics settings also showed on the System tab.");
            Tab("SettingsTabGraphics").IsChecked = true;
            Tab("RadioGfxRemaster").IsChecked = true;
            window.UpdateLayout();
            Check(!originalPanel.IsVisible && nativeTabs.All(name => Tab("SettingsTab" + name).IsVisible) &&
                settings.Single(control => control.Name == "ComboAA").IsVisible,
                "Returning to MW3-RE did not bring its settings tabs back.");
        }
        finally { window.Close(); }

        // First-run setup hosts the panel alone, with the panel's own tabs.
        var panel = new GraphicsPreferencesPanel();
        var host = new Window
        {
            Width = 640, Height = 980, Content = panel, ShowActivated = false, ShowInTaskbar = false, Left = -10000
        };
        try
        {
            host.Show();
            foreach (var (tabName, sampleControl) in new[] { ("Accessibility", "ComboNightVisibility"),
                ("Gameplay", "ChkHeadlights"), ("Effects", "ChkWorldRain"), ("Graphics", "ComboAA"),
                ("Display", "ComboResolution") })
            {
                ((RadioButton)panel.FindName("Tab" + tabName)).IsChecked = true;
                host.UpdateLayout();
                Check(((UIElement)panel.FindName(sampleControl)).IsVisible,
                    $"First-run setup's {tabName} tab does not show {sampleControl}.");
                Check(new[] { "Display", "Graphics", "Effects", "Gameplay", "Accessibility" }
                    .Count(name => ((UIElement)panel.FindName("Section" + name)).IsVisible) == 1,
                    $"First-run setup's {tabName} tab shows more than one group.");
            }
        }
        finally { host.Close(); }
        Console.WriteLine("Settings tabs passed: every setting is on exactly one tab.");
    }

    /// <summary>Matches a control by its name or, for a button without one, by its text.</summary>
    private static bool IsCalled(Control control, string name) =>
        control.Name == name || (control as ContentControl)?.Content as string == name;

    /// <summary>Changes each choice in turn, then puts it back. The saved settings must follow.</summary>
    private static void CheckChoicesAreSaved(MainWindow window, IEnumerable<Control> choices)
    {
        var manager = (SettingsManager)typeof(MainWindow).GetField("_settingsMgr",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!.GetValue(window)!;
        string SavedSettings() => System.Text.Json.JsonSerializer.Serialize(manager.Current);
        foreach (var control in choices.Where(control => control.IsEnabled).ToList())
        {
            var before = SavedSettings();
            if (control is CheckBox box)
            {
                var original = box.IsChecked;
                box.IsChecked = original != true;
                Check(SavedSettings() != before, $"Changing {control.Name} did not change the saved settings.");
                box.IsChecked = original;
            }
            else if (control is ComboBox list && list.Items.Count > 1)
            {
                var original = list.SelectedIndex;
                list.SelectedIndex = original == 0 ? 1 : 0;
                Check(SavedSettings() != before, $"Changing {control.Name} did not change the saved settings.");
                list.SelectedIndex = original;
            }
        }
    }

    /// <summary>True when no container between the control and <paramref name="page"/> cuts it off.</summary>
    private static bool IsInsideParents(FrameworkElement control, ScrollViewer page)
    {
        for (var parent = VisualTreeHelper.GetParent(control) as FrameworkElement;
             parent != null && parent is not ScrollContentPresenter && parent != page;
             parent = VisualTreeHelper.GetParent(parent) as FrameworkElement)
        {
            var bounds = control.TransformToAncestor(parent).TransformBounds(new Rect(control.RenderSize));
            if (bounds.Bottom > parent.ActualHeight + 1 || bounds.Right > parent.ActualWidth + 1) return false;
        }
        return true;
    }

    internal static void RunWithWpfApp(Action<App> body)
    {
        ExceptionDispatchInfo failure = null!;
        var thread = new Thread(() =>
        {
            try
            {
                var app = new App(false);
                // Keep shutdown explicit even when a failed check leaves a window open.
                app.ShutdownMode = ShutdownMode.OnExplicitShutdown;
                app.InitializeComponent();
                body(app);
                app.Shutdown();
            }
            // Let the STA exit without closing windows that may have unsaved changes.
            catch (Exception error) { failure = ExceptionDispatchInfo.Capture(error); }
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        thread.Join();
        failure?.Throw();
    }

    private static void ExecuteHeadlights(App app, string root)
    {
        root = Path.GetFullPath(root);
        Directory.CreateDirectory(root);
        var panel = new GraphicsPreferencesPanel();
        var window = new Window
        {
            Title = "Headlight graphics check", Width = 520, Height = 980,
            Content = panel, ShowActivated = false, Left = -10000
        };
        window.Show();
        try
        {
            panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true });
            var vsync = (CheckBox)panel.FindName("ChkVsync");
            Check(vsync.IsChecked == false && !panel.Read().Vsync, "VSync must default off in Display.");
            vsync.IsChecked = true;
            Check(panel.Read().Vsync, "VSync checkbox did not reach graphics preferences.");
            panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true, Vsync = true });
            Check(vsync.IsChecked == true, "Saved VSync choice did not load in Display.");
            var cutscenes = (CheckBox)panel.FindName("ChkUpscaledCutscenes");
            Check(cutscenes.IsChecked == true && panel.Read().UpscaledCutscenes, "Upscaled cutscenes must default on.");
            cutscenes.IsChecked = false;
            Check(!panel.Read().UpscaledCutscenes, "Upscaled cutscenes checkbox did not reach graphics preferences.");
            panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true, UpscaledCutscenes = false });
            Check(cutscenes.IsChecked == false, "Saved Upscaled cutscenes choice did not load.");
            var mechNormals = (ComboBox)panel.FindName("ComboMechNormalMaps");
            panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true });
            Check(panel.Read().MechNormalMaps == "light", "Mech normal maps must default to Light (2x).");
            panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true, MechNormalMaps = "ultra" });
            Check((mechNormals.SelectedItem as ComboBoxItem)?.Tag?.ToString() == "ultra" &&
                  panel.Read().MechNormalMaps == "ultra", "Saved mech normal map level did not load.");
            mechNormals.SelectedItem = mechNormals.Items.OfType<ComboBoxItem>().Single(item => (string)item.Tag == "off");
            Check(panel.Read().MechNormalMaps == "off", "Mech normal maps dropdown did not reach graphics preferences.");
            // #771: an unknown saved level must stay refused after an unrelated change,
            // never silently become Light.
            panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true, MechNormalMaps = "12x" });
            Check(mechNormals.SelectedItem is null, "Unknown saved mech normal map level was shown as a level.");
            vsync.IsChecked = !(vsync.IsChecked == true);
            var unknownRefused = false;
            try { panel.Read(); }
            catch (InvalidOperationException error) { unknownRefused = error.Message.Contains("mech normal map level"); }
            Check(unknownRefused, "Unknown saved mech normal map level was saved after another change.");
            mechNormals.SelectedItem = mechNormals.Items.OfType<ComboBoxItem>().Single(item => (string)item.Tag == "normal");
            Check(panel.Read().MechNormalMaps == "normal", "Picking a level did not clear the unknown saved level.");
            // #895: Missile exhaust defaults on, loads a saved choice and, unlike Headlights,
            // stays usable without Dynamic Lighting because only its ground glow needs it.
            var missileExhaust = (CheckBox)panel.FindName("ChkMissileExhaust");
            panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true });
            Check(missileExhaust.IsChecked == true && panel.Read().MissileExhaust, "Missile exhaust must default on.");
            missileExhaust.IsChecked = false;
            Check(!panel.Read().MissileExhaust, "Missile exhaust checkbox did not reach graphics preferences.");
            panel.Load(new LauncherSettings { DynamicLighting = false, MissileExhaust = false });
            Check(missileExhaust.IsEnabled && missileExhaust.IsChecked == false,
                "Saved Missile exhaust choice did not load, or the box was disabled without Dynamic Lighting.");
            missileExhaust.IsChecked = true;
            Check(missileExhaust.IsEnabled && panel.Read().MissileExhaust,
                "Missile exhaust could not be turned on without Dynamic Lighting.");
            panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true, MechNormalMaps = "normal" });
            var master = (CheckBox)panel.FindName("ChkHeadlights");
            var dynamicLighting = (CheckBox)panel.FindName("ChkDynamicLighting");
            Check(master.IsEnabled && master.IsChecked == true && panel.Read().Headlights,
                "Headlight preference not displayed");
            dynamicLighting.IsChecked = false;
            Check(!master.IsEnabled && master.IsChecked == true && panel.Read().Headlights,
                "Dynamic lighting off lost headlight choice");
            dynamicLighting.IsChecked = true;
            CheckOptionalEffectsUi(panel, root);
            window.UpdateLayout();
            Capture(window, Path.Combine(root, "headlight-display.png"));

            var result = RunModal(window, new HeadlightBindingsWindow(root), dialog =>
            {
                dialog.UpdateLayout();
                Check(dialog.ActualHeight >= 480, "Headlight bindings dialog is shorter than 480 DIPs");
                Capture(dialog, Path.Combine(root, "headlight-controls.png"));
                Click(FindButton(dialog, "Headlight mouse binding"));
                RaiseMouseDown(dialog, MouseButton.XButton2);
                var choice = FindMouseChoice(dialog);
                Check(choice.SelectedIndex == 5, "Headlight capture did not select Mouse 5");
                Click(FindButton(dialog, "Save"));
            });
            Check(result == true && new HeadlightBindings(root).Load().Mouse == 5,
                "Headlight Mouse 5 binding was not saved");

            result = RunModal(window, new HeadlightBindingsWindow(root), dialog =>
            {
                var capture = FindButton(dialog, "Headlight mouse binding");
                var choice = FindMouseChoice(dialog);
                Click(capture);
                RaiseWheel(dialog, 120);
                Check(choice.SelectedIndex == 6, "Headlight capture did not select Wheel Up");
                Click(capture);
                RaiseKey(dialog, Key.Escape);
                Check(choice.SelectedIndex == 6, "Canceling headlight capture changed the binding");
                Click(FindButton(dialog, "Clear mouse binding"));
                Check(choice.SelectedIndex == 0, "Clearing the headlight mouse binding did not unassign it");
                choice.SelectedIndex = 7;
                Click(FindButton(dialog, "Save"));
            });
            Check(result == true && new HeadlightBindings(root).Load().Mouse == 7,
                "Headlight Wheel Down binding was not saved");
        }
        finally { window.Close(); }
        Console.WriteLine("Actual WPF Headlights switch, dependency preservation and binding dialog passed.");
    }

    private static void CheckOptionalEffectsUi(GraphicsPreferencesPanel panel, string root)
    {
        var supportedRoot = CreateEffectsRuntimeFixture(Path.Combine(root, "rt-supported"),
            explosions: true, rain: true, canopy: true, nightVisibility: true,
            daytimeLighting: true, fsrUpscaling: true, ammoMultiplier: true);
        var unsupportedRoot = CreateEffectsRuntimeFixture(Path.Combine(root, "rt-unsupported"),
            explosions: false, rain: false, canopy: false);
        var rainOnlyRoot = CreateEffectsRuntimeFixture(Path.Combine(root, "rt-rain-only"),
            explosions: false, rain: true, canopy: false);
        var supported = Mw3ReRuntimeContract.ReadStructure(supportedRoot);
        var unsupported = Mw3ReRuntimeContract.ReadStructure(unsupportedRoot);
        var rainOnly = Mw3ReRuntimeContract.ReadStructure(rainOnlyRoot);

        var chkExplosions = (CheckBox)panel.FindName("ChkEnhancedExplosions");
        var chkRain = (CheckBox)panel.FindName("ChkWorldRain");
        var chkCanopy = (CheckBox)panel.FindName("ChkCanopyDrops");
        var txtExplosions = (TextBlock)panel.FindName("TxtEnhancedExplosionsStatus");
        var txtRain = (TextBlock)panel.FindName("TxtWorldRainStatus");
        var txtCanopy = (TextBlock)panel.FindName("TxtCanopyDropsStatus");

        // Approved display names on checkboxes.
        Check(Equals(chkExplosions.Content, "Enhanced Explosions"),
              $"Expected 'Enhanced Explosions' label, got '{chkExplosions.Content}'.");
        Check(Equals(chkRain.Content, "Enhanced Weather"),
              $"Expected 'Enhanced Weather' label, got '{chkRain.Content}'.");
        Check(Equals(chkCanopy.Content, "Cockpit Raindrops"),
              $"Expected 'Cockpit Raindrops' label, got '{chkCanopy.Content}'.");

        // Supported runtime: defaults off, canopy disabled while weather is off with explanation.
        panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true }, supported);
        Check(chkExplosions.IsEnabled && chkExplosions.IsChecked == false &&
              txtExplosions.Visibility == Visibility.Collapsed,
              "Enhanced Explosions should be enabled and default off on a supported runtime.");
        Check(chkRain.IsEnabled && chkRain.IsChecked == false &&
              txtRain.Visibility == Visibility.Collapsed,
              "Enhanced Weather should be enabled and default off on a supported runtime.");
        Check(!chkCanopy.IsEnabled && chkCanopy.IsChecked == false &&
              txtCanopy.Visibility == Visibility.Visible && txtCanopy.Text.Contains("Enhanced Weather"),
              "Cockpit Raindrops should be disabled with an explanation when Enhanced Weather is off.");

        // Parent toggle cycle: enabling weather enables canopy; disabling weather preserves canopy choice.
        chkExplosions.IsChecked = true;
        chkRain.IsChecked = true;
        Check(chkCanopy.IsEnabled && txtCanopy.Visibility == Visibility.Collapsed,
              "Enabling Enhanced Weather did not enable Cockpit Raindrops.");
        chkCanopy.IsChecked = true;
        Check(panel.Read() is { EnhancedExplosions: true, WorldRain: true, CanopyDrops: true },
              "Optional effects choices did not reach GraphicsPreferences.");
        chkRain.IsChecked = false;
        Check(!chkCanopy.IsEnabled && chkCanopy.IsChecked == true && panel.Read().CanopyDrops &&
              txtCanopy.Visibility == Visibility.Visible,
              "Turning Enhanced Weather off lost the saved Cockpit Raindrops choice or explanation.");
        chkRain.IsChecked = true;
        Check(chkCanopy.IsEnabled && chkCanopy.IsChecked == true && panel.Read().CanopyDrops,
              "Re-enabling Enhanced Weather did not restore Cockpit Raindrops.");

        // Switching to an unsupported runtime disables controls with visible explanations and keeps choices.
        panel.SetRuntimeSupport(unsupported);
        Check(!chkExplosions.IsEnabled && chkExplosions.IsChecked == true &&
              txtExplosions.Visibility == Visibility.Visible && !string.IsNullOrWhiteSpace(txtExplosions.Text),
              "Unsupported runtime did not disable Enhanced Explosions with explanation while keeping choice.");
        Check(!chkRain.IsEnabled && chkRain.IsChecked == true &&
              txtRain.Visibility == Visibility.Visible && !string.IsNullOrWhiteSpace(txtRain.Text),
              "Unsupported runtime did not disable Enhanced Weather with explanation while keeping choice.");
        Check(!chkCanopy.IsEnabled && chkCanopy.IsChecked == true &&
              txtCanopy.Visibility == Visibility.Visible && !string.IsNullOrWhiteSpace(txtCanopy.Text),
              "Unsupported runtime did not disable Cockpit Raindrops with explanation while keeping choice.");
        Check(panel.Read() is { EnhancedExplosions: true, WorldRain: true, CanopyDrops: true },
              "Switching to an unsupported runtime discarded saved optional effect choices.");

        // Switching to a partial runtime re-evaluates each control independently.
        panel.SetRuntimeSupport(rainOnly);
        Check(!chkExplosions.IsEnabled && chkRain.IsEnabled && !chkCanopy.IsEnabled &&
              panel.Read() is { EnhancedExplosions: true, WorldRain: true, CanopyDrops: true },
              "Partial runtime did not re-evaluate controls independently.");

        // Switching back to a supported runtime re-enables all three controls.
        panel.SetRuntimeSupport(supported);
        Check(chkExplosions.IsEnabled && chkRain.IsEnabled && chkCanopy.IsEnabled,
              "Switching back to a supported runtime did not re-enable optional effect controls.");

        // #1283: Night Visibility defaults off, keeps its level on a runtime without it, and explains why.
        var nightVisibility = (ComboBox)panel.FindName("ComboNightVisibility");
        var nightVisibilityStatus = (TextBlock)panel.FindName("TxtNightVisibilityStatus");
        Check(nightVisibility.IsEnabled && panel.Read().NightVisibility == "off" &&
              nightVisibilityStatus.Visibility == Visibility.Collapsed,
              "Night Visibility should be enabled and default off on a supported runtime.");
        nightVisibility.SelectedItem = nightVisibility.Items.OfType<ComboBoxItem>()
            .Single(item => (string)item.Tag == "medium");
        Check(panel.Read().NightVisibility == "medium", "The Night Visibility level did not reach GraphicsPreferences.");
        panel.SetRuntimeSupport(rainOnly);
        Check(!nightVisibility.IsEnabled && panel.Read().NightVisibility == "medium" &&
              nightVisibilityStatus.Visibility == Visibility.Visible &&
              !string.IsNullOrWhiteSpace(nightVisibilityStatus.Text),
              "An older runtime lost the Night Visibility level or did not explain why it is unavailable.");
        panel.SetRuntimeSupport(supported);
        Check(GameSetupWindow.NightVisibilityReviewText("medium", true) == "Night Visibility: Medium" &&
              GameSetupWindow.NightVisibilityReviewText("medium", false) == "Night Visibility: Saved (unavailable)" &&
              GameSetupWindow.NightVisibilityReviewText("off", false) == "Night Visibility: Off",
              "Unexpected Night Visibility review text.");

        // #1446: the Ammo multiplier defaults to 1x, keeps a chosen multiplier on a runtime
        // without the capability, and explains why there.
        var ammoMultiplier = (ComboBox)panel.FindName("ComboAmmoMultiplier");
        var ammoMultiplierStatus = (TextBlock)panel.FindName("TxtAmmoMultiplierStatus");
        Check(ammoMultiplier.IsEnabled && panel.Read().AmmoMultiplier == "1" &&
              ammoMultiplierStatus.Visibility == Visibility.Collapsed,
              "Ammo should be enabled and default to 1x on a supported runtime.");
        ammoMultiplier.SelectedItem = ammoMultiplier.Items.OfType<ComboBoxItem>()
            .Single(item => (string)item.Tag == "2");
        Check(panel.Read().AmmoMultiplier == "2",
              "The Ammo multiplier did not reach GraphicsPreferences.");
        panel.SetRuntimeSupport(rainOnly);
        Check(!ammoMultiplier.IsEnabled && panel.Read().AmmoMultiplier == "2" &&
              ammoMultiplierStatus.Visibility == Visibility.Visible &&
              !string.IsNullOrWhiteSpace(ammoMultiplierStatus.Text),
              "An older runtime lost the Ammo multiplier or its explanation.");
        panel.SetRuntimeSupport(supported);
        Check(GameSetupWindow.AmmoMultiplierReviewText("1", false) == "Ammo: 1x" &&
              GameSetupWindow.AmmoMultiplierReviewText("2", true) == "Ammo: 2x" &&
              GameSetupWindow.AmmoMultiplierReviewText("2", false) == "Ammo: Saved (unavailable)",
              "Unexpected Ammo review text.");

        CheckUpscalingUi(panel, supported, rainOnly);

        // #1287: Daytime Lighting defaults off, needs Dynamic Lighting and a runtime that has it,
        // and keeps the player's choice whenever it is unavailable.
        var dynamicLighting = (CheckBox)panel.FindName("ChkDynamicLighting");
        var daytime = (CheckBox)panel.FindName("ChkDaytimeLighting");
        var daytimeStatus = (TextBlock)panel.FindName("TxtDaytimeLightingStatus");
        var dynamicLightingBefore = dynamicLighting.IsChecked;
        dynamicLighting.IsChecked = true;
        Check(daytime.IsEnabled && !panel.Read().DaytimeLighting && daytimeStatus.Visibility == Visibility.Collapsed,
              "Daytime Lighting should be available and default off with Dynamic Lighting on.");
        daytime.IsChecked = true;
        Check(panel.Read().DaytimeLighting, "Daytime Lighting did not reach GraphicsPreferences.");
        dynamicLighting.IsChecked = false;
        Check(!daytime.IsEnabled && panel.Read().DaytimeLighting && daytimeStatus.Visibility == Visibility.Visible &&
              daytimeStatus.Text.Contains("Night Visibility"),
              "Turning Dynamic Lighting off lost the Daytime Lighting choice or did not explain it.");
        dynamicLighting.IsChecked = true;
        panel.SetRuntimeSupport(rainOnly);
        Check(!daytime.IsEnabled && panel.Read().DaytimeLighting && daytimeStatus.Visibility == Visibility.Visible,
              "An older runtime lost the Daytime Lighting choice or did not explain why it is unavailable.");
        panel.SetRuntimeSupport(supported);
        daytime.IsChecked = false;
        dynamicLighting.IsChecked = dynamicLightingBefore;
        Check(GameSetupWindow.DaytimeLightingReviewText(true, true) == "Daytime Lighting: On" &&
              GameSetupWindow.DaytimeLightingReviewText(true, false) == "Daytime Lighting: Saved (unavailable)" &&
              GameSetupWindow.DaytimeLightingReviewText(false, false) == "Daytime Lighting: Off",
              "Unexpected Daytime Lighting review text.");

        // Review summary formatting: approved names, unsupported saved selections, and parent-masked drops.
        var allOn = new GraphicsPreferences(1920, 1080, "fullscreen_windowed", "fxaa", 16, 800,
            true, false, true, true, true, true, false, "off", true, "light", true,
            EnhancedExplosions: true, WorldRain: true, CanopyDrops: true);
        var maskedDrops = new GraphicsPreferences(1920, 1080, "fullscreen_windowed", "fxaa", 16, 800,
            true, false, true, true, true, true, false, "off", true, "light", true,
            EnhancedExplosions: false, WorldRain: false, CanopyDrops: true);
        var supportedSummary = GameSetupWindow.OptionalEffectsReviewText(allOn, true, true, true);
        Check(supportedSummary == "Enhanced Explosions: On · Enhanced Weather: On · Cockpit Raindrops: On",
              $"Unexpected supported review summary: {supportedSummary}");
        var unsupportedSummary = GameSetupWindow.OptionalEffectsReviewText(allOn, false, false, false);
        Check(unsupportedSummary.Contains("Enhanced Explosions: Saved (unavailable)") &&
              unsupportedSummary.Contains("Enhanced Weather: Saved (unavailable)") &&
              unsupportedSummary.Contains("Cockpit Raindrops: Saved (unavailable)") &&
              !unsupportedSummary.Contains(": On"),
              $"Unsupported review summary must report saved/unavailable, not active: {unsupportedSummary}");
        var maskedSummary = GameSetupWindow.OptionalEffectsReviewText(maskedDrops, true, true, true);
        Check(maskedSummary.Contains("Enhanced Weather: Off") &&
              maskedSummary.Contains("Cockpit Raindrops: Saved (off while Enhanced Weather is off)"),
              $"Parent-masked drops review summary did not reflect remembered state: {maskedSummary}");

        // Automatic runtime discovery runs off the UI thread, coalesces bursts, ignores stale results,
        // and never produces unobserved exceptions.
        CheckAsyncRuntimeDiscovery(panel, root, supported, unsupported);

        // Restore panel state for the rest of ExecuteHeadlights.
        panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true, MechNormalMaps = "normal" },
            supported);
    }

    /// <summary>#869: FSR defaults off, takes over anti-aliasing while it is on, and keeps every
    /// choice on a runtime without it.</summary>
    private static void CheckUpscalingUi(GraphicsPreferencesPanel panel,
        Mw3ReRuntimeContract supported, Mw3ReRuntimeContract unsupported)
    {
        var upscaler = (ComboBox)panel.FindName("ComboUpscaler");
        var mode = (ComboBox)panel.FindName("ComboUpscaleMode");
        var sharpness = (ComboBox)panel.FindName("ComboUpscaleSharpness");
        var version = (ComboBox)panel.FindName("ComboFsrVersion");
        var antiAliasing = (ComboBox)panel.FindName("ComboAA");
        var upscalerStatus = (TextBlock)panel.FindName("TxtUpscalerStatus");
        var antiAliasingStatus = (TextBlock)panel.FindName("TxtAntiAliasingStatus");
        static void Choose(ComboBox combo, string tag) => combo.SelectedItem =
            combo.Items.OfType<ComboBoxItem>().Single(item => (string)item.Tag == tag);
        bool FsrChoicesAre(bool enabled) =>
            mode.IsEnabled == enabled && sharpness.IsEnabled == enabled &&
            version.IsEnabled == enabled;

        panel.SetRuntimeSupport(supported);
        Check(panel.Read() is { Upscaler: "off", UpscaleMode: "quality",
                    UpscaleSharpness: "auto", FsrVersion: "auto" },
              "Upscaling must default to off, quality, automatic sharpness and version.");
        Check(upscaler.IsEnabled && FsrChoicesAre(enabled: false) && antiAliasing.IsEnabled &&
              upscalerStatus.Visibility == Visibility.Collapsed &&
              antiAliasingStatus.Visibility == Visibility.Collapsed,
              "With upscaling off, only Upscaling and Anti-Aliasing should be available.");
        // The theme dims an unavailable choice; without that it looks the same as the others.
        Check(mode.Opacity == 0.5 && antiAliasing.Opacity == 1,
              "A disabled choice must be dimmed and an available one must not.");

        Choose(antiAliasing, "4");
        Choose(upscaler, "fsr");
        Check(FsrChoicesAre(enabled: true) && !antiAliasing.IsEnabled &&
              antiAliasingStatus.Visibility == Visibility.Visible &&
              antiAliasingStatus.Text.Contains("FSR"),
              "Turning FSR on did not open its choices or explain why " +
              "Anti-Aliasing is unavailable.");
        Choose(mode, "balanced");
        Choose(sharpness, "25");
        Choose(version, "3");
        static bool KeepsEveryChoice(GraphicsPreferences read) => read is
            { AntiAliasing: "4", Upscaler: "fsr", UpscaleMode: "balanced",
              UpscaleSharpness: "25", FsrVersion: "3" };
        Check(KeepsEveryChoice(panel.Read()), "The FSR choices did not reach GraphicsPreferences.");

        panel.SetRuntimeSupport(unsupported);
        Check(!upscaler.IsEnabled && FsrChoicesAre(enabled: false) && antiAliasing.IsEnabled &&
              upscalerStatus.Visibility == Visibility.Visible &&
              !string.IsNullOrWhiteSpace(upscalerStatus.Text) &&
              antiAliasingStatus.Visibility == Visibility.Collapsed,
              "An older runtime must explain missing FSR and leave Anti-Aliasing available.");
        Check(KeepsEveryChoice(panel.Read()), "An older runtime lost an FSR choice.");

        panel.SetRuntimeSupport(supported);
        var fsr = panel.Read();
        var fsrOff = fsr with { Upscaler = "off" };
        Check(GameSetupWindow.UpscalingReviewText(fsr, true) == "Upscaling: AMD FSR (Balanced)" &&
              GameSetupWindow.UpscalingReviewText(fsr, false) == "Upscaling: Saved (unavailable)" &&
              GameSetupWindow.UpscalingReviewText(fsrOff, true) == "Upscaling: Off" &&
              GameSetupWindow.AntiAliasingReviewText(fsr, true) ==
                  "AA: By FSR (4x SSAA if FSR cannot run)" &&
              GameSetupWindow.AntiAliasingReviewText(fsr, false) == "AA: 4x SSAA" &&
              GameSetupWindow.AntiAliasingReviewText(fsrOff, true) == "AA: 4x SSAA",
              "Unexpected upscaling review text.");
        var saved = new LauncherSettings();
        fsr.ApplyTo(saved);
        var filtering = $"{saved.AnisotropicFiltering}x AF";
        Check(MainWindow.ImageQualitySummary(saved, true) == "AMD FSR (Balanced), " + filtering &&
              MainWindow.ImageQualitySummary(saved, false) == "4 AA, " + filtering,
              "The home page summary must name FSR only on a runtime that has it.");

        Choose(upscaler, "off");
        Check(antiAliasing.IsEnabled && FsrChoicesAre(enabled: false) &&
              panel.Read() is { AntiAliasing: "4", UpscaleMode: "balanced" },
              "Turning FSR off did not give Anti-Aliasing back or lost the FSR choices.");

        // Saved choices load into the boxes. None of them is a default, so a box that is not
        // filled in shows up here.
        var savedFsr = new LauncherSettings { AntiAliasing = "4", Upscaler = "fsr",
            UpscaleMode = "performance", UpscaleSharpness = "80", FsrVersion = "3" };
        panel.Load(savedFsr, supported);
        Check(panel.Read() is { AntiAliasing: "4", Upscaler: "fsr", UpscaleMode: "performance",
                    UpscaleSharpness: "80", FsrVersion: "3" },
              "The saved FSR choices did not load into the panel.");
        Check(FsrChoicesAre(enabled: true) && !antiAliasing.IsEnabled,
              "Loading saved FSR choices did not open them and close Anti-Aliasing.");

        // Unknown saved values show as the defaults, and a launch uses exactly what is shown.
        var unknownUpscaler = new LauncherSettings { Upscaler = "dlss", UpscaleMode = "ultra",
            UpscaleSharpness = "60", FsrVersion = "4" };
        panel.Load(unknownUpscaler, supported);
        Check(panel.Read() is { Upscaler: "off", UpscaleMode: "quality",
                    UpscaleSharpness: "auto", FsrVersion: "auto" },
              "Unknown saved upscaling values must show as the defaults.");
        var unknownChoices = new LauncherSettings { Upscaler = "fsr", UpscaleMode = "ultra",
            UpscaleSharpness = "60", FsrVersion = "4" };
        foreach (var settings in new[] { savedFsr, unknownUpscaler, unknownChoices })
        {
            panel.Load(settings, supported);
            var shown = panel.Read();
            var launched = NativeGameRunner.PlanningOptionsForSettings(settings, supported, 800,
                Array.Empty<string>(), Array.Empty<string>(), null).Preview!;
            Check(shown.Upscaler == launched.Upscaler &&
                  shown.UpscaleMode == launched.UpscaleMode &&
                  shown.UpscaleSharpness == launched.UpscaleSharpness &&
                  shown.FsrVersion == launched.FsrVersion,
                  "A launch used other upscaling choices than the panel shows.");
        }
        Check(MainWindow.ImageQualitySummary(unknownUpscaler, true).StartsWith("FXAA AA") &&
              MainWindow.ImageQualitySummary(unknownChoices, true).StartsWith("AMD FSR (Quality)"),
              "The home page summary must use the defaults for unknown saved values.");
        // The checks after this one expect Dynamic Lighting on.
        panel.Load(new LauncherSettings { DynamicLighting = true, Headlights = true }, supported);
    }

    private static void CheckAsyncRuntimeDiscovery(GraphicsPreferencesPanel panel, string root,
        Mw3ReRuntimeContract supported, Mw3ReRuntimeContract unsupported)
    {
        var readerField = typeof(GraphicsPreferencesPanel).GetField("_runtimeContractReader",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!;
        var inFlightField = typeof(GraphicsPreferencesPanel).GetField("_refreshInFlight",
            System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!;
        var originalReader = readerField.GetValue(panel);
        var chkExplosions = (CheckBox)panel.FindName("ChkEnhancedExplosions");
        var uiThreadId = Environment.CurrentManagedThreadId;

        void PumpUntilIdle()
        {
            var deadline = DateTime.UtcNow.AddSeconds(5);
            while ((bool)inFlightField.GetValue(panel)! && DateTime.UtcNow < deadline)
            {
                var frame = new DispatcherFrame();
                panel.Dispatcher.BeginInvoke(DispatcherPriority.Background,
                    new Action(() => frame.Continue = false));
                Dispatcher.PushFrame(frame);
                Thread.Sleep(5);
            }
            var drain = new DispatcherFrame();
            panel.Dispatcher.BeginInvoke(DispatcherPriority.Background,
                new Action(() => drain.Continue = false));
            Dispatcher.PushFrame(drain);
            Check(!(bool)inFlightField.GetValue(panel)!, "Background runtime discovery did not finish in time.");
        }

        try
        {
            PumpUntilIdle(); // Drain startup discovery before installing the controlled reader.
            // 1. Off-UI-thread and bounded/coalesced burst.
            using var started = new ManualResetEventSlim(false);
            using var release = new ManualResetEventSlim(false);
            var calls = 0;
            var active = 0;
            var maxConcurrent = 0;
            var ranOnUiThread = false;
            readerField.SetValue(panel, (Func<string, string?, Mw3ReRuntimeContract?>)((_, _) =>
            {
                if (Environment.CurrentManagedThreadId == uiThreadId)
                    ranOnUiThread = true;
                var now = Interlocked.Increment(ref active);
                Interlocked.Exchange(ref maxConcurrent, Math.Max(maxConcurrent, now));
                var n = Interlocked.Increment(ref calls);
                if (n == 1)
                {
                    started.Set();
                    release.Wait(TimeSpan.FromSeconds(5));
                }
                Interlocked.Decrement(ref active);
                return supported;
            }));
            panel.SetRuntimeSupport(unsupported);
            panel.SetRuntimeLocation(root, root);
            Check(started.Wait(TimeSpan.FromSeconds(5)), "Async runtime discovery did not start off-thread.");
            for (var i = 0; i < 4; i++)
                panel.RefreshSelectedRuntimeSupport();
            release.Set();
            PumpUntilIdle();
            Check(!ranOnUiThread, "Automatic runtime discovery ran on the UI thread.");
            Check(maxConcurrent == 1, $"Runtime discovery ran concurrently ({maxConcurrent}).");
            Check(calls == 2, $"Burst of 5 refreshes should coalesce to 2 runs, got {calls}.");
            Check(chkExplosions.IsEnabled, "Async runtime discovery did not apply supported contract.");

            // 2. Stale async result is ignored when explicit SetRuntimeSupport supersedes it.
            started.Reset();
            release.Reset();
            calls = 0;
            panel.SetRuntimeLocation(root, root);
            Check(started.Wait(TimeSpan.FromSeconds(5)), "Second async discovery did not start.");
            panel.SetRuntimeSupport(unsupported);
            Check(!chkExplosions.IsEnabled, "Explicit SetRuntimeSupport must be synchronous.");
            release.Set();
            PumpUntilIdle();
            Check(!chkExplosions.IsEnabled, "Stale async runtime result overwrote explicit SetRuntimeSupport.");

            // 3. Unexpected reader failure is swallowed cleanly without unobserved exceptions.
            readerField.SetValue(panel, (Func<string, string?, Mw3ReRuntimeContract?>)((_, _) =>
                throw new InvalidOperationException("simulated reader failure")));
            panel.SetRuntimeLocation(root, root);
            PumpUntilIdle();
            Check(!chkExplosions.IsEnabled, "Failed runtime discovery left Enhanced Explosions enabled.");
        }
        finally
        {
            readerField.SetValue(panel, originalReader);
        }
    }

    private static string CreateEffectsRuntimeFixture(string runtimeRoot, bool explosions, bool rain, bool canopy,
        bool nightVisibility = false, bool daytimeLighting = false, bool ammoMultiplier = false,
        bool fsrUpscaling = false)
    {
        Directory.CreateDirectory(Path.Combine(runtimeRoot, "bin"));
        File.Copy(Path.Combine(AppContext.BaseDirectory, "LauncherChecks.exe"),
            Path.Combine(runtimeRoot, "bin", "mw3.exe"), overwrite: true);
        File.WriteAllText(Path.Combine(runtimeRoot, "profile.json"), "{\"authored\":true}");
        var files = new System.Text.Json.Nodes.JsonObject();
        var deps = new System.Text.Json.Nodes.JsonArray();
        void Pin(string relative)
        {
            var bytes = File.ReadAllBytes(Path.Combine(runtimeRoot, relative.Replace('/', Path.DirectorySeparatorChar)));
            files[relative] = new System.Text.Json.Nodes.JsonObject
            {
                ["bytes"] = bytes.Length,
                ["sha256"] = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(bytes))
            };
        }
        Pin("bin/mw3.exe");
        Pin("profile.json");
        var capabilities = new System.Text.Json.Nodes.JsonObject
        {
            ["controller-profile"] = new System.Text.Json.Nodes.JsonArray(1)
        };
        if (explosions)
        {
            var sheetsDir = Path.Combine(runtimeRoot, "resources", "blast-sheets");
            Directory.CreateDirectory(sheetsDir);
            byte[] BuildSheet(uint width, uint height)
            {
                using var sheetStream = new MemoryStream();
                using (var writer = new BinaryWriter(sheetStream, System.Text.Encoding.ASCII, leaveOpen: true))
                {
                    writer.Write("MW3H"u8);
                    writer.Write(width); writer.Write(height);
                    writer.Write(0.0f); writer.Write(0.0f); writer.Write(1.0f); writer.Write(1.0f);
                    for (var i = 0; i < width * height; i++) writer.Write(0xFF302010u);
                }
                return sheetStream.ToArray();
            }
            var squareSheetBytes = BuildSheet(8u, 8u);
            var flameSheetBytes = BuildSheet(8u, 4u);
            foreach (var relative in Mw3ReRuntimeContract.RequiredBlastSheetFiles)
            {
                var bytes = relative.EndsWith("/flames_burning.mw3h", StringComparison.Ordinal)
                    ? flameSheetBytes : squareSheetBytes;
                File.WriteAllBytes(Path.Combine(runtimeRoot, relative.Replace('/', Path.DirectorySeparatorChar)),
                    bytes);
                deps.Add(relative);
                Pin(relative);
            }
            using var catalogStream = new MemoryStream();
            using (var writer = new BinaryWriter(catalogStream, System.Text.Encoding.ASCII, leaveOpen: true))
            {
                writer.Write("MWFX1\0\0\0"u8);
                writer.Write(1u);
                writer.Write(64u); writer.Write(64u); writer.Write(1u); writer.Write(6u);
                writer.Write(0x1002ul);
                writer.Write(45.0f); writer.Write(4.0f); writer.Write(0.5f);
                writer.Write(1.0f); writer.Write(0.8f); writer.Write(0.3f);
            }
            File.WriteAllBytes(Path.Combine(runtimeRoot, "resources", "stock-effect-lights.bin"),
                catalogStream.ToArray());
            deps.Add(Mw3ReRuntimeContract.StockEffectCatalogRelativePath);
            Pin(Mw3ReRuntimeContract.StockEffectCatalogRelativePath);
            capabilities["enhanced-explosions"] = new System.Text.Json.Nodes.JsonArray(1);
        }
        if (rain) capabilities["world-rain"] = new System.Text.Json.Nodes.JsonArray(1);
        if (canopy) capabilities["canopy-drops"] = new System.Text.Json.Nodes.JsonArray(1);
        if (nightVisibility) capabilities["night-visibility"] = new System.Text.Json.Nodes.JsonArray(1);
        if (daytimeLighting) capabilities["daytime-lighting"] = new System.Text.Json.Nodes.JsonArray(1);
        if (fsrUpscaling) capabilities["fsr-upscaling"] = new System.Text.Json.Nodes.JsonArray(1);
        if (ammoMultiplier)
            capabilities["ammo-multiplier"] = new System.Text.Json.Nodes.JsonArray(1);
        var descriptor = new System.Text.Json.Nodes.JsonObject
        {
            ["schema_version"] = 2,
            ["engine"] = "mw3-re",
            ["roles"] = new System.Text.Json.Nodes.JsonObject
            {
                ["executable"] = "bin/mw3.exe",
                ["profile"] = "profile.json"
            },
            ["dependencies"] = deps,
            ["files"] = files,
            ["provenance"] = new System.Text.Json.Nodes.JsonObject
            {
                ["source_commit"] = new string('a', 40),
                ["build_id"] = "ui-effects-fixture",
                ["builder"] = "fixture"
            },
            ["capabilities"] = capabilities
        };
        File.WriteAllText(Path.Combine(runtimeRoot, "runtime.json"), GameRunner.SerializeLaunchProfile(descriptor));
        return runtimeRoot;
    }

    private static void ExecuteControlsUi(App app, string root)
    {
        var store = new ControlProfiles(root);
        store.Save(store.Load());
        var preset = store.Load().Profiles.Single(profile => profile.Name == "MW5-style (MW3)");
        var controls = OpenControlsWindow(root);
        var save = (Button)controls.FindName("SaveButton");
        var completed = false;
        try
        {
            Check(controls.WindowState == WindowState.Maximized, "Controls window did not open maximized");
            var profiles = (ListBox)controls.FindName("Profiles");
            profiles.SelectedItem = profiles.Items.Cast<ControlProfile>().Single(profile => profile.Id == preset.Id);
            var grid = (DataGrid)controls.FindName("Bindings");
            ControlsWindow.BindingRow Row(string action) =>
                grid.Items.Cast<ControlsWindow.BindingRow>().Single(row => row.Action == action);

            Check(grid.Columns.Count == 5 && grid.Columns.Any(column => Equals(column.Header, "Combos")),
                "Controls grid did not display five columns including Combos");
            Check(Row("CMD_ZOOM_LOCK").Mouse == "Middle", "MW5 zoom lock did not display Middle");
            Check(Row("CMD_WEP_NEXT").Mouse == "Wheel Up", "MW5 next weapon did not display Wheel Up");
            Check(Row("CMD_WEP_PREV").Mouse == "Wheel Down", "MW5 previous weapon did not display Wheel Down");
            Check(Row("CMD_JJ_FORWARD").Combos == "W + Space", "MW5 forward jump combo did not display W + Space");
            Check(((CheckBox)controls.FindName("Mw2JumpJets")).IsChecked == true,
                "MW5 layout did not enable MW2 jump jets");

            Check(!RaiseWheel(grid, 120).Handled, "Controls intercepted grid scrolling outside capture");
            var setMouse = FindButton(controls, "Set mouse");
            grid.SelectedItem = Row("CMD_RETICULE_ZOOM");
            Click(setMouse);
            Check(RaiseMouseDown(controls, MouseButton.XButton1).Handled &&
                Row("CMD_RETICULE_ZOOM").Mouse == "Mouse 4", "Controls did not capture Mouse 4 for reticule zoom");

            grid.SelectedItem = Row("CMD_CYCLE_CAM");
            Click(setMouse);
            RaiseMouseDown(controls, MouseButton.XButton1);
            var status = (TextBlock)controls.FindName("Status");
            Check(Row("CMD_CYCLE_CAM").Mouse == "Unassigned" && status.Text.Contains("already assigned"),
                "Controls did not reject a duplicate Mouse 4 binding");

            grid.SelectedItem = Row("CMD_RETICULE_ZOOM");
            Click(FindButton(controls, "Clear mouse"));
            Check(Row("CMD_RETICULE_ZOOM").Mouse == "Unassigned", "Controls did not clear the mouse binding");
            completed = true;
        }
        finally
        {
            if (completed)
            {
                Click(save);
                controls.Close();
            }
        }

        CheckNullableJumpJets(Path.Combine(root, "nulljj"), preset);
        Console.WriteLine("Actual WPF Controls layout, mouse capture, jump jet persistence and combo editor passed.");
    }

    private static void CheckNullableJumpJets(string root, ControlProfile preset)
    {
        var profile = ControlProfiles.Clone(preset, preset.Name);
        profile.Mw2JumpJets = null;
        var store = new ControlProfiles(root);
        store.Save(new ControlDocument { ActiveId = profile.Id, Profiles = [profile] });
        var controls = OpenControlsWindow(root);
        var save = (Button)controls.FindName("SaveButton");
        var completed = false;
        try
        {
            var jumpJets = (CheckBox)controls.FindName("Mw2JumpJets");
            Check(jumpJets.IsChecked == null, "Controls did not display the inherited jump jet state");
            ((TextBox)controls.FindName("ProfileName")).Text = "Null JJ";
            Click(save);
            ControlProfile Reload() => store.Load().Profiles.Single(item => item.Id == profile.Id);

            var renamed = Reload();
            Check(renamed.Name == "Null JJ" && renamed.Mw2JumpJets == null,
                "Renaming the layout did not preserve its inherited jump jet state");
            jumpJets.IsChecked = false;
            Click(save);
            Check(Reload().Mw2JumpJets == false, "Classic jump jet state did not persist");
            jumpJets.IsChecked = true;
            Click(save);
            Check(Reload().Mw2JumpJets == true, "MW2 jump jet state did not persist");
            CheckComboEditor(controls, ControlProfiles.Clone(preset, preset.Name));
            completed = true;
        }
        finally
        {
            if (completed)
            {
                Click(save);
                controls.Close();
            }
        }
    }

    private static ControlsWindow OpenControlsWindow(string root)
    {
        var controls = new ControlsWindow(root, root) { ShowActivated = false, Left = -10000 };
        var initialState = controls.WindowState;
        Check(initialState == WindowState.Maximized, "Controls window did not default to maximized");
        // WPF rejects Show() with both ShowActivated=false and WindowState=Maximized.
        controls.WindowState = WindowState.Normal;
        controls.Show();
        controls.WindowState = initialState;
        controls.UpdateLayout();
        return controls;
    }

    private static void CheckComboEditor(Window owner, ControlProfile profile)
    {
        const string action = "CMD_JJ_UP";
        var binding = profile.Bindings[action];
        var original = System.Text.Json.JsonSerializer.Serialize(binding.Combos);
        var result = RunModal(owner, new ComboEditorWindow(profile, action), dialog =>
        {
            CaptureKey(dialog, Key.LeftShift);
            CaptureKey(dialog, Key.W);
            dialog.SuppressCheckBox.IsChecked = false;
            Click(dialog.AddComboButton);
            Check(dialog.CombosList.Items.Count == 1, "Combo editor did not stage the canceled chord");
            Click(dialog.CancelButton);
        });
        Check(result == false && System.Text.Json.JsonSerializer.Serialize(binding.Combos) == original,
            "Canceling the combo editor changed the profile");

        result = RunModal(owner, new ComboEditorWindow(profile, action), dialog =>
        {
            Check(!dialog.AddComboButton.IsEnabled, "Combo editor enabled Add with no ingredients");
            CaptureKey(dialog, Key.Q);
            Check(!dialog.AddComboButton.IsEnabled, "Combo editor enabled Add with one ingredient");
            CaptureKey(dialog, Key.Q);
            Check(dialog.StatusText.Text.Contains("already in the chord") && !dialog.AddComboButton.IsEnabled,
                "Combo editor did not reject a repeated key");

            Click(dialog.ClearIngredientsButton);
            Click(dialog.CaptureInputButton);
            RaiseWheel(dialog, 120);
            Click(dialog.CaptureInputButton);
            RaiseWheel(dialog, -120);
            Check(dialog.StatusText.Text.Contains("cannot be in the same combo") && !dialog.AddComboButton.IsEnabled,
                "Combo editor did not reject opposing wheel directions");

            Click(dialog.ClearIngredientsButton);
            CaptureKey(dialog, Key.Space);
            CaptureKey(dialog, Key.W);
            Click(dialog.AddComboButton);
            Check(dialog.StatusText.Text.Contains("conflicts with") && dialog.CombosList.Items.Count == 0,
                "Combo editor did not reject the reversed forward jump chord");

            Click(dialog.ClearIngredientsButton);
            CaptureKey(dialog, Key.LeftCtrl);
            Click(dialog.CaptureInputButton);
            RaiseMouseDown(dialog, MouseButton.XButton1);
            Click(dialog.CaptureInputButton);
            RaiseWheel(dialog, 120);
            dialog.SuppressCheckBox.IsChecked = false;
            Click(dialog.AddComboButton);

            CaptureKey(dialog, Key.Q);
            CaptureKey(dialog, Key.E);
            Click(dialog.AddComboButton);
            Check(dialog.CombosList.Items.Count == 2, "Combo editor did not stage both valid chords");
            dialog.CombosList.SelectedIndex = 1;
            Click(dialog.RemoveSelectedButton);
            Click(dialog.OkButton);
        });
        Check(result == true && binding.Combos is [{ Inputs.Count: 3, Suppress: false }],
            "Combo editor did not apply only the three-input pass-through chord");
    }

    private static bool? RunModal<T>(Window owner, T dialog, Action<T> body) where T : Window
    {
        dialog.Owner = owner;
        dialog.ShowActivated = false;
        dialog.WindowStartupLocation = WindowStartupLocation.Manual;
        dialog.Left = -10000;
        ExceptionDispatchInfo failure = null!;
        owner.Dispatcher.BeginInvoke(new Action(() =>
        {
            try { body(dialog); }
            catch (Exception error)
            {
                failure = ExceptionDispatchInfo.Capture(error);
                // Hiding ends the modal loop without running window-closing handlers.
                if (dialog.IsVisible) dialog.Hide();
            }
            if (failure == null && dialog.IsVisible) dialog.Close();
        }));
        var result = dialog.ShowDialog();
        failure?.Throw();
        return result;
    }

    private static IEnumerable<T> LogicalChildren<T>(DependencyObject parent) where T : FrameworkElement
    {
        foreach (var child in LogicalTreeHelper.GetChildren(parent).OfType<DependencyObject>())
        {
            if (child is T match) yield return match;
            foreach (var descendant in LogicalChildren<T>(child)) yield return descendant;
        }
    }

    private static Button FindButton(Window window, string label) =>
        LogicalChildren<Button>(window).Single(button =>
            AutomationProperties.GetName(button) == label || Equals(button.Content, label));

    private static ComboBox FindMouseChoice(Window window) => LogicalChildren<ComboBox>(window).Single(
        choice => AutomationProperties.GetName(choice) == "Headlight mouse choice");

    private static void Click(Button button) => button.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));

    private static MouseButtonEventArgs RaiseMouseDown(UIElement target, MouseButton button)
    {
        var args = new MouseButtonEventArgs(Mouse.PrimaryDevice, Environment.TickCount, button)
            { RoutedEvent = Mouse.PreviewMouseDownEvent };
        target.RaiseEvent(args);
        return args;
    }

    private static MouseWheelEventArgs RaiseWheel(UIElement target, int delta)
    {
        var args = new MouseWheelEventArgs(Mouse.PrimaryDevice, Environment.TickCount, delta)
            { RoutedEvent = Mouse.PreviewMouseWheelEvent };
        target.RaiseEvent(args);
        return args;
    }

    private static void CaptureKey(ComboEditorWindow dialog, Key key)
    {
        Click(dialog.CaptureInputButton);
        RaiseKey(dialog, key);
    }

    private static void RaiseKey(Window window, Key key) => window.RaiseEvent(
        new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(window), Environment.TickCount, key)
        { RoutedEvent = Keyboard.PreviewKeyDownEvent });

    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    public static void Run(string root,string game)
    {
        root=Path.GetFullPath(root);Directory.CreateDirectory(root);
        var manager=new SettingsManager(root,root);
        manager.Current.GamePath=Path.GetFullPath(game);
        manager.Current.InitialSetupCompleted=false;
        manager.Save();
        Exception failure=null!;
        var thread=new Thread(()=>{
            var app=new App(false);app.InitializeComponent();
            var window=new MainWindow(root){ShowActivated=false,ShowInTaskbar=false,
                WindowStartupLocation=WindowStartupLocation.Manual,Left=-10000,Top=100,Height=1050};
            // The setup wizard offers this folder. The data folder itself means "no change";
            // without it the check would create the real suggested Packs folder on this machine.
            window.DefaultPackFolder=()=>root;
            var timer=new DispatcherTimer{Interval=TimeSpan.FromMilliseconds(100)};
            var ticks=0;var phase=0;
            timer.Tick+=(_,_)=>{
                try{
                    if(++ticks>300)throw new Exception("Setup did not finish in the bounded UI check");
                    if(phase==0){
                        var setup=app.Windows.OfType<GameSetupWindow>().FirstOrDefault();
                        if(setup==null)return;
                        var panel=(GraphicsPreferencesPanel)setup.FindName("SetupGraphics");
                        panel.Load(new LauncherSettings());
                        if(panel.FindName("ComboFlareStyle") != null ||
                           panel.FindName("ChkLensFlare") != null ||
                           LogicalChildren<CheckBox>(panel).Any(checkBox =>
                               Equals(checkBox.Content, "Sun lens flare")))
                            throw new Exception("Retired lens flare control is still displayed");
                        if(panel.Read().DynamicLighting||panel.Read().Shadows)throw new Exception("Fresh setup lighting is not stock");
                        var before=File.ReadAllBytes(manager.SettingsPath);
                        var next=(Button)setup.FindName("ContinueButton");
                        var path=(TextBox)setup.FindName("ExistingPath");
                        var originalPath=path.Text;path.Text="";
                        next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        if(((Grid)setup.FindName("GameFilesStep")).Visibility!=Visibility.Visible || setup.GameDirectory!=null)
                            throw new Exception("Incomplete game source advanced or started setup");
                        ((RadioButton)setup.FindName("MediaChoice")).IsChecked=true;
                        next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        if(((Grid)setup.FindName("GameFilesStep")).Visibility!=Visibility.Visible)
                            throw new Exception("Missing ISO/patch advanced the setup wizard");
                        ((RadioButton)setup.FindName("ExistingChoice")).IsChecked=true;
                        path.Text=originalPath;
                        setup.UpdateLayout();Capture(setup,Path.Combine(root,"setup-game-files.png"));
                        next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        if(((Grid)setup.FindName("GraphicsStep")).Visibility!=Visibility.Visible)
                            throw new Exception("Game files did not advance to graphics");
                        panel.Load(new LauncherSettings{Width=2560,Height=1440,WindowMode="windowed",
                            AntiAliasing="4",AnisotropicFiltering=8,DrawDistance=2400,FogDistance=0,
                            DynamicLighting=true,Shadows=true});
                        var selected=panel.Read();
                        if(selected.Width!=2560||selected.WindowMode!="windowed"||
                           selected.AntiAliasing!="4"||selected.DrawDistance!=2400||
                           selected.AnisotropicFiltering!=8||!selected.DynamicLighting||!selected.Shadows)
                            throw new Exception("Setup controls do not capture all graphics choices");
                        next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        if(((Grid)setup.FindName("PacksStep")).Visibility!=Visibility.Visible || setup.GameDirectory!=null || setup.SelectedGraphics!=null)
                            throw new Exception("Setup started before optional packs and review");
                        ((Button)setup.FindName("BackButton")).RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        if(panel.Read()!=selected || ((Grid)setup.FindName("GraphicsStep")).Visibility!=Visibility.Visible)
                            throw new Exception("Back navigation lost graphics choices");
                        setup.Height=1050;setup.UpdateLayout();Capture(setup,Path.Combine(root,"setup-graphics.png"));
                        setup.DialogResult=false;
                        if(!before.SequenceEqual(File.ReadAllBytes(manager.SettingsPath)))throw new Exception("Cancelling setup changed settings");
                        phase=1;return;
                    }
                    if(phase==2){
                        var finish=app.Windows.OfType<GameSetupWindow>().FirstOrDefault();
                        if(finish==null)return;
                        var next=(Button)finish.FindName("ContinueButton");
                        next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        ((GraphicsPreferencesPanel)finish.FindName("SetupGraphics")).Load(
                            new LauncherSettings{Width=2560,Height=1440,WindowMode="windowed",
                                AntiAliasing="4",AnisotropicFiltering=8,DrawDistance=2400,FogDistance=0,
                                DynamicLighting=true,Shadows=true});
                        next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        finish.UpdateLayout();Capture(finish,Path.Combine(root,"setup-optional-packs.png"));
                        next.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        if(((Grid)finish.FindName("ReviewStep")).Visibility!=Visibility.Visible || finish.GameDirectory!=null ||
                           !((TextBlock)finish.FindName("ReviewGraphics")).Text.Contains("2560 × 1440") ||
                           !((TextBlock)finish.FindName("ReviewGraphics")).Text.Contains("Missile exhaust: On") ||
                           ((TextBlock)finish.FindName("ReviewGraphics")).Text.Contains("Sun lens flare:") ||
                           ((TextBlock)finish.FindName("ReviewGraphics")).Text.Contains("Lens flare alpha:") ||
                           !((TextBlock)finish.FindName("ReviewPacks")).Text.Contains("stock content"))
                            throw new Exception("Review did not show the selected choices before installation");
                        finish.UpdateLayout();Capture(finish,Path.Combine(root,"setup-review.png"));
                        phase=3;
                        ((Button)finish.FindName("ContinueButton")).RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                        return;
                    }
                    if(phase==3){
                        if(app.Windows.OfType<GameSetupWindow>().Any())return;
                        var completed=new SettingsManager(root,root).Current;
                        var expected=new GraphicsPreferences(2560,1440,"windowed","4",8,
                            2400,true,true);
                        if(!completed.InitialSetupCompleted||GraphicsPreferences.From(completed)!=expected)
                            throw new Exception("Successful setup did not save all first-launch graphics choices");
                        var actual=(GraphicsPreferencesPanel)window.FindName("DisplayGraphics");
                        if(actual.Read()!=expected)throw new Exception("Display did not reload completed setup choices");
                        timer.Stop();window.Close();return;
                    }
                    ((RadioButton)window.FindName("TabSettings")).IsChecked=true;
                    ((RadioButton)window.FindName("SettingsTabGraphics")).IsChecked=true;
                    var display=(GraphicsPreferencesPanel)window.FindName("DisplayGraphics");
                    var lighting=(CheckBox)display.FindName("ChkDynamicLighting");
                    var shadows=(CheckBox)display.FindName("ChkShadows");
                    var waterDetail=(CheckBox)display.FindName("ChkWaterDetail");
                    var cloudDetail=(CheckBox)display.FindName("ChkCloudDetail");
                    if(waterDetail.IsChecked!=true||cloudDetail.IsChecked!=true)
                        throw new Exception("Surface detail did not default on in the graphics panel");
                    waterDetail.IsChecked=false;
                    if(new SettingsManager(root,root).Current.WaterDetail)
                        throw new Exception("Water detail choice was not saved");
                    waterDetail.IsChecked=true;
                    lighting.IsChecked=true;shadows.IsChecked=true;
                    var saved=new SettingsManager(root,root).Current;
                    if(!saved.DynamicLighting||!saved.Shadows)throw new Exception("Display choices were not saved");
                    lighting.IsChecked=false;
                    saved=new SettingsManager(root,root).Current;
                    if(saved.DynamicLighting||!saved.Shadows||shadows.IsEnabled)throw new Exception("Lighting off lost the shadow choice or left it enabled");
                    lighting.IsChecked=true;
                    window.UpdateLayout();Capture(window,Path.Combine(root,"display-graphics.png"));
                    if(new SettingsManager(root,root).Current.InitialSetupCompleted)throw new Exception("Cancelled setup was marked complete");
                    phase=2;
                    app.Dispatcher.BeginInvoke(new Action(()=>
                        ((Button)window.FindName("BtnImportMedia")).RaiseEvent(new RoutedEventArgs(Button.ClickEvent))));
                }catch(Exception error){failure=error;timer.Stop();foreach(var child in app.Windows.OfType<Window>().ToArray())child.Close();app.Shutdown();}
            };
            timer.Start();app.Run(window);
        });
        thread.SetApartmentState(ApartmentState.STA);thread.Start();thread.Join();
        if(failure!=null)throw failure;
        Console.WriteLine("Actual WPF sequential setup, source validation, graphics/back preservation, optional packs and review before install, original-file verification, save/reload and cancellation passed.");
    }

    private static void Capture(Window window,string path)
    {
        var image=new RenderTargetBitmap((int)window.ActualWidth,(int)window.ActualHeight,96,96,PixelFormats.Pbgra32);
        image.Render(window);var encoder=new PngBitmapEncoder();encoder.Frames.Add(BitmapFrame.Create(image));
        using var file=File.Create(path);encoder.Save(file);
    }
}
