using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.Json;

namespace MW3RemasterLauncher.Core;

/// <summary>
/// A launch refused because a game on this launcher's profiles is still running. Thrown by
/// <see cref="NativeGameRunner.Launch"/>; the message names the running process.
/// </summary>
public sealed class GameAlreadyRunningException : InvalidOperationException
{
    public GameAlreadyRunningException(IReadOnlyList<int> running)
        : base(NativeGameRunner.GameAlreadyRunningMessage(running)) { }
}

/// <summary>
/// Starts MW3-RE Native with the player's saved settings.
/// </summary>
/// <remarks>
/// Owner decision 2026-11-15: MW3-RE Native is the launcher's default runtime. It is not the
/// trusted B2/C activation route. The runtime folder is integrity-checked by
/// <see cref="Mw3ReRuntimeContract.ReadStructure"/> (every pinned file is hashed), and the Python
/// planner shipped with the launcher remains the only producer of game arguments.
/// </remarks>
public sealed class NativeGameRunner
{
    /// <summary>Installed folder name, next to the launcher executable.</summary>
    public const string RuntimeFolder = "NativePreview";
    public const string PlannerFolder = "Planner";

    public const string ModularExtraArgumentsRefusal =
        "Turn off the MW3-RE modular content profile before running an AI Arena match or replay.";

    public static bool UsesBundledMw3Re(string applicationDirectory)
    {
        var marker = Path.Combine(applicationDirectory, "launcher-installation.json");
        if (File.Exists(marker))
        {
            using var document = JsonDocument.Parse(LauncherUpdates.ReadMetadata(marker));
            if (document.RootElement.TryGetProperty("native_runtime", out var runtime) &&
                runtime.GetString() == "mw3-re")
                return true;
        }

        return File.Exists(Path.Combine(applicationDirectory, RuntimeFolder, "runtime.json"));
    }

    public string RequireBundledMw3Re()
    {
        var root = FindRuntimeRoot() ?? throw new FileNotFoundException(
            "The bundled MW3-RE runtime is missing. Repair the Core Critical installation.");
        var planner = Path.Combine(_basePath, PlannerFolder, "mw3_re_launch.py");
        if (!File.Exists(planner))
            throw new FileNotFoundException("The MW3-RE planner is missing. Repair the Core Critical installation.", planner);
        return root;
    }

    public const string ProfileId = "native-preview";
    /// <summary>
    /// The MW3-RE games running on this launcher's profiles (NativeGameSession.RunningGames), or none when
    /// the PC can't be asked: the check is a guard, and a PC where it cannot look still plays.
    /// </summary>
    public static IReadOnlyList<int> RunningGamesOrNone(string dataRoot, Action<string>? log)
    {
        try
        {
            return NativeGameSession.RunningGames(ProfilesRoot(dataRoot));
        }
        catch (Exception error) when (error is System.Management.ManagementException or
            System.Runtime.InteropServices.COMException or UnauthorizedAccessException)
        {
            log?.Invoke("Running-game check skipped: " + error.Message);
            return Array.Empty<int>();
        }
    }

    public static string GameAlreadyRunningMessage(IReadOnlyList<int> running) =>
        "MechWarrior 3 is still running (process " + string.Join(", ", running) + "). Switch to it with Alt+Tab, " +
        "or close it, before starting another. If it has no window, end mw3.exe with that process number in " +
        "Task Manager's Details tab.";

    // Every game's save folder, the standard profile's and each modular content profile's (ModProfiles.Launch).
    public static string ProfilesRoot(string dataRoot) => Path.GetFullPath(Path.Combine(dataRoot, "mw3-re", "profiles"));
    public static string StandardWriteDirectory(string dataRoot) =>
        Path.GetFullPath(Path.Combine(ProfilesRoot(dataRoot), ProfileId));

    /// <summary>The save folder of the game the player's current settings would launch.</summary>
    public static string NextLaunchWriteDirectory(LauncherSettings settings, string dataRoot) =>
        string.IsNullOrWhiteSpace(settings.ModularContentProfile)
            ? StandardWriteDirectory(dataRoot)
            : ModProfiles.WriteDirectory(dataRoot, settings.ModularContentProfile);

    public ProcessStartInfo ContentReportCommand(string gameDirectory, string packLibrary)
    {
        var root = FindRuntimeRoot() ?? throw new FileNotFoundException("The bundled runtime is missing.");
        var contract = Mw3ReRuntimeContract.ReadStructure(root);
        return CreateContentReportCommand(contract.Executable, gameDirectory,
            StandardWriteDirectory(_dataRoot), packLibrary);
    }

    public static ProcessStartInfo CreateContentReportCommand(string executable, string gameDirectory,
        string writeDirectory, string packLibrary)
    {
        var start = new ProcessStartInfo(Path.GetFullPath(executable))
        {
            UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
            WorkingDirectory = Path.GetDirectoryName(Path.GetFullPath(executable))!
        };
        foreach (var argument in new[] { "--content-report", "--install", Path.GetFullPath(gameDirectory),
            "--write-dir", Path.GetFullPath(writeDirectory), "--pack-library", Path.GetFullPath(packLibrary) })
            start.ArgumentList.Add(argument);
        return start;
    }
    /// <summary>The largest scenery distance the native runtime accepts in this release.</summary>
    public const int MaxDrawDistance = 3200;

    private readonly string _basePath;
    private readonly string _dataRoot;

    public NativeGameRunner(string basePath, string? dataRoot = null)
    {
        _basePath = basePath;
        _dataRoot = dataRoot ?? LauncherPaths.DataRoot;
    }

    public string? LastLogPath { get; private set; }
    public string? LastRuntimeVersion { get; private set; }

    /// <summary>
    /// Milliseconds from process start to the game's first frame in the latest launch, or
    /// null when it never drew one. Problems logged before it are startup noise.
    /// </summary>
    public long? LastFirstFrameMilliseconds { get; private set; }
    public Task<int>? LastSessionCompletion { get; private set; }
    public bool LastRestartReplacementMissing { get; private set; }

    /// <summary>
    /// Set while the player chose "Start without packs" at startup. The saved pack folder may
    /// come back later in that session (a drive is plugged in), but the game must still start
    /// with stock content, as the launcher shows.
    /// </summary>
    public bool PacksOffForSession { get; set; }

    public static Mw3ReWindowMode WindowModeForSettings(string savedWindowMode) => savedWindowMode switch
    {
        "windowed" => Mw3ReWindowMode.Windowed,
        "fullscreen" => Mw3ReWindowMode.Fullscreen,
        "fullscreen_windowed" => Mw3ReWindowMode.Borderless,
        _ => throw new InvalidOperationException("Choose a supported window mode.")
    };

    /// <summary>
    /// The contract of the runtime the next launch would use, or null when it is missing or
    /// unreadable: launching reports that, so a screen that only asks what the runtime supports
    /// need not. Hashes every runtime file, so call it off the UI thread.
    /// </summary>
    public static Mw3ReRuntimeContract? TryReadSelectedContract(string basePath, string? dataRoot)
    {
        try
        {
            var root = Mw3ReUpdateLayout.ResolveRuntimeRoot(basePath, dataRoot, gateHeld: false);
            return string.IsNullOrEmpty(root) ? null : Mw3ReRuntimeContract.ReadStructure(root);
        }
        catch (Exception)
        {
            return null;
        }
    }

    /// <summary>The active verified MW3-RE runtime folder, or the bundled one when no update is active.</summary>
    public string? FindRuntimeRoot() => Mw3ReUpdateLayout.ResolveRuntimeRoot(_basePath, _dataRoot, gateHeld: false);

    public string FindPlannerPython()
    {
        var bundled = Path.Combine(_basePath, "Tools", "PlannerPython", "python.exe");
        if (File.Exists(bundled))
        {
            PackStorage.EnsureNoLinks(bundled);
            if (!D7VkRunner.CanPrepareNativeAssets(bundled, requirePillow: false))
                throw new InvalidDataException("The bundled planner Python is incomplete. Repair the Core Critical installation.");
            return bundled;
        }

        var runtimeDirectory = Path.Combine(_basePath, "Runtime");
        var legacyPython = File.Exists(Path.Combine(runtimeDirectory, "runtime.json"))
            ? NativeRuntimeLayout.ReadRoot(runtimeDirectory).Python
            : null;
        return legacyPython ?? D7VkRunner.FindPythonExecutable(requirePython311: true)
            ?? throw new FileNotFoundException("MW3-RE needs Python 3.11 or newer. Repair the Core Critical installation.");
    }

    /// <summary>
    /// MW3-RE supports 800, 1200, 1600, 2400 and 3200 without reducing saved choices.
    /// Unknown values are refused before launch.
    /// </summary>
    public static int PreviewDrawDistance(int savedDrawDistance, out bool reduced)
    {
        reduced = false;
        if (savedDrawDistance is not (800 or 1200 or 1600 or 2400 or 3200))
            throw new InvalidOperationException(
                "Choose a scenery distance of 800, 1200, 1600, 2400 or 3200 for MW3-RE.");
        return savedDrawDistance;
    }

    /// <summary>Split the enabled packs into the two kinds the native runtime reads.</summary>
    public static (List<string> Models, List<string> Environments) SelectPreviewPacks(IEnumerable<string> activeModDirs) =>
        SelectPreviewPacks(activeModDirs, null);

    public static (List<string> Models, List<string> Environments) SelectPreviewPacks(
        IEnumerable<string> activeModDirs, List<string>? scenery)
    {
        var models = new List<string>();
        var environments = new List<string>();
        foreach (var directory in activeModDirs)
        {
            string root;
            PackManifest manifest;
            try
            {
                root = Path.GetFullPath(PackStorage.CanonicalPackRoot(directory));
                manifest = PackStorage.ReadManifest(Path.Combine(root, "pack.json"));
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException or
                ArgumentException or NotSupportedException)
            {
                // An unreadable optional pack must not prevent the native session from starting.
                continue;
            }
            // UI packs are selected separately; music and cinematic packs use other content steps.
            if (manifest.SchemaVersion != 2) continue;
            if (manifest.NativePayload?.Profile == "prepared-native-v1") models.Add(root);
            else if (manifest.NativePayload?.Profile == "prepared-environment-v1") environments.Add(root);
            else if (manifest.NativePayload?.Profile == "prepared-scenery-v1") scenery?.Add(root);
        }
        return (models, environments);
    }

    /// <summary>Return enabled prepared UI packs for the native planner to validate and route.</summary>
    public static List<string> SelectUiPacks(IEnumerable<string> activeModDirs, Action<string>? log = null)
    {
        var result = new List<string>();
        foreach (var directory in activeModDirs)
        {
            try
            {
                var root = Path.GetFullPath(PackStorage.CanonicalPackRoot(directory));
                var manifest = PackStorage.ReadManifest(Path.Combine(root, "pack.json"));
                if (manifest.SchemaVersion == 2 && manifest.NativePayload?.Profile == UiPack.Profile)
                    result.Add(root);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException or
                JsonException or ArgumentException or NotSupportedException)
            {
                log?.Invoke("Pack left out; UI pack could not be read: " + directory +
                    " (" + error.Message + ")");
            }
        }
        return result;
    }

    /// <summary>The planner validates named skin packs against the selected native meshes.</summary>
    public static List<string> SelectSkinPacks(IEnumerable<string> activeModDirs, Action<string>? log = null)
    {
        var result = new List<string>();
        foreach (var directory in activeModDirs)
        {
            try
            {
                var root = Path.GetFullPath(PackStorage.CanonicalPackRoot(directory));
                var manifest = PackStorage.ReadManifest(Path.Combine(root, "pack.json"));
                if (manifest.SchemaVersion == 2 && manifest.NativePayload?.Profile == "prepared-skins-v1")
                    result.Add(root);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException or
                JsonException or ArgumentException or NotSupportedException)
            {
                log?.Invoke("Pack left out; skin pack could not be read: " + directory +
                    " (" + error.Message + ")");
            }
        }
        return result;
    }

    /// <summary>Map the saved antialiasing text to the planner's typed choice.</summary>
    public static Mw3ReAntialiasing PreviewAntialiasing(string saved) => saved switch
    {
        "off" => Mw3ReAntialiasing.Off,
        "fxaa" => Mw3ReAntialiasing.Fxaa,
        "2" => Mw3ReAntialiasing.Two,
        "4" => Mw3ReAntialiasing.Four,
        "8" => Mw3ReAntialiasing.Eight,
        _ => throw new InvalidOperationException("Unknown antialiasing setting: " + saved)
    };

    /// <summary>
    /// The 19 movies MechWarrior 3 1.2 plays (the runtime's shape table,
    /// runtime/mw3-re/src/mech3/movie_shape_table.cpp), each checked with its HD clip against the
    /// runtime (#559 for the intro, #787 for the others). A movie not listed keeps playing the
    /// original.
    /// </summary>
    public static readonly IReadOnlyList<string> CheckedHdMovies = new[]
    {
        "intro", "campaign", "c1", "c1m1", "c1m2", "c1m3", "c1m4", "c2", "c2m1", "c2m2", "c2m3", "c2m4",
        "c3", "c3m1", "c3m2", "c3m4", "c3m5", "c3m6", "c4win"
    };

    /// <summary>
    /// The <c>--hd-movie NAME PATH</c> pairs for the "Upscaled cutscenes" setting (#625): each checked
    /// movie that an enabled cinematics pack has an HD clip for. Empty, with a log line saying why,
    /// when the runtime can't take them or a path can't be passed.
    /// </summary>
    public static List<string> HdMovieArguments(IEnumerable<string> activeModDirs, bool runtimeSupportsHdMovies,
        Action<string> log)
    {
        var arguments = new List<string>();
        foreach (var name in CheckedHdMovies)
        {
            // A damaged pack is skipped so a valid clip in a lower-priority pack can still be used.
            var clip = CinematicPack.FindLibraryClip(activeModDirs, name, (root, error) =>
                log("Upscaled " + name + " from " + Path.GetFileName(root) + " not used: " + error.Message));
            if (clip == null) continue;
            if (!runtimeSupportsHdMovies)
            {
                log("Upscaled cutscenes unavailable; the installed MW3-RE runtime does not support HD movies.");
                return new List<string>();
            }
            var path = Path.GetFullPath(clip.Source);
            // The runtime gets its command line in the system code page and its decoder then reads the
            // path as UTF-8 (hd_movie_mf.cpp, local_file_path), so only ASCII reaches it unchanged; an
            // accented code-page character would arrive as invalid UTF-8 and be refused there.
            var pathIsAscii = path.All(character => character < 128);
            if (!pathIsAscii)
            {
                log("Upscaled " + name + " not used; its path has non-ASCII characters. Move the pack storage to an ASCII path.");
                continue;
            }
            arguments.AddRange(new[] { "--hd-movie", name, path });
        }
        return arguments;
    }

    /// <summary>
    /// Checks whether any installed pack in the library contains a schema 3 gameplay or visuals section.
    /// When at least one such pack is installed, the launcher passes --pack-library &lt;folder&gt;
    /// to the native runtime (#646).
    /// </summary>
    public static bool HasInstalledRuntimePack(string packLibraryRoot, out string modsFolder)
    {
        modsFolder = PackLibrary.ModsRoot(packLibraryRoot, GameCatalog.Mw3);
        if (!Directory.Exists(modsFolder)) return false;

        // Admission may clear a stale development receipt beside a released pack, which
        // belongs under the same pack storage lock that pack mutations use.
        using var storageLock = PackStorage.Lock(modsFolder);
        foreach (var dir in Directory.GetDirectories(modsFolder))
        {
            if (Path.GetFileName(dir).StartsWith('.')) continue;
            var manifestFile = Path.Combine(dir, "pack.json");
            if (!File.Exists(manifestFile)) continue;
            try
            {
                var manifest = LocalStudioDevelopment.ReadAdmittedManifest(modsFolder, dir);
                if (manifest.SchemaVersion == 3 && (manifest.Gameplay != null || manifest.Visuals != null) &&
                    string.Equals(Path.GetFileName(dir), manifest.Id, StringComparison.Ordinal))
                {
                    return true;
                }
            }
            catch
            {
                // Broken or unreadable manifests do not qualify
            }
        }
        return false;
    }

    public static IReadOnlyList<string> PackLibraryArguments(string packLibraryRoot)
    {
        if (HasInstalledRuntimePack(packLibraryRoot, out var folder))
            return new[] { "--pack-library", folder };
        return Array.Empty<string>();
    }

    public static IReadOnlyList<string> GameplayLaunchArguments(string packLibraryRoot) =>
        new[] { "--launcher-ticks" }.Concat(PackLibraryArguments(packLibraryRoot)).ToArray();

    /// <summary>The pack-library arguments for one launch: none without packs or the folder.</summary>
    public static IReadOnlyList<string> LaunchPackLibraryArguments(LauncherSettings settings,
        string dataRoot, bool packsOffForSession)
    {
        if (packsOffForSession) return Array.Empty<string>();
        var packLibrary = PackLibrary.Resolve(settings, dataRoot);
        if (!packLibrary.IsAvailable) return Array.Empty<string>();
        return PackLibraryArguments(packLibrary.Root);
    }

    public sealed record LaunchPackSelection(IReadOnlyList<string> ActiveDirectories,
        IReadOnlyList<string> Models, IReadOnlyList<string> Environments,
        IReadOnlyList<string> UiPacks, IReadOnlyList<string> SkinPacks,
        IReadOnlyList<string> Scenery, IReadOnlyList<string> LibraryArguments);

    /// <summary>The pack selection used by native launch, before starting any process.</summary>
    public static LaunchPackSelection SelectLaunchPacks(LauncherSettings settings, string dataRoot,
        bool packsOffForSession, IEnumerable<string> activeModDirs, string runtimeExecutable,
        Action<string>? log = null)
    {
        if (packsOffForSession) return new([], [], [], [], [], [], []);
        // One manifest snapshot serves every legacy selector and the library preflight.
        // Only development packs pay for payload admission and a tested-runtime digest.
        var library = PackLibrary.Resolve(settings, dataRoot);
        var libraryModsRoot = library.IsAvailable ? PackLibrary.ModsRoot(library.Root, GameCatalog.Mw3) : null;
        // Hold the existing selection lock for a stable manifest snapshot. Admission
        // is read-only; helper cleanup runs separately during storage recovery.
        using var storageLock = libraryModsRoot is not null && Directory.Exists(libraryModsRoot)
            ? PackStorage.Lock(libraryModsRoot) : null;
        var manifests = new Dictionary<string, PackManifest?>(StringComparer.OrdinalIgnoreCase);
        var legacyDirectories = new List<string>();
        var models = new List<string>();
        var environments = new List<string>();
        var uiPacks = new List<string>();
        var skinPacks = new List<string>();
        var scenery = new List<string>();
        PackManifest Read(string directory)
        {
            try
            {
                return LocalStudioDevelopment.ReadAdmittedManifest(
                    Path.GetDirectoryName(Path.GetFullPath(directory))!, directory, runtimeExecutable);
            }
            catch (InvalidDataException error) when (LocalStudioDevelopment.IsDevelopmentRefusal(error))
            {
                throw new InvalidOperationException(error.Message, error);
            }
        }
        foreach (var directory in activeModDirs)
        {
            var fullDirectory = Path.GetFullPath(directory);
            PackManifest? manifest;
            try { manifest = Read(fullDirectory); }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException
                or ArgumentException or NotSupportedException)
            {
                // Preserve ordinary optional-pack read failures. Development refusals have
                // already become explicit launch failures in Read above.
                manifest = null;
            }
            manifests[fullDirectory] = manifest;
            if (manifest?.SchemaVersion == 3) continue;
            // Soundtracks and movies use the legacy list too; a schema 3 development pack
            // must not make their ordinary readers suppress a lower-priority optional pack.
            legacyDirectories.Add(directory);
            if (manifest?.SchemaVersion != 2) continue;
            string root;
            try { root = Path.GetFullPath(PackStorage.CanonicalPackRoot(directory)); }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException
                or ArgumentException or NotSupportedException)
            {
                log?.Invoke("Pack left out; optional pack could not be read: " + directory + " (" + error.Message + ")");
                continue;
            }
            switch (manifest.NativePayload?.Profile)
            {
                case "prepared-native-v1": models.Add(root); break;
                case "prepared-environment-v1": environments.Add(root); break;
                case "prepared-scenery-v1": scenery.Add(root); break;
                case UiPack.Profile: uiPacks.Add(root); break;
                case SkinPack.Profile: skinPacks.Add(root); break;
            }
        }
        IReadOnlyList<string> libraryArguments = Array.Empty<string>();
        if (!packsOffForSession && library.IsAvailable)
        {
            var modsRoot = libraryModsRoot!;
            var hasRuntimePack = false;
            if (Directory.Exists(modsRoot))
                foreach (var directory in Directory.GetDirectories(modsRoot))
                {
                    if (Path.GetFileName(directory).StartsWith('.')) continue;
                    PackManifest? manifest;
                    try
                    {
                        if (!manifests.TryGetValue(Path.GetFullPath(directory), out manifest))
                            manifest = Read(directory);
                    }
                    catch (InvalidOperationException error) when (error.InnerException is InvalidDataException refusal
                        && LocalStudioDevelopment.IsDevelopmentRefusal(refusal)) { throw; }
                    catch { continue; } // Broken ordinary library packs do not qualify.
                    if (manifest?.SchemaVersion == 3 && (manifest.Gameplay != null || manifest.Visuals != null)
                        && string.Equals(Path.GetFileName(directory), manifest.Id, StringComparison.Ordinal))
                        hasRuntimePack = true;
                    // Never stop at the first ordinary schema 3 pack: native discovery gets
                    // the whole library, including reserved packs absent from activeModDirs.
                }
            if (hasRuntimePack) libraryArguments = new[] { "--pack-library", modsRoot };
        }
        return new(legacyDirectories, models, environments, uiPacks, skinPacks, scenery, libraryArguments);
    }

    /// <summary>Project saved choices and prepared inputs; the planner applies shadow dependencies.</summary>
    public static Mw3RePlanningOptions PlanningOptionsForSettings(LauncherSettings settings,
        Mw3ReRuntimeContract contract, int drawDistance, IReadOnlyList<string> models,
        IReadOnlyList<string> environments, string? headlightBindings,
        IReadOnlyList<string>? uiPacks = null, IReadOnlyList<string>? skinPacks = null,
        IReadOnlyList<string>? sceneryPacks = null)
    {
        var selectedUiPacks = uiPacks ?? Array.Empty<string>();
        if (settings.MechNormalMaps is not ("off" or "light" or "normal" or "strong" or "ultra"))
            throw new InvalidOperationException("Unknown mech normal map level: " + settings.MechNormalMaps);
        if (settings.NightVisibility is not ("off" or "low" or "medium" or "high"))
            throw new InvalidOperationException("Unknown night visibility level: " + settings.NightVisibility);
        var upscaling = GraphicsPreferences.SavedUpscaling(settings);
        return new Mw3RePlanningOptions
        {
            Width = settings.Width,
            Height = settings.Height,
            Antialiasing = PreviewAntialiasing(settings.AntiAliasing),
            AnisotropicFiltering = settings.AnisotropicFiltering,
            WindowMode = WindowModeForSettings(settings.WindowMode),
            RenderThread = settings.RenderThread,
            Vsync = settings.Vsync,
            Lighting = Mw3ReLighting.Normal,
            Pom = settings.PomQuality is "low" or "high",
            PomQuality = settings.PomQuality switch
            {
                "off" => null,
                "low" or "high" => settings.PomQuality,
                _ => throw new InvalidOperationException("Unknown parallax occlusion mapping quality: " + settings.PomQuality)
            },
            // The environment switch stays a support override for a saved "on".
            DiskCache = settings.LoadCache && Environment.GetEnvironmentVariable("MW3_DISK_CACHE") != "0",
            Preview = new Mw3RePreviewOptions
            {
                DrawDistance = drawDistance,
                ModelPacks = models,
                SkinPacks = skinPacks ?? Array.Empty<string>(),
                EnvironmentPacks = environments,
                SceneryPacks = sceneryPacks ?? Array.Empty<string>(),
                UiPacks = selectedUiPacks,
                // The launcher has no HUD setting; UI artwork needs this HUD, otherwise the
                // runtime profile's saved cc_hud and cc_hud_text settings must apply.
                Hud = selectedUiPacks.Count > 0 ? "core-critical" : null,
                HudText = selectedUiPacks.Count > 0 ? true : null,
                DynamicLighting = settings.DynamicLighting,
                // Preserve the request so the planner can report why shadows were suppressed.
                Shadows = settings.Shadows,
                WaterDetail = settings.WaterDetail,
                CloudDetail = settings.CloudDetail,
                Headlights = settings.Headlights && settings.DynamicLighting,
                HeadlightBindings = headlightBindings,
                StockEffectCatalog = contract.FindDeclaredFile("resources/stock-effect-lights.bin"),
                StockHeadlightCatalog = contract.FindDeclaredFile("resources/stock-headlights.bin"),
                // An older runtime refuses the unknown flag, so send the level only when declared.
                MechNormalMaps = contract.SupportsMechNormalMaps ? settings.MechNormalMaps : null,
                // Same reason: an older runtime would refuse --cc-missile-exhaust.
                MissileExhaust = contract.SupportsMissileExhaust ? settings.MissileExhaust : null,
                EnhancedExplosions = settings.EnhancedExplosions,
                SupportsEnhancedExplosions = contract.SupportsEnhancedExplosions,
                BlastSheets = contract.FindVerifiedBlastSheetsDirectory(),
                WorldRain = settings.WorldRain,
                SupportsWorldRain = contract.SupportsWorldRain,
                CanopyDrops = settings.CanopyDrops,
                SupportsCanopyDrops = contract.SupportsCanopyDrops,
                PerformanceMonitor = settings.PerformanceMonitor,
                SupportsPerformanceMonitor = contract.SupportsPerformanceMonitor,
                NightVisibility = settings.NightVisibility,
                SupportsNightVisibility = contract.SupportsNightVisibility,
                DaytimeLighting = settings.DaytimeLighting && settings.DynamicLighting,
                SupportsDaytimeLighting = contract.SupportsDaytimeLighting,
                Upscaler = upscaling.Upscaler,
                UpscaleMode = upscaling.Mode,
                UpscaleSharpness = upscaling.Sharpness,
                FsrVersion = upscaling.FsrVersion,
                SupportsFsrUpscaling = contract.SupportsFsrUpscaling
            }
        };
    }

    /// <summary>Plan and start one MW3-RE session; the caller owns the returned process.</summary>
    public Process Launch(LauncherSettings settings, IEnumerable<string> activeModDirs, Action<string>? log = null,
        IReadOnlyList<string>? extraArguments = null)
    {
        // Every launch (PLAY, arena matches, replays) comes through here: never a second game beside one the
        // launcher lost track of, for example after a restart it could not follow (issue 854). Checked before
        // anything of this launch exists, so a refused launch leaves no session folder.
        // The check runs before this session's log exists, so a skipped check is captured
        // here and written through Log once that exists, where it reaches mw3-re.log.
        string? skippedCheck = null;
        var running = RunningGamesOrNone(_dataRoot, line => skippedCheck = line);
        if (running.Count > 0) throw new GameAlreadyRunningException(running);
        var session = Path.Combine(_dataRoot, "sessions", Guid.NewGuid().ToString("N"));
        // Guards the pending-log buffer shared by process reader threads and the launch thread.
        var logLock = new object();
        Directory.CreateDirectory(session);
        var logPath = Path.Combine(session, "mw3-re.log");
        var pendingLog = new List<string>();
        var logCreated = false;
        var launchClock = Stopwatch.StartNew();
        void Log(string line)
        {
            lock (logLock)
            {
                if (!logCreated) pendingLog.Add(line);
                else File.AppendAllText(logPath, line + Environment.NewLine);
            }
            // Lines arrive on process reader threads; a failing UI callback must not stop the
            // game's output from reaching the session log.
            try { log?.Invoke(line); }
            catch (Exception error) { Debug.WriteLine("Native log callback failed: " + error.Message); }
        }
        if (skippedCheck != null) Log(skippedCheck);

        void PublishLog()
        {
            lock (logLock)
            {
                if (!logCreated)
                {
                    File.WriteAllText(logPath, "MW3-RE, launcher " +
                        PlaytestDiagnostics.LauncherVersionString(typeof(NativeGameRunner).Assembly) + Environment.NewLine +
                        string.Join(Environment.NewLine, pendingLog) + Environment.NewLine);
                    pendingLog.Clear();
                    logCreated = true;
                }
                LastLogPath = logPath;
            }
        }

        LastRuntimeVersion = null;
        LastFirstFrameMilliseconds = null;
        LastSessionCompletion = null;
        LastRestartReplacementMissing = false;
        NativeSessionDiagnosticsBaseline? baseline = null;
        // Keep updates and pack changes out of the active MW3-RE session.
        var gate = GameUpdateGate.Acquire(_dataRoot);
        try
        {
            Log("Startup: Checking game files...");
            var process = Start(settings, activeModDirs, line =>
                Log($"{line} [launcher elapsed {launchClock.ElapsedMilliseconds} ms]"), session,
                capturedBaseline => baseline = capturedBaseline, extraArguments);
            PublishLog();
            ObserveSession(process, string.IsNullOrWhiteSpace(settings.ModularContentProfile)
                ? Path.Combine(session, "native-ready") : null, Log, gate, baseline, session);
            return process;
        }
        catch (Exception error)
        {
            gate.Dispose();
            Log("ERROR: " + error.Message);
            PublishLog();
            throw;
        }
    }

    private void ObserveSession(Process process, string? readyFile, Action<string> log,
        FileStream gate, NativeSessionDiagnosticsBaseline? baseline, string session)
    {
        CancellationTokenSource? readinessCancellation = null;
        Task readiness = Task.CompletedTask;
        void ObserveProcess(Process observed)
        {
            LastFirstFrameMilliseconds = null;
            if (readyFile == null) return;
            readinessCancellation = new CancellationTokenSource();
            readiness = ObserveReadinessAsync(observed, readyFile, log,
                milliseconds => LastFirstFrameMilliseconds = milliseconds, readinessCancellation.Token);
        }
        async Task StopReadinessAsync()
        {
            if (readinessCancellation == null) return;
            readinessCancellation.Cancel();
            await readiness.ConfigureAwait(false);
            readinessCancellation.Dispose();
            readinessCancellation = null;
        }
        async Task<int> ObserveSessionExitAsync()
        {
            try
            {
                ObserveProcess(process);
                var exit = await NativeGameSession.WaitForCompletionAsync(process, log, ObserveProcess,
                    () => LastRestartReplacementMissing = true, StopReadinessAsync).ConfigureAwait(false);
                // Copy the game's own log on every exit, not only crashes: a session that
                // ran out of video memory can recover and exit cleanly, and Export Report
                // reads this copy, so without it a clean exit exports no game log at all.
                PlaytestDiagnostics.CollectNativeSessionArtifacts(baseline, session);
                return exit;
            }
            finally
            {
                try { await StopReadinessAsync().ConfigureAwait(false); }
                finally { gate.Dispose(); }
            }
        }
        LastSessionCompletion = ObserveSessionExitAsync();
    }

    private Process Start(LauncherSettings settings, IEnumerable<string> activeModDirs, Action<string> log, string session,
        Action<NativeSessionDiagnosticsBaseline>? onBaseline, IReadOnlyList<string>? extraArguments)
    {
        var validation = GameValidator.Validate(settings.GamePath);
        if (!validation.IsValid) throw new InvalidOperationException("Cannot launch game: " + validation.StatusMessage);
        if (!string.IsNullOrWhiteSpace(settings.ModularContentProfile))
        {
            // Modular content profiles launch through ModProfiles.Launch, which builds its own
            // fixed argument list and cannot accept arena or replay flags.
            if (extraArguments is { Count: > 0 })
            {
                throw new InvalidOperationException(ModularExtraArgumentsRefusal);
            }
            LastRuntimeVersion = DescribeExternalRuntimeVersion(settings.ModularRuntimeExecutable);
            var profileProcess = ModProfiles.Launch(settings, validation.GameDirectory, _dataRoot, log,
                writeDir => onBaseline?.Invoke(PlaytestDiagnostics.CaptureNativeBaseline(writeDir)));
            return profileProcess;
        }

        log("Startup: Verifying native runtime...");
        // Launch already holds GameUpdateGate; take one guarded selection snapshot without re-acquiring it.
        var resolved = Mw3ReUpdateLayout.ResolveForLaunch(_basePath, _dataRoot);
        var planner = Path.Combine(_basePath, PlannerFolder, "mw3_re_launch.py");
        if (!File.Exists(planner))
            throw new FileNotFoundException("The MW3-RE planner is missing. Repair the Core Critical installation.", planner);
        var contract = resolved.Contract;
        LastRuntimeVersion = PlaytestDiagnostics.FormatRuntimeVersion(contract);
        var controllerProfile = new ControllerProfiles(_dataRoot).Load();
        if (controllerProfile.Enabled && !contract.SupportsControllerProfiles)
            throw new InvalidOperationException("The installed MW3-RE runtime does not support controller profiles.");
        var launchControls = ReadLaunchControls(contract, _dataRoot, settings);
        var python = FindPlannerPython();

        var drawDistance = PreviewDrawDistance(settings.DrawDistance, out _);
        var packSelection = SelectLaunchPacks(settings, _dataRoot, PacksOffForSession,
            activeModDirs, contract.Executable, log);
        var activePacks = packSelection.ActiveDirectories;
        var models = packSelection.Models;
        var environments = packSelection.Environments;
        var scenery = packSelection.Scenery;
        var uiPacks = packSelection.UiPacks;
        var skinPacks = packSelection.SkinPacks;
        var writeDirectory = StandardWriteDirectory(_dataRoot);
        log("Startup: Preparing controls...");
        var (inputBindings, headlightBindings) = PrepareLaunchControls(launchControls, _dataRoot,
            writeDirectory, validation.GameDirectory, settings, controllerProfile, log, contract);
        var options = PlanningOptionsForSettings(settings, contract, drawDistance, models,
            environments, headlightBindings, uiPacks, skinPacks, scenery);
        if (!contract.SupportsMechNormalMaps)
            log("Mech normal maps: this runtime has no strength setting; using its built-in strength.");
        if (!contract.SupportsMissileExhaust)
            log("Missile exhaust: this runtime has no exhaust setting; the option is not applied.");
        var indeoCodec = GameInstallation.FindVerifiedIndeoCodec(validation.GameDirectory, _dataRoot);
        var request = Mw3ReLaunchRequest.Create(contract, options, validation.GameDirectory, _dataRoot,
            ProfileId, indeoCodec);
        log("Startup: Checking packs and planning native launch...");
        using var plan = RunPlanner(python, planner, request);
        log("Startup: Pack planning complete.");
        if (!plan.RootElement.GetProperty("ok").GetBoolean())
        {
            var reasons = plan.RootElement.GetProperty("reasons").EnumerateArray().Select(item => item.GetString());
            throw new InvalidOperationException("MW3-RE cannot start: " + string.Join("; ", reasons));
        }
        if (plan.RootElement.TryGetProperty("skipped_packs", out var skipped))
            foreach (var item in skipped.EnumerateArray())
            {
                var feature = item.TryGetProperty("feature", out var selectedFeature)
                    ? selectedFeature.GetString() + " left off; " : "Pack left out; ";
                log(feature + item.GetProperty("root").GetString() + " (" +
                    item.GetProperty("reason").GetString() + ")");
            }
        if (plan.RootElement.TryGetProperty("skipped_features", out var skippedFeatures))
            foreach (var item in skippedFeatures.EnumerateArray())
                log(item.GetProperty("feature").GetString() + " unavailable; " +
                    item.GetProperty("reason").GetString());
        // Two enabled mech packs can both supply a chassis; the earlier pack in the list keeps it.
        if (plan.RootElement.TryGetProperty("overridden_models", out var overridden))
            foreach (var item in overridden.EnumerateArray())
                log("Mech " + item.GetProperty("chassis").GetString() + " from " + item.GetProperty("root").GetString() +
                    " left out; using the one from " + item.GetProperty("kept_from").GetString());

        var argv = plan.RootElement.GetProperty("argv").EnumerateArray().Select(item => item.GetString()!).ToList();
        if (controllerProfile.Enabled)
        {
            string controllerPath = NativeControls.ControllerProfilePath(writeDirectory);
            if (!File.Exists(controllerPath))
                throw new InvalidOperationException("The enabled controller profile was not exported for this session.");
            argv.AddRange(NativeControls.ControllerArguments(controllerProfile, controllerPath));
        }
        if (inputBindings != null)
        {
            argv.Add("--cc-input");
            argv.Add(inputBindings);
        }
        // Upscaled cutscenes are optional too: a damaged or locked clip leaves the original movies.
        if (settings.UpscaledCutscenes)
        {
            try
            {
                var hdMovies = HdMovieArguments(activePacks, contract.SupportsHdMovies, log);
                argv.AddRange(hdMovies);
                if (hdMovies.Count > 0) log("Upscaled cutscenes: " + hdMovies.Count / 3 + " HD movie(s) for this launch.");
            }
            // InvalidOperationException: a registry value of the wrong JSON type (JsonNode.GetValue).
            catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException or
                JsonException or InvalidOperationException)
            {
                log("Upscaled cutscenes not used for this launch: " + error.Message);
            }
        }
        // Music is optional: a broken or locked soundtrack file must not stop the game from starting.
        try
        {
            log("Startup: Preparing soundtrack...");
            MusicPack.StageForNative(activePacks, writeDirectory, log);
        }
        catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException or JsonException)
        {
            log("Music pack not used for this launch: " + error.Message);
        }

        var packLibraryArguments = packSelection.LibraryArguments;
        argv.Add("--launcher-ticks");
        argv.AddRange(packLibraryArguments);
        if (packLibraryArguments.Count == 2)
            log("Pack library enabled for schema 3 content packs: " + packLibraryArguments[1]);

        var start = new ProcessStartInfo(argv[0])
        {
            WorkingDirectory = plan.RootElement.GetProperty("working_directory").GetString()!,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true
        };
        ApplyCacheEnvironment(start, plan.RootElement);
        if (scenery.Count > 0) start.Environment.Remove("MW34_SCENERY_PLACEHOLDER");
        // The launcher can show the captured crash and offer a report after the process exits.
        start.Environment["MW3_LAUNCHER_WATCHES"] = "1";
        if (extraArguments is { Count: > 0 })
        {
            foreach (var extraArgument in extraArguments)
            {
                if (extraArgument == null)
                    throw new ArgumentException("Extra launch arguments cannot contain null entries.", nameof(extraArguments));
                argv.Add(extraArgument);
            }
        }
        var readyFile = Path.Combine(session, "native-ready");
        argv.AddRange(new[] { "--ready-file", readyFile });
        foreach (var argument in argv.Skip(1)) start.ArgumentList.Add(argument);
        log($"Starting MW3-RE: {settings.Width}x{settings.Height}, scenery {drawDistance}, " +
            $"{models.Count} model pack(s), {environments.Count} map pack(s).");
        var process = new Process { StartInfo = start };
        process.OutputDataReceived += (_, line) => { if (line.Data != null) log(line.Data); };
        process.ErrorDataReceived += (_, line) => { if (line.Data != null) log(line.Data); };
        Directory.CreateDirectory(writeDirectory);
        onBaseline?.Invoke(PlaytestDiagnostics.CaptureNativeBaseline(writeDirectory));
        if (!process.Start()) throw new InvalidOperationException("MW3-RE did not start.");
        process.BeginOutputReadLine();
        process.BeginErrorReadLine();
        log("MW3-RE PID " + process.Id);
        return process;
    }

    private static string DescribeExternalRuntimeVersion(string executablePath)
    {
        try
        {
            if (!string.IsNullOrWhiteSpace(executablePath))
            {
                var full = Path.GetFullPath(executablePath);
                if (File.Exists(full))
                {
                    var info = FileVersionInfo.GetVersionInfo(full);
                    var version = !string.IsNullOrWhiteSpace(info.ProductVersion) ? info.ProductVersion.Trim()
                        : !string.IsNullOrWhiteSpace(info.FileVersion) ? info.FileVersion.Trim() : null;
                    if (!string.IsNullOrEmpty(version))
                    {
                        var plus = version.IndexOf('+');
                        if (plus >= 0) version = version[..plus].Trim();
                        var label = $"external ({version})";
                        return label.Length <= 80 ? label : label[..80];
                    }
                }
            }
        }
        catch { }
        return "external";
    }

    /// <summary>Run the launch preflight and write-profile projection without starting a process.</summary>
    public static (string? InputBindingsPath, string? HeadlightBindingsPath) PrepareLaunchControls(
        Mw3ReRuntimeContract contract, string dataRoot, string writeDirectory, string gameDirectory,
        LauncherSettings settings, ControllerProfile controllerProfile, Action<string> log) =>
        PrepareLaunchControls(ReadLaunchControls(contract, dataRoot, settings), dataRoot, writeDirectory,
            gameDirectory, settings, controllerProfile, log, contract);

    private static (ControlProfile? Profile, HeadlightBinding? Headlights) ReadLaunchControls(
        Mw3ReRuntimeContract contract, string dataRoot, LauncherSettings settings)
    {
        var profile = NativeControls.LoadSelectedProfile(dataRoot);
        var headlights = settings.DynamicLighting && settings.Headlights
            ? new HeadlightBindings(dataRoot).Load() : null;
        var needsExtendedInput = (profile != null && ControlProfiles.UsesExtendedInputBindings(profile)) ||
            headlights?.Mouse > 0;
        if (needsExtendedInput && !contract.SupportsInputBindings)
            throw new InvalidOperationException(
                "The installed MW3-RE runtime does not support extended input bindings. Update MW3-RE to use this controls layout or mouse headlight binding.");
        return (profile, headlights);
    }

    private static (string? InputBindingsPath, string? HeadlightBindingsPath) PrepareLaunchControls(
        (ControlProfile? Profile, HeadlightBinding? Headlights) bindings, string dataRoot,
        string writeDirectory, string gameDirectory, LauncherSettings settings,
        ControllerProfile controllerProfile, Action<string> log, Mw3ReRuntimeContract contract)
    {
        var inputPath = NativeControls.PrepareLaunch(dataRoot, writeDirectory, gameDirectory,
            settings, bindings.Profile, controllerProfile, log, contract);
        var headlightPath = HeadlightBindings.WriteNativeBinding(writeDirectory, bindings.Headlights);
        return (inputPath, headlightPath);
    }

    /// <summary>Only the planner's typed cache switch may change the child environment.</summary>
    public static void ApplyCacheEnvironment(ProcessStartInfo start, JsonElement plan)
    {
        if (!plan.TryGetProperty("environment", out var environment)) return; // Older planner.
        if (environment.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException("Invalid native cache environment.");
        foreach (var item in environment.EnumerateObject())
        {
            if (item.Name != "MW3_DISK_CACHE" || item.Value.ValueKind != JsonValueKind.String ||
                item.Value.GetString() is not ("0" or "1"))
                throw new InvalidDataException("Unsupported native cache environment.");
            start.Environment[item.Name] = item.Value.GetString();
        }
    }

    /// <summary>
    /// Follows the game's ready/status files (they work even when the GUI native host sends its
    /// stdout to its own log) until the main menu is on screen, logging timings and progress.
    /// </summary>
    public static async Task ObserveReadinessAsync(Process process, string readyFile, Action<string> log,
        Action<long>? onFirstFrame = null, CancellationToken cancellation = default)
    {
        var clock = Stopwatch.StartNew();
        string lastStatus = "";
        bool shown = false, menu = false;
        try
        {
            cancellation.ThrowIfCancellationRequested();
            var startedUtc = process.StartTime.ToUniversalTime();
            while (!cancellation.IsCancellationRequested && !process.HasExited)
            {
                string status = "";
                try
                {
                    var path = readyFile + ".status";
                    if (File.Exists(path) && File.GetLastWriteTimeUtc(path) >= startedUtc)
                    {
                        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read,
                            FileShare.ReadWrite | FileShare.Delete);
                        if (stream.Length <= 4096)
                            status = await new StreamReader(stream).ReadToEndAsync(cancellation).ConfigureAwait(false);
                    }
                }
                catch (IOException) { } // The atomic writer may be replacing the status.
                // Restart children reuse these paths. Snapshot all markers before checking
                // exit, so a child cannot supply a new marker between that check and a read.
                var frameReady = !shown && File.Exists(readyFile) &&
                    File.GetLastWriteTimeUtc(readyFile) >= startedUtc;
                var menuReady = !menu && File.Exists(readyFile + ".menu") &&
                    File.GetLastWriteTimeUtc(readyFile + ".menu") >= startedUtc;
                // A read may finish after exit/cancellation, when a child already owns these
                // paths. Never publish its markers as progress from the departed process.
                if (cancellation.IsCancellationRequested || process.HasExited) return;
                if (status != lastStatus)
                {
                    log(status.Length == 0 ? "Native progress: idle" : "Native progress: " + status);
                    lastStatus = status;
                }
                if (frameReady)
                {
                    shown = true;
                    var firstFrameMilliseconds = clock.ElapsedMilliseconds;
                    onFirstFrame?.Invoke(firstFrameMilliseconds);
                    log($"Native first frame: {firstFrameMilliseconds} ms after process start");
                }
                if (menuReady)
                {
                    menu = true;
                    log($"Native menu ready: {clock.ElapsedMilliseconds} ms after process start");
                    return;  // Startup is over; later mission loads show in the game itself.
                }
                await Task.Delay(100, cancellation).ConfigureAwait(false);
            }
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested) { }
        catch (ObjectDisposedException) { } // Session teardown can close the observed handle.
        catch (InvalidOperationException) { } // Process.Close/Dispose can also detach its process.
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            log("Native readiness observation ended: " + error.Message);
        }
    }

    /// <summary>Run the shipped planner in isolated mode and parse its one JSON result.</summary>
    private static JsonDocument RunPlanner(string python, string planner, string request)
    {
        // -I ignores the user's Python environment and the current directory, so only the shipped
        // planner module is imported.
        const string Script = "import sys, json; sys.path.insert(0, sys.argv[1]); import mw3_re_launch; " +
                              "print(json.dumps(mw3_re_launch.plan_json(sys.stdin.read())))";
        var start = new ProcessStartInfo(python)
        {
            UseShellExecute = false,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8
        };
        foreach (var argument in new[] { "-I", "-c", Script, Path.GetDirectoryName(planner)! })
            start.ArgumentList.Add(argument);
        using var process = Process.Start(start) ?? throw new InvalidOperationException("The planner did not start.");
        // Read both pipes asynchronously so the timeout below can still fire if the planner hangs;
        // a blocking read would keep the launch (and its update gate) waiting forever.
        var output = process.StandardOutput.ReadToEndAsync();
        var errors = process.StandardError.ReadToEndAsync();
        process.StandardInput.Write(request);
        process.StandardInput.Close();
        if (!process.WaitForExit(30000))
        {
            process.Kill(entireProcessTree: true);
            throw new TimeoutException("The MW3-RE planner did not finish.");
        }
        process.WaitForExit(); // Let the asynchronous readers reach end of stream.
        if (process.ExitCode != 0)
        {
            // The planner reports invalid choices as a ValueError on its last error line.
            var last = errors.Result.Split('\n', StringSplitOptions.RemoveEmptyEntries).LastOrDefault()?.Trim();
            throw new InvalidOperationException("The MW3-RE settings were refused: " + (last ?? "planner error"));
        }
        return JsonDocument.Parse(output.Result);
    }
}
