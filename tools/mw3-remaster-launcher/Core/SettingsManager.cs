using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Windows;

namespace MW3RemasterLauncher.Core
{
    public class LauncherSettings
    {
        public string GamePath { get; set; } = string.Empty;
        public int Width { get; set; } = 1920;
        public int Height { get; set; } = 1080;
        public string WindowMode { get; set; } = "fullscreen_windowed"; // "fullscreen", "fullscreen_windowed", "windowed"
        public bool Fullscreen { get; set; } = true;
        public string AntiAliasing { get; set; } = "fxaa"; // "off", "fxaa", "2", "4", "8"
        public int AnisotropicFiltering { get; set; } = 16; // 1, 2, 4, 8, 16
        public int DrawDistance { get; set; } = 800; // 800, 1200, 1600, 2400, 3200
        public int FogDistance { get; set; } = 1100; // Retained for settings-file compatibility.
        public bool LocalCdAudio { get; set; } = true;
        public string MusicTrack2 { get; set; } = string.Empty;
        public string MusicTrack3 { get; set; } = string.Empty;
        public int CdAudioVolume { get; set; } = 80;
        public bool InstantReplay { get; set; } = false;
        public bool PerformanceMonitor { get; set; } = false;
        // Draws on a second thread, so the game can prepare the next frame meanwhile (#252).
        public bool RenderThread { get; set; } = true;
        public bool Vsync { get; set; } = false;
        // On by default: it does nothing until an enabled cinematics pack supplies an HD clip (#625).
        public bool UpscaledCutscenes { get; set; } = true;
        public bool Headlights { get; set; } = false;
        public bool DynamicLighting { get; set; } = false;
        public bool Shadows { get; set; } = false;
        // Enabled by default; MW3-RE only turns either feature on when an active
        // environment pack provides its validated role catalog.
        public bool WaterDetail { get; set; } = true;
        public bool CloudDetail { get; set; } = true;
        // Opt-in parallax occlusion mapping quality ("off", "low", "high"). Default off until approved.
        public string PomQuality { get; set; } = "off";
        // Mech normal map strength ("off", "light", "normal", "strong", "ultra"); #771.
        // Light (2x) is the default; settings saved before this option load as Light.
        public string MechNormalMaps { get; set; } = "light";
        // Flames, nozzle glow and sun-shaded smoke trails on flying missiles (#895). On by
        // default, matching the runtime; settings saved before this option load as on.
        public bool MissileExhaust { get; set; } = true;
        // Opt-in enhanced explosions with flipbook blast sheets (#1049, #1050). Default off.
        public bool EnhancedExplosions { get; set; } = false;
        // Opt-in world weather (rain, puddles and reflections) (#1039, #1049). Default off.
        public bool WorldRain { get; set; } = false;
        /// <summary>#1283: brightens dark missions for players who struggle to see them.</summary>
        public string NightVisibility { get; set; } = "off";
        /// <summary>#1446: campaign ammo multiplier; "1" keeps the original counts.</summary>
        // One of "0.5", "1", "1.5", "2" or "3".
        public string AmmoMultiplier { get; set; } = "1";
        /// <summary>#1287: lights every mission as daytime, indoors with near-daylight fill. Needs Dynamic Lighting.</summary>
        public bool DaytimeLighting { get; set; }
        /// <summary>#869: which upscaler draws the 3D world, "off" or "fsr".</summary>
        public string Upscaler { get; set; } = "off";
        // "native", "quality", "balanced" or "performance".
        public string UpscaleMode { get; set; } = "quality";
        // "auto" or one of the launcher's percentages: "0", "25", "50", "80".
        public string UpscaleSharpness { get; set; } = "auto";
        // "auto" uses FSR 4 where the graphics card supports it; "3" keeps to FSR 3.1.
        public string FsrVersion { get; set; } = "auto";
        // Opt-in cockpit canopy raindrops when world weather is enabled (#1039, #1049). Default off.
        public bool CanopyDrops { get; set; } = false;
        // Remembers full environment pack hashes under the profile's cache folder so the next
        // launch skips re-hashing unchanged packs. Off (or MW3_DISK_CACHE=0) hashes every start.
        public bool LoadCache { get; set; } = true;
        public string DirectInputJoystickInstanceGuid { get; set; } = string.Empty;
        public string DirectInputJoystickProductName { get; set; } = string.Empty;
        public bool DirectInputJoystickNone { get; set; }
        public bool InitialSetupCompleted { get; set; } = false;
        public bool AutomaticUpdateChecks { get; set; } = false;
        public bool AutomaticAssetPackChecks { get; set; } = false;
        public bool AutomaticCrashReports { get; set; } = false;
        public int ReplayVideoSettingsVersion { get; set; } = 0;
        // 0: saved while the render thread was still off by default; 1: saved since.
        public int RenderThreadSettingsVersion { get; set; } = 0;
        public List<string> ActivePacks { get; set; } = new();
        // Empty keeps the legacy pack root under the launcher data folder.
        public string PackFolder { get; set; } = string.Empty;
        public string ModularContentProfile { get; set; } = string.Empty;
        public string ModularContentTool { get; set; } = string.Empty;
        public string ModularContentStore { get; set; } = string.Empty;
        public string ModularRuntimeExecutable { get; set; } = string.Empty;
        public bool PackSelectionInitialized { get; set; } = false;
        public bool EnvironmentPackSelectionInitialized { get; set; } = false;
        public bool HasAddedToSteam { get; set; } = false;

        // Engine & D7VK options
        public string EngineMode { get; set; } = "remaster"; // "remaster" or "d7vk"
        public string D7VkResolution { get; set; } = "1920x1080 (1080p Widescreen 16:9)";
        public string D7VkAntiAliasing { get; set; } = "Off"; // "Off", "2x MSAA", "4x MSAA", "8x MSAA"
        public string D7VkAnisotropicFiltering { get; set; } = "16x"; // "Game default", "2x", "4x", "8x", "16x"
        public bool D7VkAiTextures { get; set; } = true;
    }

    public class SettingsManager
    {
        private readonly string _settingsPath;
        public string SettingsPath => _settingsPath;
        public string? LoadWarning { get; private set; }
        public LauncherSettings Current { get; private set; }

        public SettingsManager(string basePath, string? dataRoot = null)
        {
            var userDir = dataRoot ?? LauncherPaths.DataRoot;
            Directory.CreateDirectory(userDir);
            _settingsPath = Path.Combine(userDir, "settings.json");
            var legacy = Path.Combine(basePath, "user", "settings.json");
            if (!File.Exists(_settingsPath) && File.Exists(legacy))
            {
                // Copy once. Upgrades must never replace a newer per-user choice.
                File.Copy(legacy, _settingsPath, overwrite: false);
            }
            Current = Load();
        }

        public LauncherSettings Load()
        {
            LoadWarning = null;
            if (File.Exists(_settingsPath))
            {
                try
                {
                    var raw = File.ReadAllText(_settingsPath);
                    var settings = JsonSerializer.Deserialize<LauncherSettings>(raw)
                        ?? throw new JsonException("Settings are empty.");
                    settings.ActivePacks ??= new List<string>();
                    // Existing users have already configured their launcher.
                    // Newly saved first-run settings contain the explicit false
                    // marker, so cancelling setup does not count as completing it.
                    using var saved = JsonDocument.Parse(raw);
                    if (!saved.RootElement.TryGetProperty(nameof(LauncherSettings.InitialSetupCompleted), out _))
                        settings.InitialSetupCompleted = true;
                    if (settings.ReplayVideoSettingsVersion < 1) settings.InstantReplay = false;
                    // Older files always contain "RenderThread": false, even if the player never
                    // touched it, so turn it on once. A later choice to turn it off is kept.
                    if (settings.RenderThreadSettingsVersion < 1) settings.RenderThread = true;
                    return settings;
                }
                catch (JsonException ex)
                {
                    // Keep the exact rejected bytes before allowing defaults to save.
                    var backup = _settingsPath + ".unreadable-" + Guid.NewGuid().ToString("N");
                    File.Copy(_settingsPath, backup);
                    LoadWarning = "Saved settings could not be read. Defaults were loaded; the original file is preserved at " + backup + ". " + ex.Message;
                }
            }

            var defaultSettings = new LauncherSettings();
            try
            {
                // Auto-detect primary screen resolution
                defaultSettings.Width = (int)SystemParameters.PrimaryScreenWidth;
                defaultSettings.Height = (int)SystemParameters.PrimaryScreenHeight;
            }
            catch
            {
                defaultSettings.Width = 1920;
                defaultSettings.Height = 1080;
            }

            return defaultSettings;
        }

        public void Save()
        {
            Current.ReplayVideoSettingsVersion = 1;
            Current.RenderThreadSettingsVersion = 1;
            var temporary = _settingsPath + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try
            {
                var json = JsonSerializer.Serialize(Current, new JsonSerializerOptions { WriteIndented = true });
                File.WriteAllText(temporary, json);
                if (File.Exists(_settingsPath)) File.Replace(temporary, _settingsPath, _settingsPath + ".previous");
                else File.Move(temporary, _settingsPath);
            }
            catch (Exception ex) when (ex is IOException || ex is UnauthorizedAccessException)
            {
                throw new IOException("Your launcher settings could not be saved to " + _settingsPath + ". " + ex.Message, ex);
            }
            finally { if (File.Exists(temporary)) File.Delete(temporary); }
        }
    }
}
