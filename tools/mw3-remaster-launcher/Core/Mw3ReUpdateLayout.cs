using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace MW3RemasterLauncher.Core;

public sealed record Mw3ReBundledRuntime(string Root, Mw3ReRuntimeContract Contract, Version? Version, bool HasVersionMarker);
public sealed record Mw3ReResolvedRuntime(string Root, Mw3ReRuntimeContract Contract, Version? Version, bool IsUpdated);

/// <summary>MW3-RE runtime update validation, version identification, and selection helpers.</summary>
public static class Mw3ReUpdateLayout
{
    public const string PreparationContract = "mw3-re-runtime-v1";
    public const string PreparerName = "InstallPrecompiledRuntime.exe";
    public const string RuntimeVersionMarker = "metadata/runtime-version.txt";
    public static readonly Version MinimumLauncherFloor = new(1, 0, 73);
    public const string FullInstallerUpgradeMessage =
        "This bundled MW3-RE installation has no verified runtime version marker. " +
        "The game remains playable; install the latest full Core Critical installer once to enable MW3-RE updates.";

    // Exact runtime.json SHA-256 -> numeric version from verified prior release receipts.
    // Keep empty unless verified historical release receipts are recorded; never fabricate entries.
    public static IReadOnlyDictionary<string, Version> VerifiedLegacyRuntimeHashes { get; } =
        new Dictionary<string, Version>(StringComparer.OrdinalIgnoreCase);

    public static bool TryParseStrictVersion(string? text, out Version? version)
    {
        version = null;
        if (string.IsNullOrEmpty(text) || text.Length > 32) return false;
        foreach (var ch in text)
            if ((ch < '0' || ch > '9') && ch != '.') return false;
        var parts = text.Split('.');
        if (parts.Length != 3) return false;
        var numbers = new int[3];
        for (var i = 0; i < 3; i++)
        {
            var part = parts[i];
            if (part.Length == 0 || (part.Length > 1 && part[0] == '0') ||
                !int.TryParse(part, NumberStyles.None, CultureInfo.InvariantCulture, out numbers[i]))
                return false;
        }
        version = new Version(numbers[0], numbers[1], numbers[2]);
        return true;
    }

    public static bool TryParseStrictVersionBytes(ReadOnlySpan<byte> bytes, out Version? version)
    {
        version = null;
        if (bytes.IsEmpty || bytes.Length > 32) return false;
        foreach (var b in bytes)
            if ((b < (byte)'0' || b > (byte)'9') && b != (byte)'.') return false;
        return TryParseStrictVersion(Encoding.ASCII.GetString(bytes), out version);
    }

    public static Version ReadPinnedRuntimeVersion(Mw3ReRuntimeContract contract)
    {
        var path = contract.FindDeclaredFile(RuntimeVersionMarker)
            ?? throw new InvalidDataException("MW3-RE runtime is missing pinned " + RuntimeVersionMarker + ".");
        PackStorage.EnsureNoLinks(path);
        var buffer = new byte[33];
        int read;
        using (var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
            read = stream.Read(buffer, 0, buffer.Length);
        if (read == 0 || read > 32 || !TryParseStrictVersionBytes(buffer.AsSpan(0, read), out var version))
            throw new InvalidDataException("Invalid MW3-RE runtime version marker.");
        return version!;
    }

    public static Mw3ReBundledRuntime? TryReadBundled(string application,
        IReadOnlyDictionary<string, Version>? legacyRuntimeHashes = null)
    {
        var root = Path.Combine(Path.GetFullPath(application), NativeGameRunner.RuntimeFolder);
        var manifest = Path.Combine(root, "runtime.json");
        if (!File.Exists(manifest)) return null;
        var contract = Mw3ReRuntimeContract.ReadStructure(root);
        if (contract.FindDeclaredFile(RuntimeVersionMarker) != null)
            return new(root, contract, ReadPinnedRuntimeVersion(contract), true);
        using var stream = File.OpenRead(PackStorage.Resolve(root, "runtime.json"));
        if (stream.Length > PackStorage.MaxJsonBytes) throw new InvalidDataException("JSON file exceeds maximum size.");
        var hash = Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
        var lookup = legacyRuntimeHashes ?? VerifiedLegacyRuntimeHashes;
        lookup.TryGetValue(hash, out var mapped);
        return new(root, contract, mapped, false);
    }

    public static bool CanUseRuntimeUpdates(string application,
        IReadOnlyDictionary<string, Version>? legacyRuntimeHashes = null)
    {
        if (!NativeGameRunner.UsesBundledMw3Re(application)) return true;
        try { return TryReadBundled(application, legacyRuntimeHashes)?.Version != null; }
        catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException)
        {
            return false;
        }
    }

    public static void ValidateManifest(RuntimeUpdateManifest manifest, Version? launcherVersion)
    {
        if (!TryParseStrictVersion(manifest.Version, out _))
            throw new InvalidDataException("MW3-RE update version must be strict ASCII numeric X.Y.Z.");
        if (!TryParseStrictVersion(manifest.MinimumLauncherVersion, out var minimum) || minimum! < MinimumLauncherFloor)
            throw new InvalidDataException("MW3-RE updates require a minimum launcher version of at least 1.0.73.");
        if (launcherVersion == null || minimum > launcherVersion)
            throw new InvalidDataException("This update requires a newer launcher.");
        if (manifest.OriginalInputs.Count != 1 ||
            !manifest.OriginalInputs.Keys.Single().Equals("MECH3.EXE", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("MW3-RE updates require exactly MECH3.EXE in original_inputs.");
        if (!string.Equals(manifest.Preparer, PreparerName, StringComparison.Ordinal) ||
            !manifest.Files.ContainsKey(manifest.Preparer))
            throw new InvalidDataException("MW3-RE updates require the pinned " + PreparerName + " preparer.");
        _ = RuntimePayloadPins(manifest);
    }

    public static Dictionary<string, UpdateFile> RuntimePayloadPins(RuntimeUpdateManifest manifest)
    {
        var pins = new Dictionary<string, UpdateFile>(StringComparer.OrdinalIgnoreCase);
        foreach (var (name, pin) in manifest.Files)
        {
            if (!name.StartsWith("Runtime/", StringComparison.Ordinal)) continue;
            var relative = name["Runtime/".Length..];
            PackStorage.ValidatePath(relative);
            if (!pins.TryAdd(relative, pin))
                throw new InvalidDataException("Duplicate MW3-RE runtime payload path.");
        }
        if (!pins.ContainsKey("runtime.json") || !pins.ContainsKey(RuntimeVersionMarker))
            throw new InvalidDataException("MW3-RE update must include complete signed Runtime/ inventory and version marker.");
        return pins;
    }

    public static Mw3ReRuntimeContract ValidateRuntimeDirectory(string runtimeRoot, RuntimeUpdateManifest manifest)
    {
        var root = Path.GetFullPath(runtimeRoot);
        PackStorage.EnsureNoLinks(root);
        var pins = RuntimePayloadPins(manifest);
        foreach (var (relative, pin) in pins)
            RuntimeUpdates.VerifyFile(PackStorage.Resolve(root, relative), pin);
        void Inspect(string directory)
        {
            PackStorage.EnsureNoLinks(directory);
            foreach (var file in Directory.EnumerateFiles(directory))
            {
                PackStorage.EnsureNoLinks(file);
                var relative = Path.GetRelativePath(root, file).Replace('\\', '/');
                if (!pins.ContainsKey(relative))
                    throw new InvalidDataException("Unlisted file in MW3-RE runtime directory: " + relative);
            }
            foreach (var child in Directory.EnumerateDirectories(directory)) Inspect(child);
        }
        Inspect(root);
        var contract = Mw3ReRuntimeContract.ReadStructure(root);
        Mw3RePlanningProfile.Read(contract);
        var markerVersion = ReadPinnedRuntimeVersion(contract);
        if (!TryParseStrictVersion(manifest.Version, out var expected) || markerVersion != expected)
            throw new InvalidDataException("MW3-RE runtime version marker does not match the signed update version.");
        return contract;
    }

    public static string EnvelopePath(string store, string version) =>
        PackStorage.Resolve(store, "envelopes/" + PackStorage.ValidateId(version) + ".mw3update");

    public static void WriteEnvelope(string store, string version, byte[] envelopeBytes)
    {
        var path = EnvelopePath(store, version);
        PackStorage.EnsureNoLinks(path);
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        if (File.Exists(path))
        {
            var existing = ReadEnvelope(path);
            if (!existing.SequenceEqual(envelopeBytes))
                throw new InvalidDataException("A different update already owns this MW3-RE runtime version.");
            return;
        }
        var temporary = path + "." + Guid.NewGuid().ToString("N");
        using (var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            stream.Write(envelopeBytes, 0, envelopeBytes.Length);
            stream.Flush(true);
        }
        File.Move(temporary, path);
    }

    internal static VerifiedRuntimeUpdate VerifyInstalledVersion(string application, string store,
        RuntimeUpdateTrust trust, string version, out Mw3ReRuntimeContract contract)
    {
        var envelopePath = EnvelopePath(store, version);
        if (!File.Exists(envelopePath))
            throw new InvalidDataException("Missing signed update envelope for MW3-RE runtime " + version + ".");
        var verified = new RuntimeUpdates(application, trust).Verify(ReadEnvelope(envelopePath));
        if (verified.Manifest.PreparationContract != PreparationContract ||
            !string.Equals(verified.Manifest.Version, version, StringComparison.Ordinal))
            throw new InvalidDataException("Signed update envelope does not match selected MW3-RE runtime version.");
        var root = PackStorage.Resolve(store, "versions/" + PackStorage.ValidateId(version));
        contract = ValidateRuntimeDirectory(root, verified.Manifest);
        return verified;
    }

    internal static void VerifyReuse(string application, string store, RuntimeUpdateTrust trust,
        VerifiedRuntimeUpdate update, string installedRoot)
    {
        var envelopePath = EnvelopePath(store, update.Manifest.Version);
        if (!File.Exists(envelopePath))
            throw new InvalidDataException("Interrupted MW3-RE update has no signed envelope and cannot be activated.");
        var verified = new RuntimeUpdates(application, trust).Verify(ReadEnvelope(envelopePath));
        if (verified.ManifestSha256 != update.ManifestSha256 ||
            verified.Manifest.PreparationContract != PreparationContract ||
            !string.Equals(verified.Manifest.Version, update.Manifest.Version, StringComparison.Ordinal))
            throw new InvalidDataException("A different update already owns this MW3-RE runtime version.");
        ValidateRuntimeDirectory(installedRoot, verified.Manifest);
    }

    internal static Version RequireBundledVersion(string application,
        IReadOnlyDictionary<string, Version>? legacyRuntimeHashes = null)
    {
        var bundled = TryReadBundled(application, legacyRuntimeHashes)
            ?? throw new FileNotFoundException("The bundled MW3-RE runtime is missing. Repair the Core Critical installation.");
        return bundled.Version ?? throw new InvalidDataException(FullInstallerUpgradeMessage);
    }

    internal static string? ValidateRollbackTarget(string application, string store, RuntimeUpdateTrust trust,
        string? previous, IReadOnlyDictionary<string, Version>? legacyRuntimeHashes = null)
    {
        var bundled = TryReadBundled(application, legacyRuntimeHashes);
        if (previous != null)
        {
            if (!TryParseStrictVersion(previous, out var previousVersion))
                throw new InvalidDataException("Previous MW3-RE runtime version is invalid.");
            if (bundled?.Version != null && previousVersion! <= bundled.Version)
            {
                Mw3RePlanningProfile.Read(bundled.Contract);
                return null;
            }
            VerifyInstalledVersion(application, store, trust, previous, out _);
            return previous;
        }
        if (bundled == null)
            throw new InvalidDataException("The bundled MW3-RE runtime is missing. Repair the Core Critical installation.");
        Mw3RePlanningProfile.Read(bundled.Contract);
        return null;
    }

    public static string? SelectedUpdateRoot(string application, string? dataRoot = null,
        RuntimeUpdateTrust? trustOverride = null, IReadOnlyDictionary<string, Version>? legacyRuntimeHashes = null)
    {
        var resolved = ResolveRuntime(application, dataRoot, gateHeld: false, allowRetire: true,
            requireBundledContract: false, trustOverride, legacyRuntimeHashes);
        return resolved is { IsUpdated: true } ? resolved.Root : null;
    }

    public static string? ResolveRuntimeRoot(string application, string? dataRoot = null, bool gateHeld = false,
        RuntimeUpdateTrust? trustOverride = null, IReadOnlyDictionary<string, Version>? legacyRuntimeHashes = null)
    {
        var app = Path.GetFullPath(application);
        var updates = new RuntimeUpdates(app, trustOverride ?? new("", new()), dataRoot);
        var state = ReadStateOrThrow(updates);
        if (state.Active == null)
        {
            var bundledRoot = Path.Combine(app, NativeGameRunner.RuntimeFolder);
            return File.Exists(Path.Combine(bundledRoot, "runtime.json")) ? bundledRoot : null;
        }
        var resolved = ResolveRuntime(app, dataRoot, gateHeld, allowRetire: true,
            requireBundledContract: false, trustOverride, legacyRuntimeHashes);
        return resolved?.Root;
    }

    public static Mw3ReResolvedRuntime ResolveForLaunch(string application, string? dataRoot = null,
        RuntimeUpdateTrust? trustOverride = null, IReadOnlyDictionary<string, Version>? legacyRuntimeHashes = null) =>
        ResolveRuntime(application, dataRoot, gateHeld: true, allowRetire: true,
            requireBundledContract: true, trustOverride, legacyRuntimeHashes)
        ?? throw new FileNotFoundException("The bundled MW3-RE runtime is missing. Repair the Core Critical installation.");

    public static Mw3ReResolvedRuntime? ResolveRuntime(string application, string? dataRoot, bool gateHeld,
        bool allowRetire = true, bool requireBundledContract = true, RuntimeUpdateTrust? trustOverride = null,
        IReadOnlyDictionary<string, Version>? legacyRuntimeHashes = null)
    {
        var app = Path.GetFullPath(application);
        var effectiveDataRoot = dataRoot ?? LauncherPaths.DataRoot;
        var updates = new RuntimeUpdates(app, trustOverride ?? new("", new()), effectiveDataRoot);
        var state = ReadStateOrThrow(updates);
        if (state.Active == null)
        {
            if (!requireBundledContract) return null;
            var bundledOnly = TryReadBundled(app, legacyRuntimeHashes);
            return bundledOnly == null ? null
                : new(bundledOnly.Root, bundledOnly.Contract, bundledOnly.Version, IsUpdated: false);
        }

        Mw3ReBundledRuntime? bundled = null;
        try { bundled = TryReadBundled(app, legacyRuntimeHashes); }
        catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException) { }

        if (bundled?.Version != null && TryParseStrictVersion(state.Active, out var activeVersion) &&
            activeVersion! <= bundled.Version)
        {
            if (allowRetire) RetireSuperseded(app, effectiveDataRoot, bundled.Version, gateHeld);
            return new(bundled.Root, bundled.Contract, bundled.Version, IsUpdated: false);
        }

        try
        {
            var trust = trustOverride is { PublicKeys.Count: > 0 } ? trustOverride : RuntimeUpdates.ReadTrust(app);
            var verified = VerifyInstalledVersion(app, updates.Store, trust, state.Active, out var contract);
            TryParseStrictVersion(verified.Manifest.Version, out var verifiedVersion);
            return new(contract.Root, contract, verifiedVersion, IsUpdated: true);
        }
        catch (Exception error) when (error is IOException or InvalidDataException or CryptographicException or
            JsonException or FormatException or UnauthorizedAccessException)
        {
            throw new InvalidDataException(
                "The active MW3-RE runtime update is invalid or damaged (" + error.Message +
                "). Roll back to the previous version in Updates, or repair the Core Critical installation.", error);
        }
    }

    private static void RetireSuperseded(string application, string dataRoot, Version bundledVersion, bool gateHeld)
    {
        FileStream? gate = null;
        try
        {
            if (!gateHeld) gate = GameUpdateGate.Acquire(dataRoot);
            var updates = new RuntimeUpdates(application, new("", new()), dataRoot);
            using var storageLock = updates.MutationLock();
            var current = updates.State();
            if (current.Active == null || !TryParseStrictVersion(current.Active, out var activeVersion) ||
                activeVersion! > bundledVersion)
                return;
            var nextPrevious = current.Previous != null &&
                TryParseStrictVersion(current.Previous, out var previousVersion) &&
                previousVersion! > bundledVersion ? current.Previous : null;
            updates.WriteState(new(null, nextPrevious, current.HighestSequence));
        }
        catch (Exception error) when (!gateHeld && error is InvalidOperationException or IOException)
        {
            // A running game holds the gate; the newer bundled version still wins for read-only inspection.
        }
        finally { gate?.Dispose(); }
    }

    private static RuntimeUpdateState ReadStateOrThrow(RuntimeUpdates updates)
    {
        try { return updates.State(); }
        catch (Exception error) when (error is IOException or InvalidDataException or JsonException)
        {
            throw new InvalidDataException(
                "The MW3-RE runtime selection state is invalid or damaged (" + error.Message +
                "). Roll back to the previous version in Updates, or repair the Core Critical installation.", error);
        }
    }

    private static byte[] ReadEnvelope(string path)
    {
        PackStorage.EnsureNoLinks(path);
        if (new FileInfo(path).Length > 2 * 1024 * 1024)
            throw new InvalidDataException("Update metadata is too large.");
        return File.ReadAllBytes(path);
    }
}
