using System.Windows;
using System.Windows.Controls;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

/// <summary>The same choices and validation in first-run setup and Display.</summary>
public partial class GraphicsPreferencesPanel : UserControl
{
    public event RoutedEventHandler? Changed;
    private bool _loading;
    public GraphicsPreferencesPanel() => InitializeComponent();

    public void Load(LauncherSettings settings)
    {
        _loading = true;
        try
        {
            Select(ComboWindowMode, settings.WindowMode);
            var resolution = $"{settings.Width}x{settings.Height}";
            if (!ComboResolution.Items.OfType<ComboBoxItem>().Any(x => x.Tag?.ToString() == resolution))
                ComboResolution.Items.Add(new ComboBoxItem { Content = resolution + " (saved display resolution)", Tag = resolution });
            Select(ComboResolution, resolution);
            Select(ComboAA, settings.AntiAliasing == "1" ? "off" : settings.AntiAliasing);
            Select(ComboAF, settings.AnisotropicFiltering.ToString());
            Select(ComboDrawDist, settings.DrawDistance.ToString());
            ChkDynamicLighting.IsChecked = settings.DynamicLighting;
            ChkHeadlights.IsChecked = settings.Headlights;
            ChkHeadlights.IsEnabled = settings.DynamicLighting;
            // Stays enabled without Dynamic Lighting: only the exhaust's ground glow needs it.
            ChkMissileExhaust.IsChecked = settings.MissileExhaust;
            ChkShadows.IsChecked = settings.Shadows;
            ChkShadows.IsEnabled = settings.DynamicLighting;
            ChkWaterDetail.IsChecked = settings.WaterDetail;
            ChkCloudDetail.IsChecked = settings.CloudDetail;
            Select(ComboPomQuality, settings.PomQuality is "low" or "high" ? settings.PomQuality : "off");
            // An unknown saved level stays unselected, so Read() refuses it until the player
            // picks one. Showing it as Light would let any other change save "light" over it.
            Select(ComboMechNormalMaps, settings.MechNormalMaps);
            ChkLoadCache.IsChecked = settings.LoadCache;
            ChkVsync.IsChecked = settings.Vsync;
            ChkUpscaledCutscenes.IsChecked = settings.UpscaledCutscenes;
        }
        finally { _loading = false; }
    }

    public GraphicsPreferences Read()
    {
        if (ComboMechNormalMaps.SelectedItem is null)
            throw new InvalidOperationException(
                "The saved mech normal map level is not supported. Choose a mech normal map level.");
        var parts = Value(ComboResolution).Split('x');
        if (parts.Length != 2 || !int.TryParse(parts[0], out var width) || !int.TryParse(parts[1], out var height))
            throw new InvalidOperationException("Choose a display resolution.");
        var result = new GraphicsPreferences(width, height, Value(ComboWindowMode), Value(ComboAA),
            int.Parse(Value(ComboAF)), int.Parse(Value(ComboDrawDist)),
            ChkDynamicLighting.IsChecked == true, ChkShadows.IsChecked == true,
            ChkHeadlights.IsChecked == true, ChkWaterDetail.IsChecked == true,
            ChkCloudDetail.IsChecked == true, ChkLoadCache.IsChecked == true,
            ChkVsync.IsChecked == true, Value(ComboPomQuality), ChkUpscaledCutscenes.IsChecked == true,
            Value(ComboMechNormalMaps), ChkMissileExhaust.IsChecked == true);
        result.Validate();
        return result;
    }

    private static string Value(ComboBox combo) => (combo.SelectedItem as ComboBoxItem)?.Tag?.ToString()
        ?? throw new InvalidOperationException("Choose all display and graphics settings.");
    private static void Select(ComboBox combo, string value) => combo.SelectedItem =
        combo.Items.OfType<ComboBoxItem>().FirstOrDefault(x => x.Tag?.ToString() == value);
    private void ControlChanged(object sender, RoutedEventArgs e)
    {
        if (ChkShadows != null && ChkDynamicLighting != null)
            ChkShadows.IsEnabled = ChkDynamicLighting.IsChecked == true;
        if (ChkHeadlights != null && ChkDynamicLighting != null)
            ChkHeadlights.IsEnabled = ChkDynamicLighting.IsChecked == true;
        if (!_loading) Changed?.Invoke(this, new RoutedEventArgs());
    }
}
