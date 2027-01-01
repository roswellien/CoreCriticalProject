using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using CoreCriticalModStudio.Core;
using Microsoft.Win32.SafeHandles;

/// <summary>
/// Asset-free unit checks for <see cref="DonorInstallDiscovery"/>.
/// Exercises authored Steam/Epic/GOG/Microsoft Store fixtures, Unreal .pak
/// signature validation, path/reparse/protected-location refusals, size/count
/// bounds, and provider error isolation without accessing a real MW5 install.
/// </summary>
public static class Mw5DiscoveryChecks
{
    /// <summary>
    /// Runs all MW5 donor discovery checks inside an isolated temporary folder.
    /// </summary>
    public static void Run(string root)
    {
        if (string.IsNullOrWhiteSpace(root))
        {
            throw new ArgumentException("Test root folder cannot be empty.", nameof(root));
        }

        Directory.CreateDirectory(root);

        CheckFeatureDefaultRemainsDisabled();
        CheckValidateStandardAndDirectPakLayouts(root);
        CheckPakSignatureRejections(root);
        CheckPathAndProtectedLocationRejections(root);
        CheckReparsePointRejections(root);
        CheckManifestAndArchiveBounds(root);
        CheckSteamManifestDiscovery(root);
        CheckEpicManifestDiscovery(root);
        CheckGogAndMicrosoftStoreDiscovery(root);
        CheckProviderIsolationAndDeduplication(root);
        CheckValidationIsReadOnly(root);
    }

    private static void CheckFeatureDefaultRemainsDisabled()
    {
        Require(
            DonorImportFeature.DefaultEnabled == false,
            "Donor import feature default must remain false.");
    }

    private static void CheckValidateStandardAndDirectPakLayouts(string root)
    {
        string standardInstall = Path.Combine(root, "valid-standard");
        string standardPaks = Path.Combine(standardInstall, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(standardPaks);
        WriteSyntheticUnrealPak(Path.Combine(standardPaks, "MW5Mercs-WindowsNoEditor.pak"), version: 11);

        DonorInstall standard = DonorInstallDiscovery.Validate(standardInstall);
        Require(
            string.Equals(standard.Root, Path.GetFullPath(standardInstall), StringComparison.OrdinalIgnoreCase),
            "Standard layout did not preserve normalized Root.");
        Require(
            string.Equals(standard.PakDirectory, Path.GetFullPath(standardPaks), StringComparison.OrdinalIgnoreCase),
            "Standard layout did not resolve MW5Mercs\\Content\\Paks.");
        Require(standard.Store == DonorStore.Manual, "Single-argument Validate must default to DonorStore.Manual.");
        Require(!string.IsNullOrWhiteSpace(standard.DisplayName), "Validated install must include a DisplayName.");

        // Verify the non-throwing WPF helper succeeds on the same folder.
        bool tryOk = DonorInstallDiscovery.TryValidate(standardInstall, out DonorInstall? triedInstall, out string? error);
        Require(tryOk && triedInstall == standard && error is null, "TryValidate failed on a valid install.");

        // Verify direct Content\Paks layout with an older UE4 pak footer version (v9 and v7).
        string directInstall = Path.Combine(root, "valid-direct");
        string directPaks = Path.Combine(directInstall, "Content", "Paks");
        Directory.CreateDirectory(directPaks);
        WriteSyntheticUnrealPak(Path.Combine(directPaks, "Base-v9.pak"), version: 9);
        WriteSyntheticUnrealPak(Path.Combine(directPaks, "Base-v7.pak"), version: 7);

        DonorInstall direct = DonorInstallDiscovery.Validate(directInstall);
        Require(
            string.Equals(direct.PakDirectory, Path.GetFullPath(directPaks), StringComparison.OrdinalIgnoreCase),
            "Direct Content\\Paks layout was not accepted.");
    }

    private static void CheckPakSignatureRejections(string root)
    {
        // Missing pak folder entirely.
        string noPaksFolder = Path.Combine(root, "missing-paks-folder");
        Directory.CreateDirectory(noPaksFolder);
        Expect<DirectoryNotFoundException>(() => DonorInstallDiscovery.Validate(noPaksFolder));

        // Empty pak folder (no .pak files).
        string emptyPaks = Path.Combine(root, "empty-paks");
        Directory.CreateDirectory(Path.Combine(emptyPaks, "MW5Mercs", "Content", "Paks"));
        Expect<InvalidDataException>(() => DonorInstallDiscovery.Validate(emptyPaks));

        // Text file masquerading as a .pak file.
        string bogusPakRoot = Path.Combine(root, "bogus-pak");
        string bogusPakDir = Path.Combine(bogusPakRoot, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(bogusPakDir);
        File.WriteAllText(Path.Combine(bogusPakDir, "fake.pak"), "this is not an Unreal pak archive");
        Expect<InvalidDataException>(() => DonorInstallDiscovery.Validate(bogusPakRoot));

        // File with valid magic but out-of-bounds index offset.
        string corruptOffsetRoot = Path.Combine(root, "corrupt-offset-pak");
        string corruptOffsetDir = Path.Combine(corruptOffsetRoot, "Content", "Paks");
        Directory.CreateDirectory(corruptOffsetDir);
        WriteSyntheticUnrealPak(
            Path.Combine(corruptOffsetDir, "corrupt.pak"),
            version: 11,
            corruptIndexOffset: true);
        Expect<InvalidDataException>(() => DonorInstallDiscovery.Validate(corruptOffsetRoot));

        // TryValidate must surface the failure cleanly for WPF UI.
        bool ok = DonorInstallDiscovery.TryValidate(bogusPakRoot, out DonorInstall? rejected, out string? error);
        Require(!ok && rejected is null && !string.IsNullOrWhiteSpace(error),
            "TryValidate must return false with an error message for invalid .pak signatures.");
    }

    private static void CheckPathAndProtectedLocationRejections(string root)
    {
        string[] invalidPaths =
        {
            "",
            "   ",
            "relative\\MW5Mercs",
            @"\\server\share\MW5Mercs",
            @"//server/share/MW5Mercs",
            @"\\?\C:\Games\MW5Mercs",
            @"\\.\C:\Games\MW5Mercs",
            Path.Combine(root, "sub", "..", "valid-standard"),
            Path.Combine(root, ".", "valid-standard"),
            "C:\\",
            Path.GetPathRoot(root)!,
            Environment.GetFolderPath(Environment.SpecialFolder.Windows),
            Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData)
        };

        foreach (string invalidPath in invalidPaths)
        {
            Expect<ArgumentException>(() => DonorInstallDiscovery.Validate(invalidPath));
        }

        // Verify an injected protected root rejects a valid-looking install inside it.
        string protectedZone = Path.Combine(root, "protected-zone");
        string protectedInstall = Path.Combine(protectedZone, "MW5");
        string protectedPaks = Path.Combine(protectedInstall, "Content", "Paks");
        Directory.CreateDirectory(protectedPaks);
        WriteSyntheticUnrealPak(Path.Combine(protectedPaks, "valid.pak"), version: 11);

        Expect<ArgumentException>(() =>
            DonorInstallDiscovery.ValidateCore(
                protectedInstall,
                DonorStore.Manual,
                displayName: null,
                protectedRoots: new[] { protectedZone }));
    }

    private static void CheckReparsePointRejections(string root)
    {
        // Real target install that would otherwise pass validation.
        string realTarget = Path.Combine(root, "junction-target");
        string realPaks = Path.Combine(realTarget, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(realPaks);
        WriteSyntheticUnrealPak(Path.Combine(realPaks, "valid.pak"), version: 11);

        // Case 1: The install root itself is a directory junction.
        string rootJunction = Path.Combine(root, "junction-root-alias");
        CreateDirectoryJunction(rootJunction, realTarget);
        try
        {
            Expect<IOException>(() => DonorInstallDiscovery.Validate(rootJunction));
        }
        finally
        {
            Directory.Delete(rootJunction, recursive: false);
        }

        // Case 2: The Paks subdirectory inside a normal root is a directory junction.
        string linkedPaksRoot = Path.Combine(root, "junction-paks-host");
        string linkedContentDir = Path.Combine(linkedPaksRoot, "Content");
        Directory.CreateDirectory(linkedContentDir);
        string paksJunction = Path.Combine(linkedContentDir, "Paks");
        CreateDirectoryJunction(paksJunction, realPaks);
        try
        {
            Expect<IOException>(() => DonorInstallDiscovery.Validate(linkedPaksRoot));
        }
        finally
        {
            Directory.Delete(paksJunction, recursive: false);
        }
    }

    private static void CheckManifestAndArchiveBounds(string root)
    {
        // Bound 1: Archive list count (> 256 .pak files must fail visibly).
        string tooManyPaksRoot = Path.Combine(root, "too-many-paks");
        string tooManyPaksDir = Path.Combine(tooManyPaksRoot, "Content", "Paks");
        Directory.CreateDirectory(tooManyPaksDir);
        for (int index = 0; index <= DonorInstallDiscovery.MaxPakArchiveCount; index++)
        {
            WriteSyntheticUnrealPak(Path.Combine(tooManyPaksDir, $"pack_{index:D3}.pak"), version: 11);
        }

        Expect<InvalidDataException>(() => DonorInstallDiscovery.Validate(tooManyPaksRoot));

        // Bound 2: Epic manifest larger than 1 MiB must fail visibly via diagnostics.
        string epicOversizedDir = Path.Combine(root, "epic-oversized");
        Directory.CreateDirectory(epicOversizedDir);
        string hugeManifestPath = Path.Combine(epicOversizedDir, "huge.item");
        string padding = new string(' ', (int)DonorInstallDiscovery.MaxManifestBytes + 64);
        File.WriteAllText(hugeManifestPath, "{\"DisplayName\":\"MechWarrior 5\"}" + padding, Encoding.UTF8);

        DonorDiscoveryResult oversizedResult = DonorInstallDiscovery.Discover(new DonorDiscoverySources
        {
            GetEpicManifestsDirectory = () => epicOversizedDir
        });
        Require(oversizedResult.Candidates.Count == 0, "Oversized manifest must not produce a candidate.");
        Require(
            ContainsDiagnostic(oversizedResult.Diagnostics, DonorStore.Epic, "epic_manifest_error"),
            "Oversized Epic manifest must record an epic_manifest_error diagnostic.");

        // Bound 3: More than 256 Epic manifest files must emit a limit diagnostic.
        string epicManyDir = Path.Combine(root, "epic-many-manifests");
        Directory.CreateDirectory(epicManyDir);
        for (int index = 0; index <= DonorInstallDiscovery.MaxManifestCount; index++)
        {
            File.WriteAllText(
                Path.Combine(epicManyDir, $"game_{index:D3}.item"),
                "{\"DisplayName\":\"Other Game\",\"InstallLocation\":\"C:\\\\Unused\"}",
                Encoding.UTF8);
        }

        DonorDiscoveryResult manyResult = DonorInstallDiscovery.Discover(new DonorDiscoverySources
        {
            GetEpicManifestsDirectory = () => epicManyDir
        });
        Require(
            ContainsDiagnostic(manyResult.Diagnostics, DonorStore.Epic, "manifest_limit_reached"),
            "Exceeding 256 Epic manifests must emit a manifest_limit_reached diagnostic.");
    }

    private static void CheckSteamManifestDiscovery(string root)
    {
        string steamRoot = Path.Combine(root, "steam-root");
        string steamApps = Path.Combine(steamRoot, "steamapps");
        Directory.CreateDirectory(steamApps);

        string secondLibrary = Path.Combine(root, "steam-library-2");
        string secondSteamApps = Path.Combine(secondLibrary, "steamapps");
        string mw5Root = Path.Combine(secondSteamApps, "common", "MechWarrior 5 Mercenaries");
        string mw5Paks = Path.Combine(mw5Root, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(mw5Paks);
        WriteSyntheticUnrealPak(Path.Combine(mw5Paks, "MW5Mercs-WindowsNoEditor.pak"), version: 11);

        string escapedLibrary = secondLibrary.Replace("\\", "\\\\");
        string vdfContent =
            "// Authored Steam libraryfolders.vdf fixture\n"
            + "\"libraryfolders\"\n"
            + "{\n"
            + "    \"0\"\n"
            + "    {\n"
            + $"        \"path\" \"{steamRoot.Replace("\\", "\\\\")}\"\n"
            + "    }\n"
            + "    \"1\"\n"
            + "    {\n"
            + $"        \"path\" \"{escapedLibrary}\"\n"
            + "        \"apps\"\n"
            + "        {\n"
            + "            \"784080\" \"123456\"\n"
            + "        }\n"
            + "    }\n"
            + "}\n";
        File.WriteAllText(Path.Combine(steamApps, "libraryfolders.vdf"), vdfContent, Encoding.UTF8);

        string acfContent =
            "\"AppState\"\n"
            + "{\n"
            + "    \"appid\" \"784080\"\n"
            + "    \"name\" \"MechWarrior 5: Mercenaries\"\n"
            + "    \"installdir\" \"MechWarrior 5 Mercenaries\"\n"
            + "}\n";
        File.WriteAllText(Path.Combine(secondSteamApps, "appmanifest_784080.acf"), acfContent, Encoding.UTF8);

        DonorDiscoveryResult result = DonorInstallDiscovery.Discover(new DonorDiscoverySources
        {
            GetSteamRoots = () => new[] { steamRoot }
        });

        Require(result.Candidates.Count == 1, "Steam discovery did not find the authored MW5 install.");
        Require(result.Candidates[0].Store == DonorStore.Steam, "Steam candidate did not report DonorStore.Steam.");
        Require(
            string.Equals(result.Candidates[0].Root, Path.GetFullPath(mw5Root), StringComparison.OrdinalIgnoreCase),
            "Steam candidate Root did not match the library install.");
        Require(
            result.Candidates[0].DisplayName == "MechWarrior 5: Mercenaries",
            "Steam candidate DisplayName was not read from appmanifest_784080.acf.");

        // Also test dot-traversal in installdir fails visibly.
        string badSteamRoot = Path.Combine(root, "steam-bad-installdir");
        string badSteamApps = Path.Combine(badSteamRoot, "steamapps");
        Directory.CreateDirectory(badSteamApps);
        File.WriteAllText(
            Path.Combine(badSteamApps, "appmanifest_784080.acf"),
            "\"AppState\" { \"appid\" \"784080\" \"installdir\" \"..\\\\escape\" }",
            Encoding.UTF8);

        DonorDiscoveryResult badResult = DonorInstallDiscovery.Discover(new DonorDiscoverySources
        {
            GetSteamRoots = () => new[] { badSteamRoot }
        });
        Require(badResult.Candidates.Count == 0, "Steam manifest with traversal installdir must be rejected.");
        Require(
            ContainsDiagnostic(badResult.Diagnostics, DonorStore.Steam, "steam_installdir_invalid"),
            "Traversal installdir must record a steam_installdir_invalid diagnostic.");
    }

    private static void CheckEpicManifestDiscovery(string root)
    {
        string manifestsDir = Path.Combine(root, "epic-manifests");
        Directory.CreateDirectory(manifestsDir);

        string epicInstall = Path.Combine(root, "epic-mw5");
        string epicPaks = Path.Combine(epicInstall, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(epicPaks);
        Directory.CreateDirectory(Path.Combine(epicInstall, ".egstore"));
        WriteSyntheticUnrealPak(Path.Combine(epicPaks, "MW5Mercs-WindowsNoEditor.pak"), version: 11);

        // Include one malformed manifest, one unrelated game, and one valid MW5 manifest.
        File.WriteAllText(Path.Combine(manifestsDir, "01-broken.item"), "{ not valid json", Encoding.UTF8);
        File.WriteAllText(
            Path.Combine(manifestsDir, "02-other.item"),
            "{\"DisplayName\":\"Unrelated Game\",\"AppName\":\"Other\",\"InstallLocation\":\"C:\\\\Other\"}",
            Encoding.UTF8);
        File.WriteAllText(
            Path.Combine(manifestsDir, "03-mw5.item"),
            "{\"DisplayName\":\"MechWarrior 5: Mercenaries\",\"AppName\":\"Hoopoe\",\"InstallLocation\":\""
                + epicInstall.Replace("\\", "\\\\") + "\"}",
            Encoding.UTF8);

        DonorDiscoveryResult result = DonorInstallDiscovery.Discover(new DonorDiscoverySources
        {
            GetEpicManifestsDirectory = () => manifestsDir
        });

        Require(result.Candidates.Count == 1, "Epic discovery did not return the valid MW5 manifest.");
        Require(result.Candidates[0].Store == DonorStore.Epic, "Epic candidate did not report DonorStore.Epic.");
        Require(
            ContainsDiagnostic(result.Diagnostics, DonorStore.Epic, "epic_manifest_error"),
            "Malformed Epic manifest must emit a diagnostic without erasing valid manifests.");
        Directory.Delete(Path.Combine(epicInstall, ".egstore"));
        var missingMarker = DonorInstallDiscovery.Discover(new DonorDiscoverySources
        {
            GetEpicManifestsDirectory = () => manifestsDir
        });
        Require(missingMarker.Candidates.Count == 0
            && ContainsDiagnostic(missingMarker.Diagnostics, DonorStore.Epic, "epic_manifest_error"),
            "Epic manifests without an .egstore marker must refuse with a diagnostic.");
    }

    private static void CheckGogAndMicrosoftStoreDiscovery(string root)
    {
        string gogInstall = Path.Combine(root, "gog-mw5");
        string gogPaks = Path.Combine(gogInstall, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(gogPaks);
        WriteSyntheticUnrealPak(Path.Combine(gogPaks, "MW5Mercs-WindowsNoEditor.pak"), version: 11);

        // Microsoft Store layout with MW5Mercs nested under PackageRoot\Content.
        string msPackageRoot = Path.Combine(root, "msstore-mw5");
        string msNestedPaks = Path.Combine(msPackageRoot, "Content", "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(msNestedPaks);
        WriteSyntheticUnrealPak(Path.Combine(msNestedPaks, "MW5Mercs-WindowsNoEditor.pak"), version: 11);

        DonorDiscoveryResult result = DonorInstallDiscovery.Discover(new DonorDiscoverySources
        {
            GetGogRegistryEntries = () => new[]
            {
                new RegistryInstallRecord(Path.Combine(root, "unused"), "Unrelated RPG", "999", "GOG\\999"),
                new RegistryInstallRecord(gogInstall, "MechWarrior 5: Mercenaries", "1635998902", "GOG\\1635998902")
            },
            GetMicrosoftStoreEntries = () => new[]
            {
                new RegistryInstallRecord(
                    msPackageRoot,
                    null,
                    "PiranhaGames.MechWarrior5Mercenaries_1.0.0.0_x64",
                    "GamingServices\\MW5")
            }
        });

        Require(result.Candidates.Count == 2, "GOG and Microsoft Store discovery did not return both valid installs.");
        Require(result.Candidates[0].Store == DonorStore.Gog, "First candidate should be GOG.");
        Require(result.Candidates[1].Store == DonorStore.MicrosoftStore, "Second candidate should be Microsoft Store.");
        Require(
            string.Equals(
                result.Candidates[1].PakDirectory,
                Path.GetFullPath(msNestedPaks),
                StringComparison.OrdinalIgnoreCase),
            "Microsoft Store nested Content\\MW5Mercs\\Content\\Paks layout was not resolved.");
    }

    private static void CheckProviderIsolationAndDeduplication(string root)
    {
        string sharedInstall = Path.Combine(root, "shared-mw5");
        string sharedPaks = Path.Combine(sharedInstall, "Content", "Paks");
        Directory.CreateDirectory(sharedPaks);
        WriteSyntheticUnrealPak(Path.Combine(sharedPaks, "MW5Mercs-WindowsNoEditor.pak"), version: 11);

        DonorDiscoveryResult result = DonorInstallDiscovery.Discover(new DonorDiscoverySources
        {
            GetSteamRoots = () => throw new UnauthorizedAccessException("Simulated Steam registry denial."),
            GetEpicManifestsDirectory = () => throw new IOException("Simulated Epic I/O error."),
            GetGogRegistryEntries = () => new[]
            {
                new RegistryInstallRecord(sharedInstall, "MechWarrior 5: Mercenaries", "gog-mw5", "GOG\\mw5")
            },
            GetMicrosoftStoreEntries = () => new[]
            {
                // Same root reported by a second provider should be deduplicated.
                new RegistryInstallRecord(sharedInstall, "MechWarrior 5: Mercenaries", "PiranhaGames.MechWarrior5", "MS\\mw5")
            }
        });

        Require(
            result.Candidates.Count == 1,
            "Provider errors must not erase valid candidates, and duplicate roots must be deduplicated.");
        Require(
            ContainsDiagnostic(result.Diagnostics, DonorStore.Steam, "provider_error"),
            "Steam provider exception was not captured in Diagnostics.");
        Require(
            ContainsDiagnostic(result.Diagnostics, DonorStore.Epic, "provider_error"),
            "Epic provider exception was not captured in Diagnostics.");
    }

    private static void CheckValidationIsReadOnly(string root)
    {
        string installRoot = Path.Combine(root, "readonly-check");
        string pakDir = Path.Combine(installRoot, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(pakDir);
        string pakPath = Path.Combine(pakDir, "MW5Mercs-WindowsNoEditor.pak");
        WriteSyntheticUnrealPak(pakPath, version: 11);

        DateTime beforeWriteUtc = File.GetLastWriteTimeUtc(pakPath);
        string[] beforeEntries = Directory.GetFileSystemEntries(installRoot, "*", SearchOption.AllDirectories);

        DonorInstall validated = DonorInstallDiscovery.Validate(installRoot);
        Require(validated.Root.Length > 0, "Read-only check failed validation.");

        DateTime afterWriteUtc = File.GetLastWriteTimeUtc(pakPath);
        string[] afterEntries = Directory.GetFileSystemEntries(installRoot, "*", SearchOption.AllDirectories);

        Require(beforeWriteUtc == afterWriteUtc, "Validation altered the .pak file modification timestamp.");
        Require(beforeEntries.Length == afterEntries.Length, "Validation created or removed files inside the install.");
    }

    /// <summary>
    /// Writes a minimal, syntactically valid Unreal Engine .pak file footer
    /// (with zero game assets or executable code) for unit testing.
    /// </summary>
    internal static void WriteSyntheticUnrealPak(
        string filePath,
        int version,
        bool corruptIndexOffset = false)
    {
        int offsetFromEnd = version switch
        {
            >= 1 and <= 7 => 44,
            8 => 204,
            9 => 205,
            >= 10 and <= 12 => 204,
            _ => throw new ArgumentOutOfRangeException(nameof(version))
        };

        int prefixBytes = version >= 4 ? 17 : 0;
        const int payloadBytes = 32;
        byte[] bytes = new byte[payloadBytes + prefixBytes + offsetFromEnd];
        int magicPos = bytes.Length - offsetFromEnd;

        BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(magicPos, 4), 0x5A6F12E1u);
        BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(magicPos + 4, 4), version);

        long indexOffset = corruptIndexOffset ? bytes.Length + 1024L : 0L;
        long indexSize = 16L;
        BinaryPrimitives.WriteInt64LittleEndian(bytes.AsSpan(magicPos + 8, 8), indexOffset);
        BinaryPrimitives.WriteInt64LittleEndian(bytes.AsSpan(magicPos + 16, 8), indexSize);

        File.WriteAllBytes(filePath, bytes);
    }

    private static bool ContainsDiagnostic(
        IReadOnlyList<DonorDiscoveryDiagnostic> diagnostics,
        DonorStore store,
        string code)
    {
        foreach (DonorDiscoveryDiagnostic diagnostic in diagnostics)
        {
            if (diagnostic.Store == store && string.Equals(diagnostic.Code, code, StringComparison.Ordinal))
            {
                return true;
            }
        }

        return false;
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
        {
            throw new Exception(message);
        }
    }

    private static void Expect<TException>(Action action) where TException : Exception
    {
        try
        {
            action();
        }
        catch (TException)
        {
            return;
        }

        throw new Exception($"Expected {typeof(TException).Name} to be thrown.");
    }

    // -------------------------------------------------------------------------
    // Pure-C# Windows Directory Junction Helper (No Subprocess / No Elevation)
    // -------------------------------------------------------------------------

    private const uint GenericWrite = 0x40000000;
    private const uint FileShareReadWriteDelete = 0x00000007;
    private const uint OpenExisting = 3;
    private const uint FileFlagBackupSemantics = 0x02000000;
    private const uint FileFlagOpenReparsePoint = 0x00200000;
    private const uint FsctlSetReparsePoint = 0x000900A4;
    private const uint IoReparseTagMountPoint = 0xA0000003;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFileW(
        string fileName,
        uint desiredAccess,
        uint shareMode,
        IntPtr securityAttributes,
        uint creationDisposition,
        uint flagsAndAttributes,
        IntPtr templateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool DeviceIoControl(
        SafeFileHandle device,
        uint ioControlCode,
        byte[] inBuffer,
        int inBufferSize,
        IntPtr outBuffer,
        int outBufferSize,
        out int bytesReturned,
        IntPtr overlapped);

    private static void CreateDirectoryJunction(string junctionPath, string targetPath)
    {
        Directory.CreateDirectory(junctionPath);

        string fullTarget = Path.GetFullPath(targetPath);
        string substituteName = @"\??\" + fullTarget;
        byte[] substituteBytes = Encoding.Unicode.GetBytes(substituteName);
        byte[] printBytes = Encoding.Unicode.GetBytes(fullTarget);

        // REPARSE_DATA_BUFFER layout for IO_REPARSE_TAG_MOUNT_POINT:
        // Header (8 bytes) + MountPoint header (8 bytes) + SubstituteName + NUL + PrintName + NUL.
        int pathBufferLength = substituteBytes.Length + 2 + printBytes.Length + 2;
        int reparseDataLength = 8 + pathBufferLength;
        byte[] buffer = new byte[8 + reparseDataLength];

        BinaryPrimitives.WriteUInt32LittleEndian(buffer.AsSpan(0, 4), IoReparseTagMountPoint);
        BinaryPrimitives.WriteUInt16LittleEndian(buffer.AsSpan(4, 2), (ushort)reparseDataLength);
        BinaryPrimitives.WriteUInt16LittleEndian(buffer.AsSpan(6, 2), 0);
        BinaryPrimitives.WriteUInt16LittleEndian(buffer.AsSpan(8, 2), 0);
        BinaryPrimitives.WriteUInt16LittleEndian(buffer.AsSpan(10, 2), (ushort)substituteBytes.Length);
        BinaryPrimitives.WriteUInt16LittleEndian(buffer.AsSpan(12, 2), (ushort)(substituteBytes.Length + 2));
        BinaryPrimitives.WriteUInt16LittleEndian(buffer.AsSpan(14, 2), (ushort)printBytes.Length);

        Buffer.BlockCopy(substituteBytes, 0, buffer, 16, substituteBytes.Length);
        Buffer.BlockCopy(printBytes, 0, buffer, 16 + substituteBytes.Length + 2, printBytes.Length);

        using SafeFileHandle handle = CreateFileW(
            junctionPath,
            GenericWrite,
            FileShareReadWriteDelete,
            IntPtr.Zero,
            OpenExisting,
            FileFlagBackupSemantics | FileFlagOpenReparsePoint,
            IntPtr.Zero);

        if (handle.IsInvalid)
        {
            throw new IOException(
                $"Failed to open junction directory '{junctionPath}' (Win32 error {Marshal.GetLastWin32Error()}).");
        }

        bool ok = DeviceIoControl(
            handle,
            FsctlSetReparsePoint,
            buffer,
            buffer.Length,
            IntPtr.Zero,
            0,
            out _,
            IntPtr.Zero);

        if (!ok)
        {
            throw new IOException(
                $"Failed to set directory junction reparse point on '{junctionPath}' (Win32 error {Marshal.GetLastWin32Error()}).");
        }
    }
}
