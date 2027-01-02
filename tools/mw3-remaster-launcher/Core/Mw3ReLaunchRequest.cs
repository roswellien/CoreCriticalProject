using System.IO;
using System.Text.Json.Nodes;

namespace MW3RemasterLauncher.Core;

public enum Mw3ReRenderer { VulkanWsi }
public enum Mw3ReAntialiasing { Off, One, Fxaa, Two, Four, Eight }
public enum Mw3ReWindowMode { Windowed, Fullscreen, Borderless }
public enum Mw3ReLighting { Off, Flat, Normal }

/// <summary>Explicit native planning inputs, not a conversion of saved launcher settings.</summary>
public sealed record Mw3RePlanningOptions
{
    public Mw3ReRenderer Renderer { get; init; } = Mw3ReRenderer.VulkanWsi;
    public int Width { get; init; } = 1280;
    public int Height { get; init; } = 720;
    public Mw3ReAntialiasing Antialiasing { get; init; } = Mw3ReAntialiasing.Fxaa;
    public int AnisotropicFiltering { get; init; } = 16;
    public Mw3ReWindowMode WindowMode { get; init; } = Mw3ReWindowMode.Windowed;
    public bool RenderThread { get; init; } = true;
    public Mw3ReLighting Lighting { get; init; } = Mw3ReLighting.Off;
    public bool Pom { get; init; } = false;
    public string? PomQuality { get; init; } = null;
    public bool Vsync { get; init; } = false;
    public bool DiskCache { get; init; } = true;
    public IReadOnlyList<string> Assets { get; init; } = Array.Empty<string>();
    /// <summary>Native preview choices; when set, the request uses wire schema 4.</summary>
    public Mw3RePreviewOptions? Preview { get; init; }
}

/// <summary>
/// Player choices for the labelled Native preview launch (wire schema 4). The Python planner
/// reads the pack folders and turns them into game arguments; C# only passes typed values.
/// </summary>
public sealed record Mw3RePreviewOptions
{
    /// <summary>
    /// Scenery/view distance: 800 is original; 1200, 1600, 2400 and 3200 extend it.
    /// </summary>
    public int DrawDistance { get; init; } = 800;
    public string? Hud { get; init; } = "core-critical";
    public bool? HudText { get; init; } = true;
    public string Geometry { get; init; } = "partial";
    public IReadOnlyList<string> ModelPacks { get; init; } = Array.Empty<string>();
    public IReadOnlyList<string> SkinPacks { get; init; } = Array.Empty<string>();
    public IReadOnlyList<string> EnvironmentPacks { get; init; } = Array.Empty<string>();
    public IReadOnlyList<string> SceneryPacks { get; init; } = Array.Empty<string>();
    public IReadOnlyList<string> UiPacks { get; init; } = Array.Empty<string>();
    public bool DynamicLighting { get; init; }
    public bool Shadows { get; init; }
    public bool Headlights { get; init; }
    public bool WaterDetail { get; init; } = true;
    public bool CloudDetail { get; init; } = true;
    public string? HeadlightBindings { get; init; }
    public string? StockEffectCatalog { get; init; }
    public string? StockHeadlightCatalog { get; init; }
    /// <summary>
    /// Mech normal map level ("off", "light", "normal", "strong", "ultra"), #771. Null sends no
    /// field, so a runtime without the option keeps its own built-in strength.
    /// </summary>
    public string? MechNormalMaps { get; init; }
    /// <summary>
    /// Missile exhaust on or off (#895). Null sends no field, so a runtime without the option is
    /// never handed a flag it would reject; the runtime's own default is on.
    /// </summary>
    public bool? MissileExhaust { get; init; }
    public bool EnhancedExplosions { get; init; }
    public bool SupportsEnhancedExplosions { get; init; }
    public string? BlastSheets { get; init; }
    public bool WorldRain { get; init; }
    public bool SupportsWorldRain { get; init; }
    public bool CanopyDrops { get; init; }
    public bool SupportsCanopyDrops { get; init; }
    public bool PerformanceMonitor { get; init; }
    public bool SupportsPerformanceMonitor { get; init; }
    public string NightVisibility { get; init; } = "off";
    public bool SupportsNightVisibility { get; init; }
    /// <summary>#1446: campaign ammo multiplier; "1" keeps the original counts.</summary>
    public string AmmoMultiplier { get; init; } = "1";
    public bool SupportsAmmoMultiplier { get; init; }
    public bool DaytimeLighting { get; init; }
    public bool SupportsDaytimeLighting { get; init; }
    /// <summary>Which upscaler draws the world: "off" or "fsr" (#869).</summary>
    public string Upscaler { get; init; } = "off";
    public string UpscaleMode { get; init; } = "quality";
    /// <summary>"auto", or a whole percent from 0 to 100 written as text.</summary>
    public string UpscaleSharpness { get; init; } = "auto";
    public string FsrVersion { get; init; } = "auto";
    public bool SupportsFsrUpscaling { get; init; }
}

/// <summary>Project an integrity snapshot into wire data; only Python translates it into argv.</summary>
public static class Mw3ReLaunchRequest
{
    public static string Create(Mw3ReRuntimeContract contract, Mw3RePlanningOptions options,
        string gameDirectory, string dataRoot, string profileId, string? indeoCodec = null)
    {
        ArgumentNullException.ThrowIfNull(contract);
        ArgumentNullException.ThrowIfNull(options);
        ArgumentNullException.ThrowIfNull(gameDirectory);
        ArgumentNullException.ThrowIfNull(dataRoot);
        ArgumentNullException.ThrowIfNull(options.Assets);
        var id = PackStorage.ValidateId(profileId);
        var renderer = options.Renderer switch
        {
            Mw3ReRenderer.VulkanWsi => "vulkan-wsi",
            _ => throw new InvalidDataException("Unknown native renderer.")
        };
        var antialiasing = options.Antialiasing switch
        {
            Mw3ReAntialiasing.Off => "off", Mw3ReAntialiasing.One => "1",
            Mw3ReAntialiasing.Fxaa => "fxaa", Mw3ReAntialiasing.Two => "2",
            Mw3ReAntialiasing.Four => "4", Mw3ReAntialiasing.Eight => "8",
            _ => throw new InvalidDataException("Unknown native antialiasing.")
        };
        var windowMode = options.WindowMode switch
        {
            Mw3ReWindowMode.Windowed => "windowed", Mw3ReWindowMode.Fullscreen => "fullscreen",
            Mw3ReWindowMode.Borderless => "borderless",
            _ => throw new InvalidDataException("Unknown native window mode.")
        };
        var lighting = options.Lighting switch
        {
            Mw3ReLighting.Off => "off", Mw3ReLighting.Flat => "flat", Mw3ReLighting.Normal => "normal",
            _ => throw new InvalidDataException("Unknown native lighting.")
        };
        if (options.PomQuality is not null and not ("off" or "low" or "high"))
            throw new InvalidDataException("Unknown native POM quality.");
        if (options.Pom && options.PomQuality == "off")
            throw new InvalidDataException("Conflicting native POM options.");
        var pomEnabled = options.Pom || options.PomQuality is "low" or "high";
        // The preview ships its planner with the launcher, so it has no pinned planner roles to check;
        // the planner still refuses POM without normal lighting.
        if (options.Preview != null)
            return CreatePreview(contract, options, gameDirectory, dataRoot, id, renderer, antialiasing,
                windowMode, lighting, indeoCodec);
        // This pinned combined runtime/planner claim is observational, not trusted execution admission.
        if (pomEnabled && (options.Lighting != Mw3ReLighting.Normal ||
            !contract.Capabilities.TryGetValue("pom", out var versions) || !versions.Contains(1) ||
            !contract.Roles.ContainsKey("coordinator") || !contract.Roles.ContainsKey("python")))
            throw new InvalidDataException("Native POM planning requires normal lighting and compatible pinned runtime/planner roles.");
        // Do not create directories or repair input paths; the sole planner validates their lexical contract.
        var request = new JsonObject
        {
            ["schema_version"] = pomEnabled ? 3 : 2, ["engine"] = "mw3-re", ["runtime_root"] = contract.Root,
            ["executable"] = contract.Executable, ["game_dir"] = gameDirectory,
            ["indeo_codec"] = indeoCodec, ["disk_cache"] = options.DiskCache,
            ["write_dir"] = Path.Combine(dataRoot, "mw3-re", "profiles", id), ["renderer"] = renderer,
            ["width"] = options.Width, ["height"] = options.Height, ["aa"] = antialiasing,
            ["af"] = options.AnisotropicFiltering, ["window_mode"] = windowMode,
            ["render_thread"] = options.RenderThread, ["vsync"] = options.Vsync,
            ["supports_vsync"] = contract.SupportsVsync, ["lighting"] = lighting,
            ["assets"] = new JsonArray(options.Assets.Select(asset => (JsonNode?)JsonValue.Create(asset)).ToArray())
        };
        var visuals = BuildVisuals(options);
        if (visuals != null) request["visuals"] = visuals;
        return GameRunner.SerializeLaunchProfile(request);
    }

    private static string CreatePreview(Mw3ReRuntimeContract contract, Mw3RePlanningOptions options,
        string gameDirectory, string dataRoot, string id, string renderer, string antialiasing,
        string windowMode, string lighting, string? indeoCodec)
    {
        var preview = options.Preview!;
        ArgumentNullException.ThrowIfNull(preview.ModelPacks);
        ArgumentNullException.ThrowIfNull(preview.EnvironmentPacks);
        ArgumentNullException.ThrowIfNull(preview.UiPacks);
        ArgumentNullException.ThrowIfNull(preview.SkinPacks);
        var request = new JsonObject
        {
            ["schema_version"] = 4, ["engine"] = "mw3-re", ["runtime_root"] = contract.Root,
            ["executable"] = contract.Executable, ["game_dir"] = gameDirectory,
            ["indeo_codec"] = indeoCodec, ["disk_cache"] = options.DiskCache,
            ["write_dir"] = Path.Combine(dataRoot, "mw3-re", "profiles", id), ["renderer"] = renderer,
            ["width"] = options.Width, ["height"] = options.Height, ["aa"] = antialiasing,
            ["af"] = options.AnisotropicFiltering, ["window_mode"] = windowMode,
            ["render_thread"] = options.RenderThread, ["vsync"] = options.Vsync,
            ["supports_vsync"] = contract.SupportsVsync, ["lighting"] = lighting,
            ["assets"] = new JsonArray(options.Assets.Select(asset => (JsonNode?)JsonValue.Create(asset)).ToArray()),
            ["preview"] = new JsonObject
            {
                ["draw_distance"] = preview.DrawDistance, ["hud"] = preview.Hud,
                ["hud_text"] = preview.HudText, ["geometry"] = preview.Geometry,
                ["model_packs"] = Paths(preview.ModelPacks),
                ["skin_packs"] = Paths(preview.SkinPacks),
                ["environment_packs"] = Paths(preview.EnvironmentPacks),
                ["ui_packs"] = Paths(preview.UiPacks),
                ["dynamic_lighting"] = preview.DynamicLighting,
                ["shadows"] = preview.Shadows,
                ["headlights"] = preview.Headlights,
                ["water_detail"] = preview.WaterDetail,
                ["cloud_detail"] = preview.CloudDetail,
                ["headlight_bindings"] = preview.HeadlightBindings,
                ["stock_effect_catalog"] = preview.StockEffectCatalog,
                ["stock_headlight_catalog"] = preview.StockHeadlightCatalog
            }
        };
        if (preview.SceneryPacks.Count > 0)
            ((JsonObject)request["preview"]!)["scenery_packs"] = Paths(preview.SceneryPacks);
        if (contract.SupportsReplacementHeadlights)
            ((JsonObject)request["preview"]!)["replacement_headlights"] = true;
        if (preview.MechNormalMaps is not null)
            ((JsonObject)request["preview"]!)["mech_normal_maps"] = preview.MechNormalMaps;
        if (preview.MissileExhaust is bool missileExhaust)
            ((JsonObject)request["preview"]!)["missile_exhaust"] = missileExhaust;
        var previewNode = (JsonObject)request["preview"]!;
        if (preview.EnhancedExplosions || preview.SupportsEnhancedExplosions || preview.BlastSheets is not null)
        {
            previewNode["enhanced_explosions"] = preview.EnhancedExplosions;
            previewNode["supports_enhanced_explosions"] = preview.SupportsEnhancedExplosions;
            if (preview.BlastSheets is not null)
                previewNode["blast_sheets"] = preview.BlastSheets;
        }
        if (preview.WorldRain || preview.SupportsWorldRain)
        {
            previewNode["world_rain"] = preview.WorldRain;
            previewNode["supports_world_rain"] = preview.SupportsWorldRain;
        }
        if (preview.CanopyDrops || preview.SupportsCanopyDrops)
        {
            previewNode["canopy_drops"] = preview.CanopyDrops;
            previewNode["supports_canopy_drops"] = preview.SupportsCanopyDrops;
        }
        if (preview.PerformanceMonitor || preview.SupportsPerformanceMonitor)
        {
            previewNode["performance_monitor"] = preview.PerformanceMonitor;
            previewNode["supports_performance_monitor"] = preview.SupportsPerformanceMonitor;
        }
        if (preview.NightVisibility != "off" || preview.SupportsNightVisibility)
        {
            previewNode["night_visibility"] = preview.NightVisibility;
            previewNode["supports_night_visibility"] = preview.SupportsNightVisibility;
        }
        if (preview.AmmoMultiplier != "1" || preview.SupportsAmmoMultiplier)
        {
            previewNode["ammo_multiplier"] = preview.AmmoMultiplier;
            previewNode["supports_ammo_multiplier"] = preview.SupportsAmmoMultiplier;
        }
        if (preview.DaytimeLighting || preview.SupportsDaytimeLighting)
        {
            previewNode["daytime_lighting"] = preview.DaytimeLighting;
            previewNode["supports_daytime_lighting"] = preview.SupportsDaytimeLighting;
        }
        if (preview.Upscaler != "off" || preview.SupportsFsrUpscaling)
        {
            previewNode["upscaler"] = preview.Upscaler;
            previewNode["upscale_mode"] = preview.UpscaleMode;
            // The planner takes the percent as a JSON number and only "auto" as text.
            previewNode["upscale_sharpness"] =
                int.TryParse(preview.UpscaleSharpness, out var percent)
                ? JsonValue.Create(percent)
                : JsonValue.Create(preview.UpscaleSharpness);
            previewNode["fsr_version"] = preview.FsrVersion;
            previewNode["supports_fsr_upscaling"] = preview.SupportsFsrUpscaling;
        }
        var visuals = BuildVisuals(options);
        if (visuals != null) request["visuals"] = visuals;
        return GameRunner.SerializeLaunchProfile(request);
    }

    private static JsonObject? BuildVisuals(Mw3RePlanningOptions options)
    {
        if (options.PomQuality is not null)
        {
            if (options.PomQuality is not ("off" or "low" or "high"))
                throw new InvalidDataException("Unknown native POM quality.");
            if (options.PomQuality == "off")
                return null;
            return new JsonObject { ["pom"] = true, ["pom_quality"] = options.PomQuality };
        }
        return options.Pom ? new JsonObject { ["pom"] = true } : null;
    }

    private static JsonArray Paths(IEnumerable<string> paths) =>
        new(paths.Select(path => (JsonNode?)JsonValue.Create(path)).ToArray());
}
