using System.Windows;
using System.Windows.Controls;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

/// <summary>The groups the graphics choices are sorted into, one tab each.</summary>
public enum GraphicsSection { Display, Graphics, Effects, Gameplay, Accessibility }

/// <summary>The same choices and validation in first-run setup and the Settings page.</summary>
public partial class GraphicsPreferencesPanel : UserControl
{
    public event RoutedEventHandler? Changed;
    public event EventHandler? RuntimeSupportChanged;
    private bool _loading;
    private bool _supportsEnhancedExplosions;
    private bool _supportsWorldRain;
    private bool _supportsCanopyDrops;
    private bool _supportsNightVisibility;
    private bool _supportsAmmoMultiplier;
    private bool _supportsDaytimeLighting;
    private bool _supportsFsrUpscaling;
    private bool _hasExplicitRuntimeSupport;
    private string? _runtimeBasePath;
    private string? _runtimeDataRoot;
    private Window? _attachedWindow;
    private int _runtimeSupportGeneration;
    private bool _refreshInFlight;
    private bool _refreshPending;
    private Func<string, string?, Mw3ReRuntimeContract?> _runtimeContractReader =
        NativeGameRunner.TryReadSelectedContract;

    public bool SupportsEnhancedExplosions => _supportsEnhancedExplosions;
    public bool SupportsWorldRain => _supportsWorldRain;
    public bool SupportsCanopyDrops => _supportsCanopyDrops;
    public bool SupportsNightVisibility => _supportsNightVisibility;
    public bool SupportsAmmoMultiplier => _supportsAmmoMultiplier;
    public bool SupportsDaytimeLighting => _supportsDaytimeLighting;
    public bool SupportsFsrUpscaling => _supportsFsrUpscaling;

    /// <summary>False on the Settings page, whose own tabs pick the section.</summary>
    public bool ShowsSectionTabs
    {
        get => SectionTabs.Visibility == Visibility.Visible;
        set => SectionTabs.Visibility = value ? Visibility.Visible : Visibility.Collapsed;
    }

    public GraphicsPreferencesPanel()
    {
        InitializeComponent();
        IsVisibleChanged += (_, _) =>
        {
            if (IsVisible && !_hasExplicitRuntimeSupport)
                RefreshSelectedRuntimeSupport();
        };
        Loaded += (_, _) => AttachWindowActivation();
        Unloaded += (_, _) =>
        {
            DetachWindowActivation();
            _runtimeSupportGeneration++;
            _refreshPending = false;
        };
    }

    private (GraphicsSection Section, StackPanel Settings, RadioButton Tab)[] Sections =>
        [
            (GraphicsSection.Display, SectionDisplay, TabDisplay),
            (GraphicsSection.Graphics, SectionGraphics, TabGraphics),
            (GraphicsSection.Effects, SectionEffects, TabEffects),
            (GraphicsSection.Gameplay, SectionGameplay, TabGameplay),
            (GraphicsSection.Accessibility, SectionAccessibility, TabAccessibility)
        ];

    public void ShowSection(GraphicsSection section)
    {
        foreach (var entry in Sections)
        {
            var selected = entry.Section == section;
            entry.Settings.Visibility = selected ? Visibility.Visible : Visibility.Collapsed;
            if (selected) entry.Tab.IsChecked = true;
        }
    }

    private void SectionTab_Checked(object sender, RoutedEventArgs e)
    {
        // XAML checks the first tab before the sections exist.
        if (SectionAccessibility == null) return;
        ShowSection(Sections.Single(entry => entry.Tab.IsChecked == true).Section);
    }

    public void SetRuntimeLocation(string basePath, string? dataRoot = null)
    {
        _runtimeBasePath = basePath;
        _runtimeDataRoot = dataRoot;
        _hasExplicitRuntimeSupport = false;
        _runtimeSupportGeneration++;
        RequestRuntimeSupportRefresh();
    }

    public void SetRuntimeSupport(Mw3ReRuntimeContract? runtime)
    {
        _hasExplicitRuntimeSupport = true;
        _runtimeSupportGeneration++;
        _refreshPending = false;
        ApplyRuntimeSupport(runtime);
    }

    public void RefreshSelectedRuntimeSupport()
    {
        if (_hasExplicitRuntimeSupport)
            return;
        RequestRuntimeSupportRefresh();
    }

    private void RequestRuntimeSupportRefresh()
    {
        if (_hasExplicitRuntimeSupport)
            return;
        if (_refreshInFlight)
        {
            _refreshPending = true;
            return;
        }
        // Establish the WPF synchronization context even during startup before the message loop.
        Dispatcher.Invoke(() => { _ = RunRuntimeSupportRefreshAsync(); });
    }

    private async Task RunRuntimeSupportRefreshAsync()
    {
        _refreshInFlight = true;
        try
        {
            while (!_hasExplicitRuntimeSupport && !Dispatcher.HasShutdownStarted && !Dispatcher.HasShutdownFinished)
            {
                _refreshPending = false;
                var generation = _runtimeSupportGeneration;
                var basePath = _runtimeBasePath ?? AppContext.BaseDirectory;
                var dataRoot = _runtimeDataRoot;
                var reader = _runtimeContractReader;
                Mw3ReRuntimeContract? runtime = null;
                try
                {
                    runtime = await Task.Run(() =>
                    {
                        try { return reader(basePath, dataRoot); }
                        catch { return null; }
                    });
                }
                catch
                {
                    runtime = null;
                }
                if (Dispatcher.HasShutdownStarted || Dispatcher.HasShutdownFinished)
                    return;
                if (!_hasExplicitRuntimeSupport && generation == _runtimeSupportGeneration)
                    ApplyRuntimeSupport(runtime);
                if (!_refreshPending)
                    break;
            }
        }
        catch
        {
            // Never allow an unobserved exception from background runtime discovery.
        }
        finally
        {
            _refreshInFlight = false;
        }
    }

    public void Load(LauncherSettings settings, Mw3ReRuntimeContract? runtime)
    {
        SetRuntimeSupport(runtime);
        Load(settings);
    }

    public void Load(LauncherSettings settings)
    {
        if (!_hasExplicitRuntimeSupport && !_refreshInFlight)
            RefreshSelectedRuntimeSupport();
        _loading = true;
        try
        {
            Select(ComboWindowMode, settings.WindowMode);
            var resolution = $"{settings.Width}x{settings.Height}";
            if (!ComboResolution.Items.OfType<ComboBoxItem>().Any(x => x.Tag?.ToString() == resolution))
                ComboResolution.Items.Add(new ComboBoxItem { Content = resolution + " (saved display resolution)", Tag = resolution });
            Select(ComboResolution, resolution);
            var upscaling = GraphicsPreferences.SavedUpscaling(settings);
            Select(ComboUpscaler, upscaling.Upscaler);
            Select(ComboUpscaleMode, upscaling.Mode);
            Select(ComboUpscaleSharpness, upscaling.Sharpness);
            Select(ComboFsrVersion, upscaling.FsrVersion);
            Select(ComboAA, settings.AntiAliasing == "1" ? "off" : settings.AntiAliasing);
            Select(ComboAF, settings.AnisotropicFiltering.ToString());
            Select(ComboDrawDist, settings.DrawDistance.ToString());
            ChkDynamicLighting.IsChecked = settings.DynamicLighting;
            ChkHeadlights.IsChecked = settings.Headlights;
            ChkHeadlights.IsEnabled = settings.DynamicLighting;
            // Stays enabled without Dynamic Lighting: only the exhaust's ground glow needs it.
            ChkMissileExhaust.IsChecked = settings.MissileExhaust;
            ChkEnhancedExplosions.IsChecked = settings.EnhancedExplosions;
            ChkWorldRain.IsChecked = settings.WorldRain;
            ChkCanopyDrops.IsChecked = settings.CanopyDrops;
            ChkDaytimeLighting.IsChecked = settings.DaytimeLighting;
            Select(ComboNightVisibility,
                settings.NightVisibility is "low" or "medium" or "high" ? settings.NightVisibility : "off");
            Select(ComboAmmoMultiplier, GraphicsPreferences.SavedAmmoMultiplier(settings));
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
            UpdateOptionalEffectsUi();
        }
        finally { _loading = false; }
    }

    public GraphicsPreferences Read()
    {
        if (ComboMechNormalMaps.SelectedItem is null)
            throw new InvalidOperationException(
                "The saved mech normal map level is not supported. Choose one on the Graphics tab.");
        var parts = Value(ComboResolution).Split('x');
        if (parts.Length != 2 || !int.TryParse(parts[0], out var width) || !int.TryParse(parts[1], out var height))
            throw new InvalidOperationException("Choose a display resolution.");
        var result = new GraphicsPreferences(width, height, Value(ComboWindowMode), Value(ComboAA),
            int.Parse(Value(ComboAF)), int.Parse(Value(ComboDrawDist)),
            ChkDynamicLighting.IsChecked == true, ChkShadows.IsChecked == true,
            ChkHeadlights.IsChecked == true, ChkWaterDetail.IsChecked == true,
            ChkCloudDetail.IsChecked == true, ChkLoadCache.IsChecked == true,
            ChkVsync.IsChecked == true, Value(ComboPomQuality), ChkUpscaledCutscenes.IsChecked == true,
            Value(ComboMechNormalMaps), ChkMissileExhaust.IsChecked == true,
            ChkEnhancedExplosions.IsChecked == true, ChkWorldRain.IsChecked == true,
            ChkCanopyDrops.IsChecked == true, Value(ComboNightVisibility),
            ChkDaytimeLighting.IsChecked == true,
            Value(ComboUpscaler), Value(ComboUpscaleMode), Value(ComboUpscaleSharpness),
            Value(ComboFsrVersion), Value(ComboAmmoMultiplier));
        result.Validate();
        return result;
    }

    private void ApplyRuntimeSupport(Mw3ReRuntimeContract? runtime)
    {
        var explosions = runtime?.SupportsEnhancedExplosions == true;
        var rain = runtime?.SupportsWorldRain == true;
        var canopy = runtime?.SupportsCanopyDrops == true;
        var nightVisibility = runtime?.SupportsNightVisibility == true;
        var ammoMultiplier = runtime?.SupportsAmmoMultiplier == true;
        var daytimeLighting = runtime?.SupportsDaytimeLighting == true;
        var fsrUpscaling = runtime?.SupportsFsrUpscaling == true;
        var changed = explosions != _supportsEnhancedExplosions ||
            rain != _supportsWorldRain || canopy != _supportsCanopyDrops ||
            nightVisibility != _supportsNightVisibility ||
            ammoMultiplier != _supportsAmmoMultiplier ||
            daytimeLighting != _supportsDaytimeLighting ||
            fsrUpscaling != _supportsFsrUpscaling;
        _supportsEnhancedExplosions = explosions;
        _supportsWorldRain = rain;
        _supportsCanopyDrops = canopy;
        _supportsNightVisibility = nightVisibility;
        _supportsAmmoMultiplier = ammoMultiplier;
        _supportsDaytimeLighting = daytimeLighting;
        _supportsFsrUpscaling = fsrUpscaling;
        UpdateOptionalEffectsUi();
        if (changed) RuntimeSupportChanged?.Invoke(this, EventArgs.Empty);
    }

    private void UpdateOptionalEffectsUi()
    {
        if (ChkEnhancedExplosions == null || ChkWorldRain == null || ChkCanopyDrops == null ||
            TxtEnhancedExplosionsStatus == null || TxtWorldRainStatus == null || TxtCanopyDropsStatus == null ||
            ComboNightVisibility == null || TxtNightVisibilityStatus == null ||
            ComboAmmoMultiplier == null || TxtAmmoMultiplierStatus == null ||
            ChkDaytimeLighting == null || TxtDaytimeLightingStatus == null ||
            ComboUpscaler == null || TxtUpscalerStatus == null || ComboUpscaleMode == null ||
            ComboUpscaleSharpness == null || ComboFsrVersion == null ||
            ComboAA == null || TxtAntiAliasingStatus == null)
            return;

        const string unavailableInRuntime =
            "Unavailable in the selected MW3-RE runtime. Your choice is kept and will apply when a supported runtime is active.";
        ChkEnhancedExplosions.IsEnabled = _supportsEnhancedExplosions;
        TxtEnhancedExplosionsStatus.Visibility = _supportsEnhancedExplosions ? Visibility.Collapsed : Visibility.Visible;
        TxtEnhancedExplosionsStatus.Text = _supportsEnhancedExplosions ? "" : unavailableInRuntime;

        var dynamicLightingOn = ChkDynamicLighting.IsChecked == true;
        var daytimeAvailable = _supportsDaytimeLighting && dynamicLightingOn;
        ChkDaytimeLighting.IsEnabled = daytimeAvailable;
        TxtDaytimeLightingStatus.Visibility = daytimeAvailable ? Visibility.Collapsed : Visibility.Visible;
        if (!_supportsDaytimeLighting)
            TxtDaytimeLightingStatus.Text = unavailableInRuntime;
        else if (!dynamicLightingOn)
            TxtDaytimeLightingStatus.Text =
                "Needs Dynamic Lighting on the Graphics tab. Your choice is kept. Night Visibility works without it.";
        else
            TxtDaytimeLightingStatus.Text = "";

        ComboNightVisibility.IsEnabled = _supportsNightVisibility;
        TxtNightVisibilityStatus.Visibility = _supportsNightVisibility ? Visibility.Collapsed : Visibility.Visible;
        TxtNightVisibilityStatus.Text = _supportsNightVisibility ? "" : unavailableInRuntime;

        ComboAmmoMultiplier.IsEnabled = _supportsAmmoMultiplier;
        TxtAmmoMultiplierStatus.Visibility = _supportsAmmoMultiplier
            ? Visibility.Collapsed : Visibility.Visible;
        TxtAmmoMultiplierStatus.Text = _supportsAmmoMultiplier ? "" : unavailableInRuntime;

        ComboUpscaler.IsEnabled = _supportsFsrUpscaling;
        TxtUpscalerStatus.Visibility = _supportsFsrUpscaling
            ? Visibility.Collapsed : Visibility.Visible;
        TxtUpscalerStatus.Text = _supportsFsrUpscaling ? "" : unavailableInRuntime;
        var fsrChosen = (ComboUpscaler.SelectedItem as ComboBoxItem)?.Tag?.ToString() == "fsr";
        var fsrActive = _supportsFsrUpscaling && fsrChosen;
        ComboUpscaleMode.IsEnabled = fsrActive;
        ComboUpscaleSharpness.IsEnabled = fsrActive;
        ComboFsrVersion.IsEnabled = fsrActive;
        ComboAA.IsEnabled = !fsrActive;
        TxtAntiAliasingStatus.Visibility = fsrActive ? Visibility.Visible : Visibility.Collapsed;
        TxtAntiAliasingStatus.Text = fsrActive
            ? "FSR does the anti-aliasing. " +
              "Your choice here is kept and used if FSR cannot run on this graphics card."
            : "";

        ChkWorldRain.IsEnabled = _supportsWorldRain;
        TxtWorldRainStatus.Visibility = _supportsWorldRain ? Visibility.Collapsed : Visibility.Visible;
        TxtWorldRainStatus.Text = _supportsWorldRain ? "" : unavailableInRuntime;

        var weatherOn = ChkWorldRain.IsChecked == true;
        var canopyAvailable = _supportsCanopyDrops && _supportsWorldRain && weatherOn;
        ChkCanopyDrops.IsEnabled = canopyAvailable;
        if (!_supportsCanopyDrops)
        {
            TxtCanopyDropsStatus.Visibility = Visibility.Visible;
            TxtCanopyDropsStatus.Text = unavailableInRuntime;
        }
        else if (!_supportsWorldRain)
        {
            TxtCanopyDropsStatus.Visibility = Visibility.Visible;
            TxtCanopyDropsStatus.Text = "Unavailable because Enhanced Weather is not supported by the selected MW3-RE runtime. Your choice is kept.";
        }
        else if (!weatherOn)
        {
            TxtCanopyDropsStatus.Visibility = Visibility.Visible;
            TxtCanopyDropsStatus.Text = "Requires Enhanced Weather. Your choice is kept while Enhanced Weather is off.";
        }
        else
        {
            TxtCanopyDropsStatus.Visibility = Visibility.Collapsed;
            TxtCanopyDropsStatus.Text = "";
        }
    }

    private void AttachWindowActivation()
    {
        DetachWindowActivation();
        _attachedWindow = Window.GetWindow(this);
        if (_attachedWindow != null)
            _attachedWindow.Activated += OwnerWindow_Activated;
    }

    private void DetachWindowActivation()
    {
        if (_attachedWindow != null)
        {
            _attachedWindow.Activated -= OwnerWindow_Activated;
            _attachedWindow = null;
        }
    }

    private void OwnerWindow_Activated(object? sender, EventArgs e)
    {
        if (IsVisible && !_hasExplicitRuntimeSupport)
            RefreshSelectedRuntimeSupport();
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
        UpdateOptionalEffectsUi();
        if (!_loading) Changed?.Invoke(this, new RoutedEventArgs());
    }
}
