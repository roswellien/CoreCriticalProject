using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;

internal static class ThemeChecks
{
    public const string Argument = "--check-theme";

    // Checks the launcher's own application in this process. It needs a separate process from
    // the Studio checks because WPF allows only one Application per process.
    public static int RunLauncher()
    {
        Exception? failure = null;
        var thread = new Thread(() =>
        {
            try
            {
                var application = new MW3RemasterLauncher.App(showMainWindow: false);
                application.InitializeComponent();
                RequireSharedTheme(application);
            }
            catch (Exception error) { failure = error; }
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        thread.Join();
        if (failure is null)
        {
            Console.WriteLine("PASS launcher theme and fonts");
            return 0;
        }
        Console.Error.WriteLine(failure);
        return 1;
    }

    // Runs only the Studio theme check, for a published copy that has no repository beside it.
    public static async Task<int> RunStudioAsync()
    {
        WpfTestApplication? wpf = null;
        try
        {
            wpf = await WpfTestApplication.StartAsync();
            await wpf.RunAsync("Studio theme", CheckStudio, TimeSpan.FromSeconds(20));
            Console.WriteLine("PASS Studio theme and fonts");
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 1;
        }
        finally { wpf?.Shutdown(); }
    }

    public static async Task CheckLauncherInOwnProcess()
    {
        var executable = Environment.ProcessPath
            ?? throw new Exception("Cannot find this test executable.");
        var start = new ProcessStartInfo(executable)
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardError = true,
            RedirectStandardOutput = true
        };
        start.ArgumentList.Add(Argument);
        start.ArgumentList.Add("launcher");
        using var process = Process.Start(start)
            ?? throw new Exception("The launcher theme process did not start.");
        // Read both streams while waiting so a full pipe cannot block the child.
        var output = process.StandardOutput.ReadToEndAsync();
        var errors = process.StandardError.ReadToEndAsync();
        try { await process.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(60)); }
        catch (TimeoutException)
        {
            process.Kill(entireProcessTree: true);
            throw;
        }
        Require(process.ExitCode == 0,
            $"Launcher theme check failed.\n{await output}\n{await errors}");
    }

    public static Task CheckStudio(Application application)
    {
        Require(application is CoreCriticalModStudio.App && application.Windows.Count == 0,
            "The Studio test application is the wrong type or opened a window at startup.");
        RequireSharedTheme(application);
        Require(application.Resources.Keys.OfType<Type>().ToHashSet().SetEquals(
                new[] { typeof(ScrollBar), typeof(Slider), typeof(CheckBox) }),
            "Studio gained or lost a style that applies to every control of its type.");
        RequireDarkParts();

        // The window is never shown, so no graphics device or tool discovery is involved.
        // Laying out its content still applies every control template.
        var window = new CoreCriticalModStudio.MainWindow();
        try
        {
            var content = (FrameworkElement)window.Content;
            var size = new Size(1200, 800);
            content.Measure(size);
            content.Arrange(new Rect(size));
            content.UpdateLayout();
            RequireControlStyles(window, application);
            RequireTemplates(window);
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    // These parts are white when their own style isn't used.
    private static void RequireDarkParts()
    {
        var vertical = new ScrollBar { Maximum = 10, ViewportSize = 5 };
        var horizontal = new ScrollBar
        {
            Orientation = Orientation.Horizontal, Maximum = 10, ViewportSize = 5
        };
        var slider = new Slider();
        var box = new CheckBox { IsChecked = true };
        // A control looks for its style once it has a parent.
        var panel = new StackPanel();
        foreach (var control in new Control[] { vertical, horizontal, slider, box })
            panel.Children.Add(control);
        panel.Measure(new Size(200, 400));
        panel.Arrange(new Rect(0, 0, 200, 400));
        var thumb = (Style)Application.Current.FindResource("StudioScrollThumb");
        foreach (var bar in new[] { vertical, horizontal })
        {
            Require(bar.Track?.Thumb?.Style == thumb,
                $"The {bar.Orientation} scroll bar isn't themed, or can't be dragged.");
        }
        Require(slider.Template.FindName("PART_Track", slider) is Track { Thumb: not null },
            "The themed slider can't be dragged.");
        Require(box.Template.FindName("Mark", box) is UIElement { Visibility: Visibility.Visible },
            "A themed check box doesn't show that it's on.");

        // Every tab keeps its place, whichever is chosen.
        var tabs = new TabControl
        {
            Width = 150, Style = (Style)Application.Current.FindResource("StudioTabControl")
        };
        for (int number = 1; number <= 5; number++)
            tabs.Items.Add(new TabItem
            {
                Header = $"Tab {number}", Width = 60, Height = 20,
                Style = (Style)Application.Current.FindResource("StudioTabItem")
            });
        // Inside a parent, as in the window, the tabs get their own styles and templates.
        var frame = new Grid { Children = { tabs } };
        var places = new List<Point[]>();
        foreach (int chosen in new[] { 0, 4 })
        {
            tabs.SelectedIndex = chosen;
            frame.Measure(new Size(150, 300));
            frame.Arrange(new Rect(0, 0, 150, 300));
            frame.UpdateLayout();
            places.Add(tabs.Items.Cast<TabItem>()
                .Select(tab => tab.TranslatePoint(new Point(), tabs)).ToArray());
        }
        Require(places[0].SequenceEqual(places[1]) && places[0][4].Y > places[0][0].Y,
            "Tabs in two rows change places when one is chosen: "
                + string.Join(" | ", places.Select(row => string.Join(" ", row))));
    }

    // The font licence requires its text and each copyright line to accompany the fonts.
    public static void RequireFontNotices(string repository)
    {
        var tools = Path.Combine(repository, "tools");
        var notices = ReadLines(Path.Combine(tools, "core-critical-mod-studio", "THIRD-PARTY-NOTICES.txt"));
        var fonts = Path.Combine(tools, "mw3-remaster-launcher", "Assets", "Fonts");
        var licences = Directory.GetFiles(fonts, "*-OFL.txt");
        Require(licences.Length == 3, "Expected one licence for each of the three font families.");
        foreach (var licence in licences)
        {
            var lines = ReadLines(licence);
            Require(notices.Contains(lines[0]),
                $"Studio notices omit the copyright in {Path.GetFileName(licence)}.");
            var licenceText = string.Join("\n", lines.Skip(1)).Trim();
            Require(string.Join("\n", notices).Contains(licenceText),
                $"Studio notices omit the licence in {Path.GetFileName(licence)}.");
        }
    }

    private static string[] ReadLines(string path) =>
        File.ReadAllLines(path).Select(line => line.TrimEnd()).ToArray();

    private static void RequireSharedTheme(Application application)
    {
        var theme = application.Resources.MergedDictionaries.Single();
        var unkeyedStyles = theme.Keys.OfType<Type>().ToHashSet();
        Require(unkeyedStyles.SetEquals(
                new[] { typeof(CheckBox), typeof(ComboBox), typeof(ComboBoxItem) }),
            "The shared theme gained or lost a style that applies without being named.");
        Require(theme.MergedDictionaries.Count == 0
            && !theme.Keys.OfType<string>().Any(key => key.StartsWith("Studio", StringComparison.Ordinal)),
            "Studio-only resources leaked into the launcher theme.");
        Require(application.Resources["BrushAmber"] is SolidColorBrush amber
            && amber.Color == Color.FromRgb(0xEF, 0xA3, 0x48),
            "The shared amber colour changed or did not load.");

        RequireFontFile(application, "FontDisplay", FontWeights.Normal, "orbitron.ttf");
        RequireFontFile(application, "FontHeader", FontWeights.Normal, "russoone-regular.ttf");
        RequireFontFile(application, "FontBody", FontWeights.Normal, "barlow-regular.ttf");
        RequireFontFile(application, "FontBody", FontWeights.SemiBold, "barlow-semibold.ttf");
    }

    // WPF silently falls back to Segoe UI, or to a copy of the font installed on this PC.
    // Checking the file behind the glyphs proves the launcher's embedded font was used.
    private static void RequireFontFile(
        Application application, string key, FontWeight weight, string fileName)
    {
        var family = (FontFamily)application.Resources[key];
        var typeface = new Typeface(family, FontStyles.Normal, weight, FontStretches.Normal);
        Require(typeface.TryGetGlyphTypeface(out var glyphs), $"{key} has no usable font face.");
        var source = Uri.UnescapeDataString(glyphs.FontUri.ToString()).ToLowerInvariant();
        var embeddedFont = "core critical launcher;component/assets/fonts/" + fileName;
        Require(source.Contains(embeddedFont), $"{key} at weight {weight} used {source}.");
        Require(glyphs.CharacterToGlyphMap.ContainsKey('A'), $"{key} has no glyph for A.");
    }

    private static void RequireControlStyles(
        CoreCriticalModStudio.MainWindow window, Application application)
    {
        var expectedStyles = new Dictionary<string, string>
        {
            ["ProjectMenu"] = "StudioMenu",
            ["StatusStrip"] = "StudioStatusBar",
            ["OperationProgress"] = "StudioProgressBar",
            ["LodTabs"] = "StudioTabControl",
            ["ModelEditor"] = "StudioTextBox",
            ["Details"] = "StudioTextBox",
            ["ModelError"] = "StudioErrorText",
            ["ObjectList"] = "StudioListBox",
            ["BonePicker"] = "StudioComboBox",
            ["ObjectsSplitter"] = "StudioGridSplitter",
            ["DetailsSplitter"] = "StudioGridSplitter",
            ["ImportButton"] = "StudioButton",
            ["ConvertButton"] = "StudioButton",
            ["ExportButton"] = "StudioButton",
            ["InstallButton"] = "StudioPrimaryButton",
            ["CancelButton"] = "StudioButton",
            ["MaximizeButton"] = "WindowChromeButtonStyle"
        };
        foreach (var (name, styleKey) in expectedStyles)
        {
            // The window and the section inside it each keep their own list of names.
            var control = (FrameworkElement)(window.FindName(name)
                ?? window.MechEditor.FindName(name));
            Require(ReferenceEquals(control.Style, application.Resources[styleKey]),
                $"{name} does not use {styleKey}.");
        }
        Require(ReferenceEquals(window.FontFamily, application.Resources["FontBody"]),
            "The Studio window does not use the shared body font.");

        var export = window.MechEditor.ExportButton;
        Require(!export.IsEnabled && export.Opacity < 1, "A disabled button looks enabled.");
        export.IsEnabled = true;
        Require(export.Opacity == 1, "An enabled button looks disabled.");
        Require(export.Focusable && export.FocusVisualStyle is not null,
            "Buttons lost their keyboard focus or its visible outline.");
        export.IsEnabled = false;

        var bones = window.MechEditor.BonePicker;
        Require(bones.MinHeight == 36, "The bone picker does not inherit the launcher's combo box style.");
    }

    private static void RequireTemplates(CoreCriticalModStudio.MainWindow window)
    {
        // WPF finds these parts by name. Without them, typing or opening a menu does nothing.
        var editor = window.MechEditor.ModelEditor;
        Require(editor.Template.FindName("PART_ContentHost", editor) is ScrollViewer,
            "The themed text box has nowhere to edit text.");
        var fileMenu = (MenuItem)window.ProjectMenu.Items[0]!;
        Require(fileMenu.Template.FindName("PART_Popup", fileMenu) is Popup,
            "The themed File menu cannot open.");
        foreach (var item in fileMenu.Items.OfType<MenuItem>())
        {
            item.ApplyTemplate();
            Require(item.Template.FindName("Chrome", item) is Border,
                $"Menu item {item.Header} is not themed.");
        }
        var newProjectMenu = (MenuItem)window.NewMechMenuItem.Parent;
        Require(newProjectMenu.Template.FindName("PART_Popup", newProjectMenu) is Popup,
            "The themed New project menu cannot open.");
        var tabs = window.MechEditor.LodTabs;
        Require(tabs.Items.OfType<TabItem>().All(tab => tab.ActualWidth > 0 && tab.ActualHeight > 0),
            "The LOD tabs are not visible.");
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }
}
