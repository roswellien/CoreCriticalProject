using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Runtime.Versioning;
using System.Text;
using System.Text.Json;
using Microsoft.Win32;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Identifies the storefront or user-selected source of a discovered
/// MechWarrior 5: Mercenaries installation.
/// </summary>
public enum DonorStore
{
    Manual,
    Steam,
    Epic,
    Gog,
    MicrosoftStore
}

/// <summary>
/// Immutable description of a validated, read-only MechWarrior 5: Mercenaries
/// installation suitable for WPF list binding and folder-picker workflows.
/// </summary>
public sealed record DonorInstall(
    string Root,
    string PakDirectory,
    DonorStore Store,
    string DisplayName);

/// <summary>
/// Non-fatal diagnostic emitted while probing a storefront provider so that
/// failures in one provider never hide valid installs found by another.
/// </summary>
public sealed record DonorDiscoveryDiagnostic(
    DonorStore Store,
    string Code,
    string Message,
    string? SourcePath = null);

/// <summary>
/// Combined output of automatic storefront discovery: deduplicated valid
/// installations plus any per-provider diagnostics.
/// </summary>
public sealed record DonorDiscoveryResult(
    IReadOnlyList<DonorInstall> Candidates,
    IReadOnlyList<DonorDiscoveryDiagnostic> Diagnostics);

/// <summary>
/// Read-only discovery and validation for MechWarrior 5: Mercenaries donor
/// installations across Steam, Epic Games, GOG Galaxy / Uninstall registry,
/// and Microsoft Store / Gaming Services.
///
/// Security and lifecycle contract:
/// - Never scans drives, starts subprocesses, downloads files, mutates the
///   install, changes ACLs, reads credentials, or executes game code/Blueprints.
/// - Callers in Studio UI / workflows must gate entry with
///   <see cref="DonorImportFeature.RequireEnabled"/> before invoking discovery
///   or validation.
/// </summary>
[SupportedOSPlatform("windows")]
public static class DonorInstallDiscovery
{
    /// <summary>Maximum manifest file size (1 MiB) read from Steam or Epic.</summary>
    public const long MaxManifestBytes = 1024 * 1024;

    /// <summary>Maximum number of manifests or library entries processed per provider.</summary>
    public const int MaxManifestCount = 256;

    /// <summary>Maximum number of .pak archives inspected in a single pak directory.</summary>
    public const int MaxPakArchiveCount = 256;

    /// <summary>Steam AppID for MechWarrior 5: Mercenaries.</summary>
    public const string SteamAppId = "784080";

    private const uint UnrealPakMagic = 0x5A6F12E1u;
    private const int MaxPakFooterReadBytes = 256;
    private const int MaxVdfNestingDepth = 16;

    private static readonly string[] DriveRootProtectedFolders =
    {
        "$Recycle.Bin",
        "System Volume Information",
        "Recovery",
        "Boot"
    };

    /// <summary>
    /// Validates a user-selected or discovered installation folder and returns
    /// a <see cref="DonorInstall"/> record if it contains a safe, readable
    /// MW5 pak layout with valid Unreal Engine .pak archive signatures.
    ///
    /// UI callers should gate access with <see cref="DonorImportFeature.RequireEnabled"/>
    /// before calling this method.
    /// </summary>
    public static DonorInstall Validate(string path)
    {
        return Validate(path, DonorStore.Manual, displayName: null);
    }

    /// <summary>
    /// Validates an installation folder while preserving the storefront and
    /// display name reported by a discovery provider or UI caller.
    /// </summary>
    public static DonorInstall Validate(string path, DonorStore store, string? displayName = null)
    {
        IReadOnlyList<string> protectedRoots = GetDefaultProtectedRoots();
        return ValidateCore(path, store, displayName, protectedRoots);
    }

    /// <summary>
    /// Non-throwing helper designed for WPF folder-picker validation.
    /// Returns false and a user-facing error message when validation fails.
    /// </summary>
    public static bool TryValidate(string path, out DonorInstall? install, out string? error)
    {
        try
        {
            install = Validate(path);
            error = null;
            return true;
        }
        catch (Exception ex) when (
            ex is ArgumentException
            or IOException
            or UnauthorizedAccessException
            or InvalidDataException)
        {
            install = null;
            error = ex.Message;
            return false;
        }
    }

    /// <summary>
    /// Discovers MechWarrior 5: Mercenaries installations from Steam, Epic Games,
    /// GOG Galaxy / Uninstall registry, and Microsoft Store / Gaming Services.
    ///
    /// Errors in one provider are captured in <see cref="DonorDiscoveryResult.Diagnostics"/>
    /// and never discard valid candidates found by other providers.
    /// UI callers should gate access with <see cref="DonorImportFeature.RequireEnabled"/>.
    /// </summary>
    public static DonorDiscoveryResult Discover()
    {
        var defaultSources = new DonorDiscoverySources
        {
            GetSteamRoots = ReadSteamRootsFromRegistry,
            GetEpicManifestsDirectory = GetDefaultEpicManifestsDirectory,
            GetGogRegistryEntries = ReadGogAndUninstallEntriesFromRegistry,
            GetMicrosoftStoreEntries = ReadMicrosoftStoreEntriesFromRegistry,
            ProtectedRoots = GetDefaultProtectedRoots()
        };

        return Discover(defaultSources);
    }

    /// <summary>
    /// Testable discovery entry point that accepts injected storefront sources
    /// so unit tests can exercise all providers without touching a real game
    /// install or the host Windows Registry.
    /// </summary>
    internal static DonorDiscoveryResult Discover(DonorDiscoverySources sources)
    {
        if (sources is null)
        {
            throw new ArgumentNullException(nameof(sources));
        }

        IReadOnlyList<string> protectedRoots = sources.ProtectedRoots ?? GetDefaultProtectedRoots();
        var candidates = new List<DonorInstall>();
        var diagnostics = new List<DonorDiscoveryDiagnostic>();
        var seenRoots = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        // Run each storefront provider inside its own isolation boundary so an
        // unreadable registry hive or malformed manifest never erases good results.
        RunProvider(DonorStore.Steam, diagnostics, () =>
            DiscoverSteam(sources, protectedRoots, candidates, seenRoots, diagnostics));

        RunProvider(DonorStore.Epic, diagnostics, () =>
            DiscoverEpic(sources, protectedRoots, candidates, seenRoots, diagnostics));

        RunProvider(DonorStore.Gog, diagnostics, () =>
            DiscoverGog(sources, protectedRoots, candidates, seenRoots, diagnostics));

        RunProvider(DonorStore.MicrosoftStore, diagnostics, () =>
            DiscoverMicrosoftStore(sources, protectedRoots, candidates, seenRoots, diagnostics));

        return new DonorDiscoveryResult(candidates, diagnostics);
    }

    internal static DonorInstall ValidateCore(
        string path,
        DonorStore store,
        string? displayName,
        IReadOnlyList<string> protectedRoots)
    {
        // Step 1: Validate syntax, reject UNC/device/dot-traversal/protected paths,
        // and verify every existing directory segment is free of reparse points.
        string normalizedRoot = ValidateAndNormalizeDirectoryPath(path, protectedRoots, "Install path");

        // Step 2: Locate the pak directory without traversing any symlink or junction.
        string pakDirectory = ResolvePakDirectory(normalizedRoot, protectedRoots);

        // Step 3: Enumerate .pak files up to MaxPakArchiveCount and verify their
        // Unreal Engine footer signatures without loading full archives into memory.
        ValidatePakDirectoryArchives(pakDirectory);

        string resolvedDisplayName = ResolveDisplayName(displayName, store);
        return new DonorInstall(normalizedRoot, pakDirectory, store, resolvedDisplayName);
    }

    private static void RunProvider(
        DonorStore store,
        List<DonorDiscoveryDiagnostic> diagnostics,
        Action probeAction)
    {
        try
        {
            probeAction();
        }
        catch (Exception ex) when (
            ex is IOException
            or UnauthorizedAccessException
            or ArgumentException
            or InvalidDataException
            or System.Security.SecurityException)
        {
            diagnostics.Add(new DonorDiscoveryDiagnostic(
                store,
                "provider_error",
                ex.Message));
        }
    }

    private static void TryAddValidatedCandidate(
        string candidatePath,
        DonorStore store,
        string? displayName,
        IReadOnlyList<string> protectedRoots,
        List<DonorInstall> candidates,
        HashSet<string> seenRoots,
        List<DonorDiscoveryDiagnostic> diagnostics,
        string? sourcePath)
    {
        try
        {
            DonorInstall install = ValidateCore(candidatePath, store, displayName, protectedRoots);
            if (seenRoots.Add(install.Root))
            {
                candidates.Add(install);
            }
        }
        catch (Exception ex) when (
            ex is ArgumentException
            or IOException
            or UnauthorizedAccessException
            or InvalidDataException)
        {
            diagnostics.Add(new DonorDiscoveryDiagnostic(
                store,
                "candidate_rejected",
                ex.Message,
                sourcePath ?? candidatePath));
        }
    }

    // -------------------------------------------------------------------------
    // Steam Discovery (libraryfolders.vdf + appmanifest_784080.acf)
    // -------------------------------------------------------------------------

    private static void DiscoverSteam(
        DonorDiscoverySources sources,
        IReadOnlyList<string> protectedRoots,
        List<DonorInstall> candidates,
        HashSet<string> seenRoots,
        List<DonorDiscoveryDiagnostic> diagnostics)
    {
        if (sources.GetSteamRoots is null)
        {
            return;
        }

        IReadOnlyList<string> steamRoots = sources.GetSteamRoots();
        var libraryFolders = new List<string>();
        var seenLibraries = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        foreach (string rawSteamRoot in steamRoots)
        {
            if (libraryFolders.Count >= MaxManifestCount)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.Steam,
                    "manifest_limit_reached",
                    $"Stopped reading Steam libraries after reaching the limit of {MaxManifestCount} entries."));
                break;
            }

            if (string.IsNullOrWhiteSpace(rawSteamRoot))
            {
                continue;
            }

            string normalizedSteamRoot;
            try
            {
                normalizedSteamRoot = ValidateAndNormalizeDirectoryPath(
                    rawSteamRoot,
                    protectedRoots,
                    "Steam root");
            }
            catch (Exception ex) when (ex is ArgumentException or IOException or UnauthorizedAccessException)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.Steam,
                    "steam_root_rejected",
                    ex.Message,
                    rawSteamRoot));
                continue;
            }

            if (seenLibraries.Add(normalizedSteamRoot))
            {
                libraryFolders.Add(normalizedSteamRoot);
            }

            string vdfPath = Path.Combine(normalizedSteamRoot, "steamapps", "libraryfolders.vdf");
            if (!File.Exists(vdfPath))
            {
                continue;
            }

            try
            {
                string vdfText = ReadBoundedUtf8TextFile(vdfPath, protectedRoots);
                IReadOnlyList<string> parsedFolders = ParseSteamLibraryFoldersVdf(vdfText, MaxManifestCount);
                foreach (string folder in parsedFolders)
                {
                    if (libraryFolders.Count >= MaxManifestCount)
                    {
                        diagnostics.Add(new DonorDiscoveryDiagnostic(
                            DonorStore.Steam,
                            "manifest_limit_reached",
                            $"Steam library list exceeded {MaxManifestCount} entries; remaining entries were skipped.",
                            vdfPath));
                        break;
                    }

                    if (seenLibraries.Add(folder))
                    {
                        libraryFolders.Add(folder);
                    }
                }
            }
            catch (Exception ex) when (
                ex is ArgumentException
                or IOException
                or UnauthorizedAccessException
                or InvalidDataException)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.Steam,
                    "steam_vdf_error",
                    ex.Message,
                    vdfPath));
            }
        }

        foreach (string libraryFolder in libraryFolders)
        {
            string normalizedLibrary;
            try
            {
                normalizedLibrary = ValidateAndNormalizeDirectoryPath(
                    libraryFolder,
                    protectedRoots,
                    "Steam library");
            }
            catch (Exception ex) when (ex is ArgumentException or IOException or UnauthorizedAccessException)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.Steam,
                    "steam_library_rejected",
                    ex.Message,
                    libraryFolder));
                continue;
            }

            string manifestPath = Path.Combine(normalizedLibrary, "steamapps", $"appmanifest_{SteamAppId}.acf");
            if (!File.Exists(manifestPath))
            {
                continue;
            }

            try
            {
                string acfText = ReadBoundedUtf8TextFile(manifestPath, protectedRoots);
                SteamAppManifest? manifest = ParseSteamAppManifestAcf(acfText);
                if (manifest is null)
                {
                    diagnostics.Add(new DonorDiscoveryDiagnostic(
                        DonorStore.Steam,
                        "steam_acf_invalid",
                        "Steam app manifest did not contain a valid appid and installdir.",
                        manifestPath));
                    continue;
                }

                if (!string.Equals(manifest.AppId, SteamAppId, StringComparison.Ordinal))
                {
                    diagnostics.Add(new DonorDiscoveryDiagnostic(
                        DonorStore.Steam,
                        "steam_appid_mismatch",
                        $"Steam app manifest appid '{manifest.AppId}' does not match expected MW5 appid '{SteamAppId}'.",
                        manifestPath));
                    continue;
                }

                if (!IsSafeSingleFolderName(manifest.InstallDir))
                {
                    diagnostics.Add(new DonorDiscoveryDiagnostic(
                        DonorStore.Steam,
                        "steam_installdir_invalid",
                        $"Steam manifest installdir '{manifest.InstallDir}' is not a valid single folder name.",
                        manifestPath));
                    continue;
                }

                string installRoot = Path.Combine(normalizedLibrary, "steamapps", "common", manifest.InstallDir);
                TryAddValidatedCandidate(
                    installRoot,
                    DonorStore.Steam,
                    manifest.Name,
                    protectedRoots,
                    candidates,
                    seenRoots,
                    diagnostics,
                    manifestPath);
            }
            catch (Exception ex) when (
                ex is ArgumentException
                or IOException
                or UnauthorizedAccessException
                or InvalidDataException)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.Steam,
                    "steam_acf_error",
                    ex.Message,
                    manifestPath));
            }
        }
    }

    /// <summary>
    /// Parses Valve's libraryfolders.vdf format (both modern nested "path" blocks
    /// and legacy direct "1" "D:\\SteamLibrary" pairs).
    /// </summary>
    internal static IReadOnlyList<string> ParseSteamLibraryFoldersVdf(
        string content,
        int maxEntries = MaxManifestCount)
    {
        if (content is null)
        {
            throw new ArgumentNullException(nameof(content));
        }

        var results = new List<string>();
        var tokens = TokenizeVdf(content);
        int index = 0;

        while (index < tokens.Count)
        {
            VdfToken token = tokens[index];
            if (token.Kind != VdfTokenKind.Text)
            {
                throw new InvalidDataException("Unexpected token at top level of Steam libraryfolders.vdf.");
            }

            string rootKey = token.Value;
            index++;

            if (index >= tokens.Count || tokens[index].Kind != VdfTokenKind.OpenBrace)
            {
                throw new InvalidDataException("Expected '{' after root key in Steam libraryfolders.vdf.");
            }

            index++;
            bool isLibraryRoot = string.Equals(rootKey, "libraryfolders", StringComparison.OrdinalIgnoreCase);
            ParseLibraryFoldersBlock(tokens, ref index, depth: 1, isLibraryRoot, maxEntries, results);
        }

        return results;
    }

    private static void ParseLibraryFoldersBlock(
        List<VdfToken> tokens,
        ref int index,
        int depth,
        bool collectPaths,
        int maxEntries,
        List<string> results)
    {
        if (depth > MaxVdfNestingDepth)
        {
            throw new InvalidDataException("Steam VDF nesting depth exceeded the safety limit.");
        }

        while (index < tokens.Count)
        {
            VdfToken current = tokens[index];
            if (current.Kind == VdfTokenKind.CloseBrace)
            {
                index++;
                return;
            }

            if (current.Kind != VdfTokenKind.Text)
            {
                throw new InvalidDataException("Expected key name inside Steam VDF block.");
            }

            string key = current.Value;
            index++;

            if (index >= tokens.Count)
            {
                throw new InvalidDataException("Unexpected end of Steam VDF after key.");
            }

            VdfToken next = tokens[index];
            if (next.Kind == VdfTokenKind.OpenBrace)
            {
                index++;
                // Collect "path" inside child blocks of "libraryfolders", or keep
                // descending cleanly to validate brace structure.
                bool childCollects = collectPaths && depth == 1;
                ParseLibraryFoldersBlock(tokens, ref index, depth + 1, childCollects, maxEntries, results);
            }
            else if (next.Kind == VdfTokenKind.Text)
            {
                string value = next.Value;
                index++;

                if (collectPaths && results.Count < maxEntries)
                {
                    // Modern format uses "path" inside a numbered child block (depth 2).
                    // Legacy format puts numbered keys ("1", "2") directly at depth 1.
                    bool isModernPath = depth == 2
                        && string.Equals(key, "path", StringComparison.OrdinalIgnoreCase);
                    bool isLegacyPath = depth == 1 && IsAllAsciiDigits(key);

                    if ((isModernPath || isLegacyPath) && !string.IsNullOrWhiteSpace(value))
                    {
                        results.Add(value);
                    }
                }
            }
            else
            {
                throw new InvalidDataException("Unexpected '}' where a Steam VDF value was expected.");
            }
        }

        throw new InvalidDataException("Unterminated '{' block in Steam libraryfolders.vdf.");
    }

    /// <summary>
    /// Parses a Steam appmanifest_*.acf file and extracts appid, installdir, and name.
    /// </summary>
    internal static SteamAppManifest? ParseSteamAppManifestAcf(string content)
    {
        if (content is null)
        {
            throw new ArgumentNullException(nameof(content));
        }

        var tokens = TokenizeVdf(content);
        int index = 0;

        string? appId = null;
        string? installDir = null;
        string? name = null;

        while (index < tokens.Count)
        {
            if (tokens[index].Kind != VdfTokenKind.Text)
            {
                throw new InvalidDataException("Unexpected token at top level of Steam appmanifest.");
            }

            string rootKey = tokens[index].Value;
            index++;

            if (index >= tokens.Count || tokens[index].Kind != VdfTokenKind.OpenBrace)
            {
                throw new InvalidDataException("Expected '{' after root key in Steam appmanifest.");
            }

            index++;
            bool isAppState = string.Equals(rootKey, "AppState", StringComparison.OrdinalIgnoreCase);
            ParseAppStateBlock(tokens, ref index, depth: 1, isAppState, ref appId, ref installDir, ref name);
        }

        if (string.IsNullOrWhiteSpace(appId) || string.IsNullOrWhiteSpace(installDir))
        {
            return null;
        }

        return new SteamAppManifest(appId, installDir, name);
    }

    private static void ParseAppStateBlock(
        List<VdfToken> tokens,
        ref int index,
        int depth,
        bool captureFields,
        ref string? appId,
        ref string? installDir,
        ref string? name)
    {
        if (depth > MaxVdfNestingDepth)
        {
            throw new InvalidDataException("Steam appmanifest nesting depth exceeded the safety limit.");
        }

        while (index < tokens.Count)
        {
            VdfToken current = tokens[index];
            if (current.Kind == VdfTokenKind.CloseBrace)
            {
                index++;
                return;
            }

            if (current.Kind != VdfTokenKind.Text)
            {
                throw new InvalidDataException("Expected key name inside Steam appmanifest.");
            }

            string key = current.Value;
            index++;

            if (index >= tokens.Count)
            {
                throw new InvalidDataException("Unexpected end of Steam appmanifest after key.");
            }

            VdfToken next = tokens[index];
            if (next.Kind == VdfTokenKind.OpenBrace)
            {
                index++;
                ParseAppStateBlock(tokens, ref index, depth + 1, captureFields: false, ref appId, ref installDir, ref name);
            }
            else if (next.Kind == VdfTokenKind.Text)
            {
                string value = next.Value;
                index++;

                if (captureFields && depth == 1)
                {
                    if (string.Equals(key, "appid", StringComparison.OrdinalIgnoreCase))
                    {
                        appId = value;
                    }
                    else if (string.Equals(key, "installdir", StringComparison.OrdinalIgnoreCase))
                    {
                        installDir = value;
                    }
                    else if (string.Equals(key, "name", StringComparison.OrdinalIgnoreCase))
                    {
                        name = value;
                    }
                }
            }
            else
            {
                throw new InvalidDataException("Unexpected '}' where a Steam appmanifest value was expected.");
            }
        }

        throw new InvalidDataException("Unterminated '{' block in Steam appmanifest.");
    }

    private static List<VdfToken> TokenizeVdf(string content)
    {
        var tokens = new List<VdfToken>();
        int pos = 0;

        while (pos < content.Length)
        {
            char ch = content[pos];

            if (char.IsWhiteSpace(ch))
            {
                pos++;
                continue;
            }

            // Skip single-line comments starting with "//".
            if (ch == '/' && pos + 1 < content.Length && content[pos + 1] == '/')
            {
                pos += 2;
                while (pos < content.Length && content[pos] != '\n')
                {
                    pos++;
                }

                continue;
            }

            if (ch == '{')
            {
                tokens.Add(new VdfToken(VdfTokenKind.OpenBrace, "{"));
                pos++;
                continue;
            }

            if (ch == '}')
            {
                tokens.Add(new VdfToken(VdfTokenKind.CloseBrace, "}"));
                pos++;
                continue;
            }

            if (ch == '"')
            {
                pos++;
                var builder = new StringBuilder();
                bool closed = false;

                while (pos < content.Length)
                {
                    char current = content[pos];
                    if (current == '\\' && pos + 1 < content.Length)
                    {
                        char escaped = content[pos + 1];
                        switch (escaped)
                        {
                            case '\\':
                                builder.Append('\\');
                                break;
                            case '"':
                                builder.Append('"');
                                break;
                            case 'n':
                                builder.Append('\n');
                                break;
                            case 't':
                                builder.Append('\t');
                                break;
                            default:
                                builder.Append(escaped);
                                break;
                        }

                        pos += 2;
                        continue;
                    }

                    if (current == '"')
                    {
                        pos++;
                        closed = true;
                        break;
                    }

                    builder.Append(current);
                    pos++;
                }

                if (!closed)
                {
                    throw new InvalidDataException("Unterminated quoted string in Steam VDF/ACF file.");
                }

                tokens.Add(new VdfToken(VdfTokenKind.Text, builder.ToString()));
                continue;
            }

            // Unquoted token fallback for older VDF files.
            int start = pos;
            while (pos < content.Length
                && !char.IsWhiteSpace(content[pos])
                && content[pos] != '{'
                && content[pos] != '}'
                && content[pos] != '"')
            {
                pos++;
            }

            tokens.Add(new VdfToken(VdfTokenKind.Text, content.Substring(start, pos - start)));
        }

        return tokens;
    }

    // -------------------------------------------------------------------------
    // Epic Games Discovery (%ProgramData%\Epic\UnrealEngineLauncher\Data\Manifests\*.item)
    // -------------------------------------------------------------------------

    private static void DiscoverEpic(
        DonorDiscoverySources sources,
        IReadOnlyList<string> protectedRoots,
        List<DonorInstall> candidates,
        HashSet<string> seenRoots,
        List<DonorDiscoveryDiagnostic> diagnostics)
    {
        if (sources.GetEpicManifestsDirectory is null)
        {
            return;
        }

        string? manifestsDir = sources.GetEpicManifestsDirectory();
        if (string.IsNullOrWhiteSpace(manifestsDir) || !Directory.Exists(manifestsDir))
        {
            return;
        }

        // Epic manifests legitimately live inside %ProgramData%, so we verify
        // path syntax and reparse points without blocking %ProgramData% itself.
        string normalizedManifestsDir = ValidateManifestDirectoryPath(manifestsDir, "Epic manifests directory");

        int processedCount = 0;
        foreach (string itemFile in Directory.EnumerateFiles(
            normalizedManifestsDir,
            "*.item",
            SearchOption.TopDirectoryOnly))
        {
            processedCount++;
            if (processedCount > MaxManifestCount)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.Epic,
                    "manifest_limit_reached",
                    $"Epic manifests directory exceeded the limit of {MaxManifestCount} files; remaining manifests were skipped.",
                    normalizedManifestsDir));
                break;
            }

            try
            {
                string json = ReadBoundedUtf8TextFile(itemFile, protectedRoots: Array.Empty<string>());
                EpicManifestItem? item = ParseEpicManifestItem(json);
                if (item is null || !IsMw5EpicManifest(item))
                {
                    continue;
                }

                var epicRoot = ValidateAndNormalizeDirectoryPath(item.InstallLocation, protectedRoots, "Epic install");
                var epicMarker = Path.Combine(epicRoot, ".egstore");
                ExportSource.RequireUnlinkedPath(epicMarker, allowMissing: true);
                if (!Directory.Exists(epicMarker))
                    throw new InvalidDataException("Epic install is missing its .egstore directory.");

                TryAddValidatedCandidate(
                    item.InstallLocation,
                    DonorStore.Epic,
                    item.DisplayName,
                    protectedRoots,
                    candidates,
                    seenRoots,
                    diagnostics,
                    itemFile);
            }
            catch (Exception ex) when (
                ex is ArgumentException
                or IOException
                or UnauthorizedAccessException
                or InvalidDataException)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.Epic,
                    "epic_manifest_error",
                    ex.Message,
                    itemFile));
            }
        }
    }

    /// <summary>
    /// Parses an Epic Games Launcher .item JSON manifest and extracts the
    /// fields needed to identify MechWarrior 5: Mercenaries.
    /// </summary>
    internal static EpicManifestItem? ParseEpicManifestItem(string json)
    {
        if (json is null)
        {
            throw new ArgumentNullException(nameof(json));
        }

        try
        {
            // JsonDocument owns pooled buffers; dispose it immediately after
            // copying the small strings we need.
            using JsonDocument document = JsonDocument.Parse(json);
            if (document.RootElement.ValueKind != JsonValueKind.Object)
            {
                throw new InvalidDataException("Epic manifest JSON root must be an object.");
            }

            JsonElement root = document.RootElement;
            string? installLocation = TryGetJsonString(root, "InstallLocation");
            if (string.IsNullOrWhiteSpace(installLocation))
            {
                return null;
            }

            string? displayName = TryGetJsonString(root, "DisplayName");
            string? appName = TryGetJsonString(root, "AppName");
            string? mainGameAppName = TryGetJsonString(root, "MainGameAppName");

            return new EpicManifestItem(installLocation, displayName, appName, mainGameAppName);
        }
        catch (JsonException ex)
        {
            throw new InvalidDataException($"Epic manifest is not valid JSON: {ex.Message}", ex);
        }
    }

    internal static bool IsMw5EpicManifest(EpicManifestItem item)
    {
        if (MatchesMw5Name(item.DisplayName))
        {
            return true;
        }

        // "Hoopoe" is Piranha Games' Epic Games Store AppName for MW5: Mercenaries.
        if (string.Equals(item.AppName, "Hoopoe", StringComparison.OrdinalIgnoreCase)
            || string.Equals(item.MainGameAppName, "Hoopoe", StringComparison.OrdinalIgnoreCase))
        {
            return true;
        }

        return MatchesMw5Identifier(item.AppName) || MatchesMw5Identifier(item.MainGameAppName);
    }

    // -------------------------------------------------------------------------
    // GOG Galaxy / Windows Uninstall Registry Discovery
    // -------------------------------------------------------------------------

    private static void DiscoverGog(
        DonorDiscoverySources sources,
        IReadOnlyList<string> protectedRoots,
        List<DonorInstall> candidates,
        HashSet<string> seenRoots,
        List<DonorDiscoveryDiagnostic> diagnostics)
    {
        if (sources.GetGogRegistryEntries is null)
        {
            return;
        }

        IReadOnlyList<RegistryInstallRecord> allEntries = sources.GetGogRegistryEntries();
        IReadOnlyList<RegistryInstallRecord> matchedEntries = FilterGogRegistryEntries(allEntries);

        int processedCount = 0;
        foreach (RegistryInstallRecord entry in matchedEntries)
        {
            processedCount++;
            if (processedCount > MaxManifestCount)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.Gog,
                    "manifest_limit_reached",
                    $"GOG registry candidates exceeded the limit of {MaxManifestCount} entries; remaining entries were skipped."));
                break;
            }

            TryAddValidatedCandidate(
                entry.InstallPath,
                DonorStore.Gog,
                entry.DisplayName,
                protectedRoots,
                candidates,
                seenRoots,
                diagnostics,
                entry.SourceKey);
        }
    }

    internal static IReadOnlyList<RegistryInstallRecord> FilterGogRegistryEntries(
        IEnumerable<RegistryInstallRecord> entries)
    {
        var matches = new List<RegistryInstallRecord>();
        foreach (RegistryInstallRecord entry in entries)
        {
            if (string.IsNullOrWhiteSpace(entry.InstallPath))
            {
                continue;
            }

            if (MatchesMw5Name(entry.DisplayName) || MatchesMw5Identifier(entry.PackageOrAppId))
            {
                matches.Add(entry);
            }
        }

        return matches;
    }

    // -------------------------------------------------------------------------
    // Microsoft Store / Gaming Services Discovery
    // -------------------------------------------------------------------------

    private static void DiscoverMicrosoftStore(
        DonorDiscoverySources sources,
        IReadOnlyList<string> protectedRoots,
        List<DonorInstall> candidates,
        HashSet<string> seenRoots,
        List<DonorDiscoveryDiagnostic> diagnostics)
    {
        if (sources.GetMicrosoftStoreEntries is null)
        {
            return;
        }

        IReadOnlyList<RegistryInstallRecord> allEntries = sources.GetMicrosoftStoreEntries();
        IReadOnlyList<RegistryInstallRecord> matchedEntries = FilterMicrosoftStoreEntries(allEntries);

        int processedCount = 0;
        foreach (RegistryInstallRecord entry in matchedEntries)
        {
            processedCount++;
            if (processedCount > MaxManifestCount)
            {
                diagnostics.Add(new DonorDiscoveryDiagnostic(
                    DonorStore.MicrosoftStore,
                    "manifest_limit_reached",
                    $"Microsoft Store registrations exceeded the limit of {MaxManifestCount} entries; remaining entries were skipped."));
                break;
            }

            // Microsoft Store / Xbox PC packages frequently place the Unreal root
            // inside a "Content" subdirectory under the Gaming Services package root.
            if (TryValidateStoreCandidate(entry.InstallPath, entry.DisplayName, protectedRoots, out DonorInstall? directInstall))
            {
                if (directInstall is not null && seenRoots.Add(directInstall.Root))
                {
                    candidates.Add(directInstall);
                }

                continue;
            }

            string nestedContentRoot = Path.Combine(entry.InstallPath, "Content");
            if (TryValidateStoreCandidate(nestedContentRoot, entry.DisplayName, protectedRoots, out DonorInstall? nestedInstall))
            {
                if (nestedInstall is not null && seenRoots.Add(nestedInstall.Root))
                {
                    candidates.Add(nestedInstall);
                }

                continue;
            }

            // Neither layout validated; run once through the standard error reporter
            // so the caller sees the exact validation failure in Diagnostics.
            TryAddValidatedCandidate(
                entry.InstallPath,
                DonorStore.MicrosoftStore,
                entry.DisplayName,
                protectedRoots,
                candidates,
                seenRoots,
                diagnostics,
                entry.SourceKey);
        }
    }

    private static bool TryValidateStoreCandidate(
        string candidatePath,
        string? displayName,
        IReadOnlyList<string> protectedRoots,
        out DonorInstall? install)
    {
        try
        {
            install = ValidateCore(candidatePath, DonorStore.MicrosoftStore, displayName, protectedRoots);
            return true;
        }
        catch (Exception ex) when (
            ex is ArgumentException
            or IOException
            or UnauthorizedAccessException
            or InvalidDataException)
        {
            install = null;
            return false;
        }
    }

    internal static IReadOnlyList<RegistryInstallRecord> FilterMicrosoftStoreEntries(
        IEnumerable<RegistryInstallRecord> entries)
    {
        var matches = new List<RegistryInstallRecord>();
        foreach (RegistryInstallRecord entry in entries)
        {
            if (string.IsNullOrWhiteSpace(entry.InstallPath))
            {
                continue;
            }

            if (MatchesMw5Name(entry.DisplayName) || MatchesMw5Identifier(entry.PackageOrAppId))
            {
                matches.Add(entry);
            }
        }

        return matches;
    }

    // -------------------------------------------------------------------------
    // Pak Directory & Unreal Engine .pak Signature Validation
    // -------------------------------------------------------------------------

    private static string ResolvePakDirectory(string normalizedRoot, IReadOnlyList<string> protectedRoots)
    {
        string standardPaks = Path.Combine(normalizedRoot, "MW5Mercs", "Content", "Paks");
        if (Directory.Exists(standardPaks))
        {
            return ValidateAndNormalizeDirectoryPath(standardPaks, protectedRoots, "Pak directory");
        }

        string directContentPaks = Path.Combine(normalizedRoot, "Content", "Paks");
        if (Directory.Exists(directContentPaks))
        {
            return ValidateAndNormalizeDirectoryPath(directContentPaks, protectedRoots, "Pak directory");
        }

        throw new DirectoryNotFoundException(
            $"Neither 'MW5Mercs\\Content\\Paks' nor 'Content\\Paks' was found under '{normalizedRoot}'.");
    }

    private static void ValidatePakDirectoryArchives(string pakDirectory)
    {
        int pakCount = 0;

        // Enumerate lazily so a folder containing thousands of files fails
        // immediately at MaxPakArchiveCount + 1 without allocating a huge array.
        foreach (string pakFile in Directory.EnumerateFiles(
            pakDirectory,
            "*.pak",
            SearchOption.TopDirectoryOnly))
        {
            pakCount++;
            if (pakCount > MaxPakArchiveCount)
            {
                throw new InvalidDataException(
                    $"Pak directory '{pakDirectory}' contains more than the maximum supported {MaxPakArchiveCount} .pak archives.");
            }

            FileAttributes attributes = File.GetAttributes(pakFile);
            if ((attributes & FileAttributes.ReparsePoint) != 0)
            {
                throw new IOException(
                    $"Pak archive '{pakFile}' is a symbolic link or reparse point, which is not allowed.");
            }

            if (!HasValidUnrealPakSignature(pakFile, out string? failureReason))
            {
                throw new InvalidDataException(
                    $"Invalid Unreal .pak archive '{Path.GetFileName(pakFile)}': {failureReason}");
            }
        }

        if (pakCount == 0)
        {
            throw new InvalidDataException(
                $"No .pak archives were found in '{pakDirectory}'.");
        }
    }

    /// <summary>
    /// Verifies that a file ends with a valid Unreal Engine FPakInfo footer
    /// (magic 0x5A6F12E1, supported version, and in-bounds index offset/size).
    /// Reads at most 256 bytes from the end of the file in read-only mode.
    /// </summary>
    internal static bool HasValidUnrealPakSignature(string pakFilePath, out string? failureReason)
    {
        // Open strictly read-only with permissive sharing so we never lock or
        // modify an installed game archive, and dispose the handle immediately.
        using var stream = new FileStream(
            pakFilePath,
            FileMode.Open,
            FileAccess.Read,
            FileShare.ReadWrite | FileShare.Delete);

        long fileLength = stream.Length;
        if (fileLength < 44)
        {
            failureReason = "Archive is smaller than the minimum 44-byte Unreal .pak footer.";
            return false;
        }

        int tailLength = (int)Math.Min(fileLength, MaxPakFooterReadBytes);
        byte[] tail = new byte[tailLength];
        stream.Seek(fileLength - tailLength, SeekOrigin.Begin);

        int bytesRead = ReadUpTo(stream, tail, tailLength);
        if (bytesRead < 44)
        {
            failureReason = "Unable to read the Unreal .pak footer bytes.";
            return false;
        }

        // Check known UE4/UE5 FPakInfo footer layouts ordered from most common
        // in MW5 (UE 4.26, version 11 / 8b) to older UE4 versions.
        if (MatchesPakFooterLayout(tail, bytesRead, fileLength, offsetFromEnd: 204, minVersion: 8, maxVersion: 12, excludeVersion: 9)
            || MatchesPakFooterLayout(tail, bytesRead, fileLength, offsetFromEnd: 205, minVersion: 9, maxVersion: 9, excludeVersion: -1)
            || MatchesPakFooterLayout(tail, bytesRead, fileLength, offsetFromEnd: 172, minVersion: 8, maxVersion: 8, excludeVersion: -1)
            || MatchesPakFooterLayout(tail, bytesRead, fileLength, offsetFromEnd: 44, minVersion: 1, maxVersion: 7, excludeVersion: -1))
        {
            failureReason = null;
            return true;
        }

        failureReason = "File does not end with a recognized Unreal Engine .pak footer signature.";
        return false;
    }

    private static bool MatchesPakFooterLayout(
        byte[] tail,
        int bytesRead,
        long fileLength,
        int offsetFromEnd,
        int minVersion,
        int maxVersion,
        int excludeVersion)
    {
        if (bytesRead < offsetFromEnd)
        {
            return false;
        }

        int magicPos = bytesRead - offsetFromEnd;
        uint magic = BinaryPrimitives.ReadUInt32LittleEndian(tail.AsSpan(magicPos, 4));
        if (magic != UnrealPakMagic)
        {
            return false;
        }

        int version = BinaryPrimitives.ReadInt32LittleEndian(tail.AsSpan(magicPos + 4, 4));
        if (version < minVersion || version > maxVersion || version == excludeVersion)
        {
            return false;
        }

        // Starting in pak version 4, FPakInfo prepends a 16-byte EncryptionKeyGuid
        // and a 1-byte bEncryptedIndex flag immediately before the Magic field.
        long fullFooterSize = version >= 4 ? offsetFromEnd + 17L : offsetFromEnd;
        if (fileLength < fullFooterSize)
        {
            return false;
        }

        long indexOffset = BinaryPrimitives.ReadInt64LittleEndian(tail.AsSpan(magicPos + 8, 8));
        long indexSize = BinaryPrimitives.ReadInt64LittleEndian(tail.AsSpan(magicPos + 16, 8));
        long footerStart = fileLength - fullFooterSize;

        if (indexOffset < 0 || indexSize < 0)
        {
            return false;
        }

        if (indexOffset > footerStart || indexSize > footerStart - indexOffset)
        {
            return false;
        }

        return true;
    }

    // -------------------------------------------------------------------------
    // Path Security & Bounded Read-Only File Access
    // -------------------------------------------------------------------------

    private static string ValidateAndNormalizeDirectoryPath(
        string rawPath,
        IReadOnlyList<string> protectedRoots,
        string label)
    {
        string normalized = ValidateAndNormalizePathSyntax(rawPath, label);

        if (IsProtectedLocation(normalized, protectedRoots))
        {
            throw new ArgumentException(
                $"{label} points to a protected system location, which is not allowed: '{normalized}'.",
                nameof(rawPath));
        }

        EnsureDirectoryExistsWithoutReparsePoints(normalized, label);
        return normalized;
    }

    private static string ValidateManifestDirectoryPath(string rawPath, string label)
    {
        string normalized = ValidateAndNormalizePathSyntax(rawPath, label);
        EnsureDirectoryExistsWithoutReparsePoints(normalized, label);
        return normalized;
    }

    private static string ValidateAndNormalizePathSyntax(string rawPath, string label)
    {
        if (string.IsNullOrWhiteSpace(rawPath))
        {
            throw new ArgumentException($"{label} cannot be empty.", nameof(rawPath));
        }

        if (rawPath.IndexOf('\0') >= 0)
        {
            throw new ArgumentException($"{label} contains an invalid NUL character.", nameof(rawPath));
        }

        // Reject UNC (\\server\share), extended (\\?\), and device (\\.\) paths
        // before calling Path.GetFullPath so nothing touches the network or kernel namespaces.
        if (rawPath.StartsWith(@"\\", StringComparison.Ordinal)
            || rawPath.StartsWith("//", StringComparison.Ordinal))
        {
            throw new ArgumentException(
                $"{label} must be a local drive path; UNC and device paths are not allowed.",
                nameof(rawPath));
        }

        bool hasDrivePrefix = rawPath.Length >= 3
            && char.IsAsciiLetter(rawPath[0])
            && rawPath[1] == ':'
            && (rawPath[2] == '\\' || rawPath[2] == '/');

        if (!hasDrivePrefix)
        {
            throw new ArgumentException(
                $"{label} must be an absolute local drive path (for example, D:\\Games\\MW5Mercs).",
                nameof(rawPath));
        }

        // Inspect raw segments BEFORE Path.GetFullPath normalizes them away so
        // dot-traversal attempts ("." or "..") fail visibly.
        string remainder = rawPath.Substring(3);
        string[] rawSegments = remainder.Split(new[] { '\\', '/' }, StringSplitOptions.None);
        foreach (string segment in rawSegments)
        {
            if (segment == "." || segment == "..")
            {
                throw new ArgumentException(
                    $"{label} must not contain dot traversal segments ('.' or '..').",
                    nameof(rawPath));
            }

            if (segment.IndexOf(':') >= 0)
            {
                throw new ArgumentException(
                    $"{label} contains an invalid ':' character in a path segment.",
                    nameof(rawPath));
            }
        }

        string normalized = Path.GetFullPath(rawPath).TrimEnd('\\', '/');
        RequireLocalDrive(new DriveInfo(Path.GetPathRoot(normalized)!).DriveType);
        if (normalized.Length == 2 && normalized[1] == ':')
        {
            throw new ArgumentException(
                $"{label} cannot be a bare drive root.",
                nameof(rawPath));
        }

        return normalized;
    }

    internal static void RequireLocalDrive(DriveType type)
    {
        if (type == DriveType.Network)
            throw new ArgumentException("Mapped network drives are not supported for donor installs.");
    }

    private static bool IsProtectedLocation(string normalizedPath, IReadOnlyList<string> protectedRoots)
    {
        // Reject well-known OS folders under any drive root (e.g., D:\$Recycle.Bin).
        if (normalizedPath.Length > 3)
        {
            int nextSeparator = normalizedPath.IndexOf('\\', 3);
            string firstSegment = nextSeparator < 0
                ? normalizedPath.Substring(3)
                : normalizedPath.Substring(3, nextSeparator - 3);

            foreach (string reservedFolder in DriveRootProtectedFolders)
            {
                if (string.Equals(firstSegment, reservedFolder, StringComparison.OrdinalIgnoreCase))
                {
                    return true;
                }
            }
        }

        // Reject exact match to the user's profile root (while allowing subfolders
        // like %TEMP% or a user-created Games directory).
        string userProfile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        if (!string.IsNullOrWhiteSpace(userProfile))
        {
            string normalizedProfile = Path.GetFullPath(userProfile).TrimEnd('\\', '/');
            if (string.Equals(normalizedPath, normalizedProfile, StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
        }

        foreach (string protectedRoot in protectedRoots)
        {
            if (string.IsNullOrWhiteSpace(protectedRoot))
            {
                continue;
            }

            string normalizedProtected = Path.GetFullPath(protectedRoot).TrimEnd('\\', '/');
            if (string.Equals(normalizedPath, normalizedProtected, StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }

            if (normalizedPath.StartsWith(normalizedProtected + "\\", StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
        }

        return false;
    }

    private static void EnsureDirectoryExistsWithoutReparsePoints(string normalizedPath, string label)
    {
        if (!Directory.Exists(normalizedPath))
        {
            throw new DirectoryNotFoundException($"{label} does not exist: '{normalizedPath}'.");
        }

        // Walk each directory segment from the drive root downward so a junction
        // or symlink anywhere in the ancestor chain is rejected visibly.
        string driveRoot = normalizedPath.Substring(0, 3);
        string[] segments = normalizedPath.Substring(3).Split('\\', StringSplitOptions.RemoveEmptyEntries);
        string current = driveRoot;

        foreach (string segment in segments)
        {
            current = Path.Combine(current, segment);
            FileAttributes attributes = File.GetAttributes(current);
            if ((attributes & FileAttributes.ReparsePoint) != 0)
            {
                throw new IOException(
                    $"{label} contains a symbolic link or junction component, which is not allowed: '{current}'.");
            }
        }
    }

    private static string ReadBoundedUtf8TextFile(string filePath, IReadOnlyList<string> protectedRoots)
    {
        string normalizedFile = ValidateAndNormalizePathSyntax(filePath, "Manifest path");
        if (protectedRoots.Count > 0 && IsProtectedLocation(normalizedFile, protectedRoots))
        {
            throw new ArgumentException(
                $"Manifest path points to a protected location: '{normalizedFile}'.",
                nameof(filePath));
        }

        string? parentDir = Path.GetDirectoryName(normalizedFile);
        if (!string.IsNullOrWhiteSpace(parentDir))
        {
            EnsureDirectoryExistsWithoutReparsePoints(parentDir, "Manifest directory");
        }

        FileAttributes attributes = File.GetAttributes(normalizedFile);
        if ((attributes & FileAttributes.ReparsePoint) != 0)
        {
            throw new IOException(
                $"Manifest file '{normalizedFile}' is a symbolic link or reparse point, which is not allowed.");
        }

        // Open read-only and read at most MaxManifestBytes + 1 bytes into memory
        // so an oversized or growing file cannot exhaust memory.
        using var stream = new FileStream(
            normalizedFile,
            FileMode.Open,
            FileAccess.Read,
            FileShare.ReadWrite | FileShare.Delete);

        if (stream.Length > MaxManifestBytes)
        {
            throw new InvalidDataException(
                $"Manifest '{Path.GetFileName(normalizedFile)}' exceeds the {MaxManifestBytes} byte (1 MiB) limit.");
        }

        int maxAllowedPlusOne = (int)MaxManifestBytes + 1;
        byte[] buffer = new byte[Math.Min((int)Math.Max(stream.Length, 1L) + 1, maxAllowedPlusOne)];
        int totalRead = 0;

        while (totalRead < maxAllowedPlusOne)
        {
            if (totalRead == buffer.Length)
            {
                Array.Resize(ref buffer, Math.Min(buffer.Length * 2, maxAllowedPlusOne));
            }

            int read = stream.Read(buffer, totalRead, buffer.Length - totalRead);
            if (read == 0)
            {
                break;
            }

            totalRead += read;
        }

        if (totalRead > MaxManifestBytes)
        {
            throw new InvalidDataException(
                $"Manifest '{Path.GetFileName(normalizedFile)}' exceeds the {MaxManifestBytes} byte (1 MiB) limit.");
        }

        // Strip UTF-8 BOM if present.
        int offset = 0;
        if (totalRead >= 3 && buffer[0] == 0xEF && buffer[1] == 0xBB && buffer[2] == 0xBF)
        {
            offset = 3;
        }

        return Encoding.UTF8.GetString(buffer, offset, totalRead - offset);
    }

    private static int ReadUpTo(Stream stream, byte[] buffer, int count)
    {
        int totalRead = 0;
        while (totalRead < count)
        {
            int read = stream.Read(buffer, totalRead, count - totalRead);
            if (read == 0)
            {
                break;
            }

            totalRead += read;
        }

        return totalRead;
    }

    // -------------------------------------------------------------------------
    // Read-Only Windows Registry & Environment Sources
    // -------------------------------------------------------------------------

    private static IReadOnlyList<string> GetDefaultProtectedRoots()
    {
        var roots = new List<string>();
        Environment.SpecialFolder[] protectedFolders =
        {
            Environment.SpecialFolder.Windows,
            Environment.SpecialFolder.System,
            Environment.SpecialFolder.SystemX86,
            Environment.SpecialFolder.CommonApplicationData,
            Environment.SpecialFolder.ApplicationData
        };

        foreach (Environment.SpecialFolder folder in protectedFolders)
        {
            string resolved = Environment.GetFolderPath(folder);
            if (!string.IsNullOrWhiteSpace(resolved))
            {
                roots.Add(resolved);
            }
        }

        return roots;
    }

    private static string? GetDefaultEpicManifestsDirectory()
    {
        string programData = Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData);
        if (string.IsNullOrWhiteSpace(programData))
        {
            return null;
        }

        return Path.Combine(programData, "Epic", "UnrealEngineLauncher", "Data", "Manifests");
    }

    private static IReadOnlyList<string> ReadSteamRootsFromRegistry()
    {
        var roots = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        TryReadRegistryString(RegistryHive.CurrentUser, RegistryView.Default, @"Software\Valve\Steam", "SteamPath", roots, seen);
        TryReadRegistryString(RegistryHive.LocalMachine, RegistryView.Registry32, @"SOFTWARE\Valve\Steam", "InstallPath", roots, seen);
        TryReadRegistryString(RegistryHive.LocalMachine, RegistryView.Registry64, @"SOFTWARE\Valve\Steam", "InstallPath", roots, seen);

        return roots;
    }

    private static IReadOnlyList<RegistryInstallRecord> ReadGogAndUninstallEntriesFromRegistry()
    {
        var records = new List<RegistryInstallRecord>();

        ReadSubkeyInstallRecords(
            RegistryHive.LocalMachine,
            RegistryView.Registry32,
            @"SOFTWARE\GOG.com\Games",
            pathValueNames: new[] { "path", "workingDir" },
            nameValueNames: new[] { "gameName" },
            records);

        ReadSubkeyInstallRecords(
            RegistryHive.LocalMachine,
            RegistryView.Registry64,
            @"SOFTWARE\GOG.com\Games",
            pathValueNames: new[] { "path", "workingDir" },
            nameValueNames: new[] { "gameName" },
            records);

        ReadSubkeyInstallRecords(
            RegistryHive.LocalMachine,
            RegistryView.Registry64,
            @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall",
            pathValueNames: new[] { "InstallLocation" },
            nameValueNames: new[] { "DisplayName" },
            records);

        ReadSubkeyInstallRecords(
            RegistryHive.LocalMachine,
            RegistryView.Registry32,
            @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall",
            pathValueNames: new[] { "InstallLocation" },
            nameValueNames: new[] { "DisplayName" },
            records);

        ReadSubkeyInstallRecords(
            RegistryHive.CurrentUser,
            RegistryView.Default,
            @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall",
            pathValueNames: new[] { "InstallLocation" },
            nameValueNames: new[] { "DisplayName" },
            records);

        return records;
    }

    private static IReadOnlyList<RegistryInstallRecord> ReadMicrosoftStoreEntriesFromRegistry()
    {
        var records = new List<RegistryInstallRecord>();

        using (var machine = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64))
        using (var packages = machine.OpenSubKey(@"SOFTWARE\Microsoft\GamingServices\PackageRepository\Package", writable: false))
        {
            if (packages is not null)
                records.AddRange(ReadGamingServicesRecords(packages.GetValueNames(), id =>
                {
                    using var package = machine.OpenSubKey(
                        @"SOFTWARE\Microsoft\Windows\CurrentVersion\AppModel\PackageRepository\Packages\" + id,
                        writable: false);
                    return package?.GetValue("Path") as string;
                }));
        }

        ReadSubkeyInstallRecords(
            RegistryHive.CurrentUser,
            RegistryView.Default,
            @"Software\Classes\Local Settings\Software\Microsoft\Windows\CurrentVersion\AppModel\Repository\Packages",
            pathValueNames: new[] { "PackageRootFolder" },
            nameValueNames: new[] { "DisplayName" },
            records);

        return records;
    }

    internal static IReadOnlyList<RegistryInstallRecord> ReadGamingServicesRecords(
        IEnumerable<string> packageIds, Func<string, string?> readPackagePath)
    {
        var records = new List<RegistryInstallRecord>();
        foreach (var id in packageIds.Take(MaxManifestCount))
        {
            if (string.IsNullOrWhiteSpace(id) || id.Contains('\\') || id.Contains('/')) continue;
            var path = readPackagePath(id);
            if (string.IsNullOrWhiteSpace(path)) continue;
            // Gaming Services stores extended DOS paths. Strip only that prefix;
            // UNC/device namespaces still fail the normal local-path validation.
            if (path.StartsWith(@"\\?\", StringComparison.Ordinal)
                && path.Length >= 7 && char.IsAsciiLetter(path[4]) && path[5] == ':' && path[6] == '\\')
                path = path[4..];
            records.Add(new RegistryInstallRecord(path, id, id, "GamingServices Package -> AppModel Packages Path"));
        }
        return records;
    }

    private static void TryReadRegistryString(
        RegistryHive hive,
        RegistryView view,
        string subKeyPath,
        string valueName,
        List<string> results,
        HashSet<string> seen)
    {
        // Always open registry keys read-only (writable: false) and dispose them
        // promptly via 'using' so no native HKEY handles leak.
        using RegistryKey baseKey = RegistryKey.OpenBaseKey(hive, view);
        using RegistryKey? subKey = baseKey.OpenSubKey(subKeyPath, writable: false);
        if (subKey is null)
        {
            return;
        }

        if (subKey.GetValue(valueName) is string value && !string.IsNullOrWhiteSpace(value))
        {
            string normalizedSlashes = value.Replace('/', '\\');
            if (seen.Add(normalizedSlashes))
            {
                results.Add(normalizedSlashes);
            }
        }
    }

    private static void ReadSubkeyInstallRecords(
        RegistryHive hive,
        RegistryView view,
        string parentSubKeyPath,
        string[] pathValueNames,
        string[] nameValueNames,
        List<RegistryInstallRecord> records)
    {
        using RegistryKey baseKey = RegistryKey.OpenBaseKey(hive, view);
        using RegistryKey? parentKey = baseKey.OpenSubKey(parentSubKeyPath, writable: false);
        if (parentKey is null)
        {
            return;
        }

        foreach (string childName in parentKey.GetSubKeyNames())
        {
            using RegistryKey? childKey = parentKey.OpenSubKey(childName, writable: false);
            if (childKey is null)
            {
                continue;
            }

            string? installPath = ReadFirstNonEmptyString(childKey, pathValueNames);
            if (string.IsNullOrWhiteSpace(installPath))
            {
                continue;
            }

            string? displayName = ReadFirstNonEmptyString(childKey, nameValueNames);
            string fullKeyLabel = $"{hive}\\{parentSubKeyPath}\\{childName}";
            records.Add(new RegistryInstallRecord(installPath, displayName, childName, fullKeyLabel));
        }
    }

    private static string? ReadFirstNonEmptyString(RegistryKey key, string[] valueNames)
    {
        foreach (string valueName in valueNames)
        {
            if (key.GetValue(valueName) is string value && !string.IsNullOrWhiteSpace(value))
            {
                return value.Trim();
            }
        }

        return null;
    }

    // -------------------------------------------------------------------------
    // Small Helpers
    // -------------------------------------------------------------------------

    private static string? TryGetJsonString(JsonElement obj, string propertyName)
    {
        if (obj.TryGetProperty(propertyName, out JsonElement value)
            && value.ValueKind == JsonValueKind.String)
        {
            return value.GetString();
        }

        return null;
    }

    private static bool MatchesMw5Name(string? displayName)
    {
        if (string.IsNullOrWhiteSpace(displayName))
        {
            return false;
        }

        return displayName.Contains("MechWarrior 5", StringComparison.OrdinalIgnoreCase)
            || displayName.Contains("MechWarrior5", StringComparison.OrdinalIgnoreCase);
    }

    private static bool MatchesMw5Identifier(string? identifier)
    {
        if (string.IsNullOrWhiteSpace(identifier))
        {
            return false;
        }

        return identifier.Contains("MechWarrior5", StringComparison.OrdinalIgnoreCase)
            || identifier.Contains("MW5Mercs", StringComparison.OrdinalIgnoreCase)
            || identifier.Contains("PiranhaGames.MechWarrior5", StringComparison.OrdinalIgnoreCase);
    }

    private static bool IsSafeSingleFolderName(string folderName)
    {
        if (string.IsNullOrWhiteSpace(folderName)
            || folderName == "."
            || folderName == "..")
        {
            return false;
        }

        if (folderName.IndexOf('\\') >= 0
            || folderName.IndexOf('/') >= 0
            || folderName.IndexOf(':') >= 0
            || folderName.IndexOf('\0') >= 0)
        {
            return false;
        }

        return true;
    }

    private static bool IsAllAsciiDigits(string value)
    {
        if (value.Length == 0)
        {
            return false;
        }

        foreach (char ch in value)
        {
            if (ch < '0' || ch > '9')
            {
                return false;
            }
        }

        return true;
    }

    private static string ResolveDisplayName(string? displayName, DonorStore store)
    {
        if (!string.IsNullOrWhiteSpace(displayName))
        {
            return displayName.Trim();
        }

        return store switch
        {
            DonorStore.Steam => "MechWarrior 5: Mercenaries (Steam)",
            DonorStore.Epic => "MechWarrior 5: Mercenaries (Epic Games)",
            DonorStore.Gog => "MechWarrior 5: Mercenaries (GOG)",
            DonorStore.MicrosoftStore => "MechWarrior 5: Mercenaries (Microsoft Store)",
            _ => "MechWarrior 5: Mercenaries (Manual)"
        };
    }

    private enum VdfTokenKind
    {
        Text,
        OpenBrace,
        CloseBrace
    }

    private readonly record struct VdfToken(VdfTokenKind Kind, string Value);
}

internal sealed record SteamAppManifest(string AppId, string InstallDir, string? Name);

internal sealed record EpicManifestItem(
    string InstallLocation,
    string? DisplayName,
    string? AppName,
    string? MainGameAppName);

internal sealed record RegistryInstallRecord(
    string InstallPath,
    string? DisplayName,
    string? PackageOrAppId,
    string? SourceKey);

internal sealed class DonorDiscoverySources
{
    public Func<IReadOnlyList<string>>? GetSteamRoots { get; init; }
    public Func<string?>? GetEpicManifestsDirectory { get; init; }
    public Func<IReadOnlyList<RegistryInstallRecord>>? GetGogRegistryEntries { get; init; }
    public Func<IReadOnlyList<RegistryInstallRecord>>? GetMicrosoftStoreEntries { get; init; }
    public IReadOnlyList<string>? ProtectedRoots { get; init; }
}
