namespace MW3RemasterLauncher.Core;

/// <summary>The upscaling choices that belong together (#869).</summary>
public sealed record UpscalingChoices(string Upscaler, string Mode, string Sharpness,
    string FsrVersion);

/// <summary>A validated graphics selection shared by setup and normal launch.</summary>
public sealed record GraphicsPreferences(int Width, int Height, string WindowMode,
    string AntiAliasing, int AnisotropicFiltering, int DrawDistance,
    bool DynamicLighting, bool Shadows, bool Headlights = false,
    bool WaterDetail = true, bool CloudDetail = true,
    bool LoadCache = true, bool Vsync = false, string PomQuality = "off",
    bool UpscaledCutscenes = true, string MechNormalMaps = "light", bool MissileExhaust = true,
    bool EnhancedExplosions = false, bool WorldRain = false, bool CanopyDrops = false,
    string NightVisibility = "off", bool DaytimeLighting = false,
    string Upscaler = "off", string UpscaleMode = "quality", string UpscaleSharpness = "auto",
    string FsrVersion = "auto")
{
    public static GraphicsPreferences From(LauncherSettings s) => From(s, SavedUpscaling(s));

    private static GraphicsPreferences From(LauncherSettings s,
        UpscalingChoices upscaling) => new(s.Width, s.Height,
        s.WindowMode, s.AntiAliasing, s.AnisotropicFiltering, s.DrawDistance,
        s.DynamicLighting, s.Shadows, s.Headlights, s.WaterDetail, s.CloudDetail,
        s.LoadCache, s.Vsync, s.PomQuality, s.UpscaledCutscenes, s.MechNormalMaps,
        s.MissileExhaust, s.EnhancedExplosions, s.WorldRain, s.CanopyDrops,
        s.NightVisibility, s.DaytimeLighting,
        upscaling.Upscaler, upscaling.Mode, upscaling.Sharpness, upscaling.FsrVersion);

    /// <summary>
    /// The saved upscaling choices, with the default in place of any value this launcher does not
    /// know. A hand-edited file or one from a later launcher can hold such a value. Everything that
    /// reads the saved choices uses this, so the game starts with what the settings page shows.
    /// </summary>
    public static UpscalingChoices SavedUpscaling(LauncherSettings s) => new(
        IsKnownUpscaler(s.Upscaler) ? s.Upscaler : "off",
        IsKnownUpscaleMode(s.UpscaleMode) ? s.UpscaleMode : "quality",
        IsKnownUpscaleSharpness(s.UpscaleSharpness) ? s.UpscaleSharpness : "auto",
        IsKnownFsrVersion(s.FsrVersion) ? s.FsrVersion : "auto");

    /// <summary>Log text naming the saved values that were replaced, or null for none.</summary>
    public static string? ReplacedUpscalingNote(LauncherSettings s)
    {
        var used = SavedUpscaling(s);
        var replaced = new List<string>();
        void Compare(string name, string saved, string usedValue)
        {
            if (saved != usedValue) replaced.Add($"{name} \"{saved}\" (using \"{usedValue}\")");
        }
        Compare("upscaler", s.Upscaler, used.Upscaler);
        Compare("quality", s.UpscaleMode, used.Mode);
        Compare("sharpness", s.UpscaleSharpness, used.Sharpness);
        Compare("FSR version", s.FsrVersion, used.FsrVersion);
        if (replaced.Count == 0) return null;
        return "Upscaling: this launcher does not know the saved " +
            string.Join(", ", replaced) + ".";
    }

    private static bool IsKnownUpscaler(string value) => value is "off" or "fsr";
    private static bool IsKnownUpscaleMode(string value) =>
        value is "native" or "quality" or "balanced" or "performance";
    private static bool IsKnownUpscaleSharpness(string value) =>
        value is "auto" or "0" or "25" or "50" or "80";
    private static bool IsKnownFsrVersion(string value) => value is "auto" or "3";

    /// <summary>A summary's name for FSR at this quality, such as "AMD FSR (Quality)".</summary>
    public static string FsrDisplayName(string upscaleMode)
    {
        var modeName = upscaleMode switch
        {
            "native" => "Native",
            "balanced" => "Balanced",
            "performance" => "Performance",
            _ => "Quality"
        };
        return $"AMD FSR ({modeName})";
    }

    public void Validate()
    {
        if (Width < 640 || Height < 480 || Width > 7680 || Height > 4320)
            throw new InvalidOperationException("Choose a supported display resolution.");
        if (WindowMode is not ("fullscreen_windowed" or "fullscreen" or "windowed"))
            throw new InvalidOperationException("Choose a supported window mode.");
        if (AntiAliasing is not ("off" or "1" or "fxaa" or "2" or "4"))
            throw new InvalidOperationException("Choose a supported AA setting.");
        if (AnisotropicFiltering is not (1 or 2 or 4 or 8 or 16))
            throw new InvalidOperationException("Choose a supported AF setting.");
        if (DrawDistance is not (800 or 1200 or 1600 or 2400 or 3200))
            throw new InvalidOperationException("Choose a supported scenery setting.");
        if (PomQuality is not ("off" or "low" or "high"))
            throw new InvalidOperationException("Choose a supported parallax occlusion mapping quality.");
        if (MechNormalMaps is not ("off" or "light" or "normal" or "strong" or "ultra"))
            throw new InvalidOperationException("Choose a supported mech normal map level.");
        if (NightVisibility is not ("off" or "low" or "medium" or "high"))
            throw new InvalidOperationException("Choose a supported night visibility level.");
        if (!IsKnownUpscaler(Upscaler))
            throw new InvalidOperationException("Choose a supported upscaler.");
        if (!IsKnownUpscaleMode(UpscaleMode))
            throw new InvalidOperationException("Choose a supported FSR quality.");
        if (!IsKnownUpscaleSharpness(UpscaleSharpness))
            throw new InvalidOperationException("Choose a supported FSR sharpness.");
        if (!IsKnownFsrVersion(FsrVersion))
            throw new InvalidOperationException("Choose a supported FSR version.");
    }

    public void ApplyTo(LauncherSettings s)
    {
        Validate();
        s.Width=Width; s.Height=Height; s.WindowMode=WindowMode;
        s.Fullscreen=WindowMode!="windowed";
        s.AntiAliasing=AntiAliasing; s.AnisotropicFiltering=AnisotropicFiltering;
        s.DrawDistance=DrawDistance;
        s.DynamicLighting=DynamicLighting; s.Shadows=Shadows; s.Headlights=Headlights;
        s.WaterDetail=WaterDetail; s.CloudDetail=CloudDetail;
        s.PomQuality=PomQuality;
        s.MechNormalMaps=MechNormalMaps;
        s.MissileExhaust=MissileExhaust;
        s.EnhancedExplosions=EnhancedExplosions;
        s.WorldRain=WorldRain;
        s.CanopyDrops=CanopyDrops;
        s.NightVisibility=NightVisibility; s.DaytimeLighting=DaytimeLighting;
        s.Upscaler=Upscaler; s.UpscaleMode=UpscaleMode;
        s.UpscaleSharpness=UpscaleSharpness; s.FsrVersion=FsrVersion;
        s.LoadCache=LoadCache;
        s.Vsync=Vsync;
        s.UpscaledCutscenes=UpscaledCutscenes;
    }
}
