using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace MW3RemasterLauncher.Core;

/// <summary>
/// The explicit out-of-band context for a local Mod Studio development pack. Ordinary
/// validation is the default everywhere; nothing inside a pack, project or archive can
/// turn this on. The reserved development <c>min_engine_version</c> 0.0.0 is accepted
/// only with this context, and the context relaxes no other check.
/// </summary>
public readonly record struct LocalModStudioDevelopment(bool Enabled)
{
    public static readonly LocalModStudioDevelopment Ordinary = new(false);
    public static readonly LocalModStudioDevelopment Development = new(true);
    public static implicit operator LocalModStudioDevelopment(bool enabled) => new(enabled);
}

/// <summary>
/// Verified local Mod Studio evidence for one development install: the checked archive's
/// digest, the Studio export run that produced it, and the runtime that was tested.
/// The launcher never derives this from pack names, paths, provenance or manifest fields.
/// </summary>
public sealed record LocalStudioDevelopmentRequest(
    string ArchiveSha256, string PreparationDirectory, string RuntimeSha256, string RuntimeVersion)
{
    public void Validate()
    {
        RequireSha256(ArchiveSha256, nameof(ArchiveSha256));
        RequireSha256(RuntimeSha256, nameof(RuntimeSha256));
        PackLibrary.RequireOrdinaryPath(PreparationDirectory);
        if (!Path.IsPathFullyQualified(PreparationDirectory))
            throw new InvalidDataException("The preparation directory must be an absolute local path.");
        if (string.IsNullOrWhiteSpace(RuntimeVersion) || RuntimeVersion.Length > 80)
            throw new InvalidDataException("The tested runtime version is missing or too long.");
    }

    private static void RequireSha256(string value, string name)
    {
        if (!Regex.IsMatch(value, @"\A[0-9a-fA-F]{64}\z"))
            throw new InvalidDataException(name + " must be a SHA-256 hex digest.");
    }
}

/// <summary>
/// A launcher-owned receipt at <c>&lt;pack-library&gt;/.studio-development/&lt;pack-id&gt;.json</c>,
/// outside the pack tree. It binds an installed development pack to the archive digest,
/// the installed manifest and file-inventory digests, the Studio preparation identity and
/// the tested runtime digest. It is local workflow evidence, not publisher authentication:
/// copying or publishing the archive carries no receipt.
/// </summary>
public sealed record StudioDevelopmentReceipt(
    int Version,
    string PackId,
    string ArchiveSha256,
    string InstalledManifestSha256,
    string FilesInventorySha256,
    string PreparationDirectory,
    string RuntimeSha256,
    string RuntimeVersion)
{
    public const int CurrentVersion = 1;
    // The closed field set is a few hundred bytes; the cap only stops a hand-edited or
    // foreign file from being read as something huge.
    public const long MaxBytes = 64 * 1024;

    private static readonly string[] Fields =
    [
        "version", "pack_id", "archive_sha256", "installed_manifest_sha256",
        "files_inventory_sha256", "preparation_directory", "runtime_sha256", "runtime_version"
    ];

    public byte[] ToBytes()
    {
        var node = new JsonObject
        {
            ["version"] = Version,
            ["pack_id"] = PackId,
            ["archive_sha256"] = ArchiveSha256,
            ["installed_manifest_sha256"] = InstalledManifestSha256,
            ["files_inventory_sha256"] = FilesInventorySha256,
            ["preparation_directory"] = PreparationDirectory,
            ["runtime_sha256"] = RuntimeSha256,
            ["runtime_version"] = RuntimeVersion,
        };
        return JsonSerializer.SerializeToUtf8Bytes(node);
    }

    /// <summary>Reads a receipt strictly: closed field set, no duplicate keys, exact types.</summary>
    public static StudioDevelopmentReceipt ParseStrict(byte[] bytes)
    {
        if (bytes.LongLength > MaxBytes)
            throw new InvalidDataException("The local Mod Studio development receipt exceeds its size cap.");
        JsonDocument document;
        try
        {
            document = JsonDocument.Parse(bytes, new JsonDocumentOptions { MaxDepth = 64 });
        }
        catch (JsonException error)
        {
            throw new InvalidDataException("The local Mod Studio development receipt is not valid JSON: " + error.Message, error);
        }
        using (document)
        {
            var root = document.RootElement;
            PackStorage.ValidateUniqueProperties(root);
            if (root.ValueKind != JsonValueKind.Object)
                throw new InvalidDataException("The local Mod Studio development receipt must be a JSON object.");
            var names = root.EnumerateObject().Select(property => property.Name).ToArray();
            if (names.Length != Fields.Length || names.Any(name => !Fields.Contains(name)))
                throw new InvalidDataException("The local Mod Studio development receipt must hold exactly the fields " +
                    string.Join(", ", Fields) + ".");
            var version = root.GetProperty("version");
            if (version.ValueKind != JsonValueKind.Number || !version.TryGetInt32(out var versionNumber)
                || versionNumber != CurrentVersion)
                throw new InvalidDataException("Unsupported local Mod Studio development receipt version.");
            string Text(string field)
            {
                var value = root.GetProperty(field);
                if (value.ValueKind != JsonValueKind.String)
                    throw new InvalidDataException($"The receipt field {field} must be a string.");
                return value.GetString()!;
            }
            string Sha(string field)
            {
                var value = Text(field);
                if (!Regex.IsMatch(value, @"\A[0-9a-f]{64}\z"))
                    throw new InvalidDataException($"The receipt field {field} must be a lowercase SHA-256 hex digest.");
                return value;
            }
            var packId = PackStorage.ValidateId(Text("pack_id"));
            var preparation = Text("preparation_directory");
            if (preparation.Length == 0 || preparation.Length > 4096)
                throw new InvalidDataException("The receipt field preparation_directory is not a usable path.");
            var runtimeVersion = Text("runtime_version");
            if (runtimeVersion.Length == 0 || runtimeVersion.Length > 80)
                throw new InvalidDataException("The receipt field runtime_version is missing or too long.");
            return new StudioDevelopmentReceipt(versionNumber, packId, Sha("archive_sha256"),
                Sha("installed_manifest_sha256"), Sha("files_inventory_sha256"), preparation,
                Sha("runtime_sha256"), runtimeVersion);
        }
    }
}

/// <summary>
/// The receipt store and the admission rules for local Mod Studio development packs.
/// Pack discovery ignores the dot-prefixed receipt folder, so a receipt is never an
/// installed pack. All operations assume the caller holds the pack storage lock.
/// </summary>
public static class LocalStudioDevelopment
{
    public const string FolderName = ".studio-development";
    private const string PendingPrefix = ".pending-";
    private const string RollbackPrefix = ".rollback-";

    public static string Folder(string modsRoot) =>
        Path.Combine(Path.GetFullPath(modsRoot), FolderName);

    /// <summary>The receipt path for a pack id; the id is validated before it reaches a path.</summary>
    public static string ReceiptPath(string modsRoot, string packId)
    {
        var id = PackStorage.ValidateId(packId);
        return Path.Combine(Folder(modsRoot), id + ".json");
    }

    private static string RollbackReceiptPath(string modsRoot, string packId)
    {
        var id = PackStorage.ValidateId(packId);
        return Path.Combine(Folder(modsRoot), RollbackPrefix + id + ".json");
    }

    private static void CheckPendingName(string name)
    {
        if (!name.StartsWith(PendingPrefix, StringComparison.Ordinal) || !name.EndsWith(".json", StringComparison.Ordinal)
            || name.Contains('/') || name.Contains('\\') || name.Contains(".."))
            throw new InvalidDataException("Invalid pending receipt name: " + name);
    }

    /// <summary>Writes the receipt to a pending file; the transaction commits it by renaming.</summary>
    public static string WritePending(string modsRoot, StudioDevelopmentReceipt receipt)
    {
        var folder = Folder(modsRoot);
        PackStorage.EnsureNoLinks(folder);
        Directory.CreateDirectory(folder);
        var name = PendingPrefix + Guid.NewGuid().ToString("N") + ".json";
        var path = Path.Combine(folder, name);
        File.WriteAllBytes(path, receipt.ToBytes());
        PackStorage.EnsureNoLinks(path);
        return name;
    }

    /// <summary>Atomically replaces the active receipt with a pending one.</summary>
    public static void CommitPending(string modsRoot, string packId, string pendingName)
    {
        CheckPendingName(pendingName);
        var pending = Path.Combine(Folder(modsRoot), pendingName);
        PackStorage.EnsureNoLinks(pending);
        if (!File.Exists(pending))
            throw new InvalidDataException("The pending development receipt is missing.");
        var final = ReceiptPath(modsRoot, packId);
        File.Move(pending, final, overwrite: true);
        PackStorage.EnsureNoLinks(final);
    }

    public static void DiscardPending(string modsRoot, string pendingName)
    {
        CheckPendingName(pendingName);
        var pending = Path.Combine(Folder(modsRoot), pendingName);
        PackStorage.EnsureNoLinks(pending);
        if (File.Exists(pending)) File.Delete(pending);
    }

    /// <summary>
    /// Retains the active receipt beside the rollback copy while rollback remains possible. A
    /// release has no receipt, so its rollback slot is emptied instead of keeping an older one.
    /// </summary>
    public static void CopyReceiptForRollback(string modsRoot, string packId) =>
        CopyOrDelete(ReceiptPath(modsRoot, packId), RollbackReceiptPath(modsRoot, packId));

    /// <summary>Puts back the receipt saved by CopyReceiptForRollback after a failed replacement.</summary>
    public static void RestoreReceiptAfterFailedReplace(string modsRoot, string packId) =>
        CopyOrDelete(RollbackReceiptPath(modsRoot, packId), ReceiptPath(modsRoot, packId));

    private static void CopyOrDelete(string source, string destination)
    {
        PackStorage.EnsureNoLinks(source);
        PackStorage.EnsureNoLinks(destination);
        if (File.Exists(source)) File.Copy(source, destination, overwrite: true);
        else if (File.Exists(destination)) File.Delete(destination);
    }

    /// <summary>
    /// Recovery helper for a pack folder that was just moved back. A crash during a rollback can
    /// leave either version's receipt active, so the saved receipt is chosen only when it names
    /// exactly the recovered manifest.
    /// </summary>
    public static void MatchReceiptToRecoveredPack(string modsRoot, string packId)
    {
        var saved = RollbackReceiptPath(modsRoot, packId);
        PackStorage.EnsureNoLinks(saved);
        if (!File.Exists(saved) || new FileInfo(saved).Length > StudioDevelopmentReceipt.MaxBytes) return;
        var receipt = StudioDevelopmentReceipt.ParseStrict(File.ReadAllBytes(saved));
        var manifest = Path.Combine(Path.GetFullPath(modsRoot), PackStorage.ValidateId(packId), PackCheck.ManifestName);
        if (receipt.InstalledManifestSha256 != Sha256File(manifest)) return;
        var active = ReceiptPath(modsRoot, packId);
        PackStorage.EnsureNoLinks(active);
        File.Copy(saved, active, overwrite: true);
    }

    /// <summary>
    /// Exchanges the active receipt with the rollback copy, either of which may be absent.
    /// Rollback keeps both versions, so both receipts are kept, and a second call undoes the first.
    /// </summary>
    public static void SwapReceiptsForRollback(string modsRoot, string packId)
    {
        var active = ReceiptPath(modsRoot, packId);
        var saved = RollbackReceiptPath(modsRoot, packId);
        PackStorage.EnsureNoLinks(active);
        PackStorage.EnsureNoLinks(saved);
        var held = Path.Combine(Folder(modsRoot), PendingPrefix + Guid.NewGuid().ToString("N") + ".json");
        if (File.Exists(active)) File.Move(active, held);
        if (File.Exists(saved)) File.Move(saved, active);
        if (File.Exists(held)) File.Move(held, saved);
    }

    /// <summary>Removes only the active receipt, keeping a rollback copy for a later rollback.</summary>
    public static void DeleteActive(string modsRoot, string packId)
    {
        var path = ReceiptPath(modsRoot, packId);
        PackStorage.EnsureNoLinks(path);
        if (File.Exists(path)) File.Delete(path);
    }

    /// <summary>Removes the active and rollback receipts, e.g. for a release replacement or uninstall.</summary>
    public static void DeleteAll(string modsRoot, string packId)
    {
        foreach (var path in new[] { ReceiptPath(modsRoot, packId), RollbackReceiptPath(modsRoot, packId) })
        {
            PackStorage.EnsureNoLinks(path);
            if (File.Exists(path)) File.Delete(path);
        }
    }

    /// <summary>Deletes leftover pending files; called under the storage lock between transactions.</summary>
    public static void CleanPending(string modsRoot)
    {
        var folder = Folder(modsRoot);
        if (!Directory.Exists(folder)) return;
        PackStorage.EnsureNoLinks(folder);
        foreach (var file in Directory.GetFiles(folder, PendingPrefix + "*"))
        {
            PackStorage.EnsureNoLinks(file);
            File.Delete(file);
        }
    }

    /// <summary>Reads a receipt strictly. Returns null when absent; a malformed or oversized file is an error.</summary>
    public static StudioDevelopmentReceipt? Read(string modsRoot, string packId)
    {
        var path = ReceiptPath(modsRoot, packId);
        PackStorage.EnsureNoLinks(path);
        if (!File.Exists(path)) return null;
        if (new FileInfo(path).Length > StudioDevelopmentReceipt.MaxBytes)
            throw new InvalidDataException("The local Mod Studio development receipt exceeds its size cap: " + path);
        return StudioDevelopmentReceipt.ParseStrict(File.ReadAllBytes(path));
    }

    public static string Sha256File(string path)
    {
        PackStorage.EnsureNoLinks(path);
        using var stream = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
    }

    private static string Sha256Text(string text) =>
        Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(text))).ToLowerInvariant();

    /// <summary>The digest of the manifest's files table: path, bytes and sha256, in path order.</summary>
    public static string ComputeFilesInventorySha256(PackManifest manifest)
    {
        var files = manifest.Files ?? new Dictionary<string, PackFile>(StringComparer.Ordinal);
        var lines = files.OrderBy(entry => entry.Key, StringComparer.Ordinal)
            .Select(entry => entry.Key + "|" + entry.Value.Bytes.ToString(CultureInfo.InvariantCulture)
                + "|" + entry.Value.Sha256);
        return Sha256Text(string.Join("\n", lines));
    }

    /// <summary>Builds the receipt for a staged, verified development install.</summary>
    internal static StudioDevelopmentReceipt BuildReceipt(PackManifest manifest, string stagedRoot,
        string archiveSha256, LocalStudioDevelopmentRequest request)
    {
        var manifestSha256 = Sha256File(Path.Combine(stagedRoot, PackCheck.ManifestName));
        return new StudioDevelopmentReceipt(StudioDevelopmentReceipt.CurrentVersion, manifest.Id,
            archiveSha256.ToLowerInvariant(), manifestSha256, ComputeFilesInventorySha256(manifest),
            request.PreparationDirectory, request.RuntimeSha256.ToLowerInvariant(), request.RuntimeVersion);
    }

    /// <summary>
    /// Revalidates an installed development pack: strict receipt, matching installed digests,
    /// and a full pack check in the development context (which still applies every other rule).
    /// Returns false with a reason when the pack must be refused.
    /// </summary>
    public static bool TryAdmit(string modsRoot, string packDirectory,
        out PackManifest? manifest, out string error)
    {
        manifest = null;
        error = "";
        try
        {
            var manifestFile = Path.Combine(packDirectory, PackCheck.ManifestName);
            PackManifest candidate;
            try
            {
                candidate = PackStorage.ReadManifest(manifestFile, LocalModStudioDevelopment.Development);
            }
            catch (InvalidDataException readError)
            {
                error = readError.Message;
                return false;
            }
            // The development context never applies to a released pack.
            if (!PackCheck.IsReservedEngineVersion(candidate.MinEngineVersion))
            {
                error = "the installed manifest does not carry the reserved development version 0.0.0";
                return false;
            }
            var id = candidate.Id;
            if (!string.Equals(Path.GetFileName(Path.GetFullPath(packDirectory)), id, StringComparison.Ordinal))
            {
                error = "the installed directory and pack ID disagree";
                return false;
            }
            StudioDevelopmentReceipt? receipt;
            try { receipt = Read(modsRoot, id); }
            catch (InvalidDataException receiptError)
            {
                error = receiptError.Message;
                return false;
            }
            if (receipt is null)
            {
                error = "no local Mod Studio development receipt at " + ReceiptPath(modsRoot, id);
                return false;
            }
            if (!string.Equals(receipt.PackId, id, StringComparison.Ordinal))
            {
                error = "the receipt belongs to pack '" + receipt.PackId + "'";
                return false;
            }
            var installedManifestSha256 = Sha256File(manifestFile);
            if (!string.Equals(installedManifestSha256, receipt.InstalledManifestSha256, StringComparison.OrdinalIgnoreCase))
            {
                error = "the installed pack.json differs from the receipt";
                return false;
            }
            if (!string.Equals(ComputeFilesInventorySha256(candidate), receipt.FilesInventorySha256,
                    StringComparison.OrdinalIgnoreCase))
            {
                error = "the installed file inventory differs from the receipt";
                return false;
            }
            // Revalidates the installed bytes; a changed file is file-hash-mismatch here.
            var problems = PackCheck.CheckPack(packDirectory, LocalModStudioDevelopment.Development);
            if (problems.Count > 0)
            {
                error = problems[0].Line;
                return false;
            }
            candidate.IsLocalStudioDevelopment = true;
            manifest = candidate;
            return true;
        }
        catch (Exception caught) when (caught is InvalidDataException or IOException or UnauthorizedAccessException
            or JsonException or ArgumentException)
        {
            error = caught.Message;
            return false;
        }
    }

    /// <summary>Refuses a development pack whose receipt or bytes no longer match.</summary>
    public static void RequireAdmitted(string modsRoot, string packDirectory, string packId)
    {
        if (!TryAdmit(modsRoot, packDirectory, out _, out var error))
            throw new InvalidOperationException("The local Mod Studio development pack '" + packId +
                "' is refused: " + error + ". Re-test it in Mod Studio or install a released pack.");
    }

    /// <summary>
    /// Reads ordinary manifests cheaply and admits development packs against their current
    /// receipt and bytes. Callers may also require the runtime used by the receipt.
    /// </summary>
    public static PackManifest ReadAdmittedManifest(string modsRoot, string packDirectory,
        string? runtimeExecutable = null, bool knownDevelopment = false)
    {
        var directory = Path.GetFullPath(packDirectory);
        var id = Path.GetFileName(Path.TrimEndingDirectorySeparator(directory));
        var receiptPath = Path.Combine(Folder(modsRoot), id + ".json");
        knownDevelopment |= File.Exists(receiptPath) || Directory.Exists(receiptPath);
        var manifestFile = Path.Combine(directory, PackCheck.ManifestName);
        var reserved = false;
        try
        {
            var ordinary = PackStorage.ReadManifest(manifestFile);
            if (!knownDevelopment) return ordinary;
        }
        catch (InvalidDataException error) when (IsDevelopmentRefusal(error))
        {
            reserved = true;
        }
        catch (Exception error) when (knownDevelopment && PackEntryTicks.IsDiscoveryFailure(error))
        {
            throw DevelopmentRefusal(id, error.Message, error);
        }
        if (!reserved)
            throw DevelopmentRefusal(id, "the installed manifest no longer matches its development receipt");
        try
        {
            if (!TryAdmit(modsRoot, directory, out var admitted, out var reason))
                throw DevelopmentRefusal(id, reason);
            if (runtimeExecutable is not null)
            {
                var receipt = Read(modsRoot, admitted!.Id)
                    ?? throw DevelopmentRefusal(id, "the receipt vanished during launch admission");
                if (!string.Equals(Sha256File(runtimeExecutable), receipt.RuntimeSha256,
                        StringComparison.OrdinalIgnoreCase))
                    throw DevelopmentRefusal(id, "the installed MW3-RE runtime differs from the one that tested this pack");
            }
            return admitted!;
        }
        catch (InvalidDataException error) when (!IsDevelopmentRefusal(error))
        {
            throw DevelopmentRefusal(id, error.Message, error);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException)
        {
            throw DevelopmentRefusal(id, error.Message, error);
        }
    }

    internal static bool IsDevelopmentRefusal(InvalidDataException error) =>
        error.Message.StartsWith(PackCheck.ReservedEngineVersionCode + ":", StringComparison.Ordinal);

    private static InvalidDataException DevelopmentRefusal(string id, string reason, Exception? inner = null) =>
        new(PackCheck.ReservedEngineVersionCode + ": the local Mod Studio development pack '" + id +
            "' is refused: " + reason + ". Re-test it in Mod Studio or install a released pack.", inner);

    /// <summary>Revalidates a selected pack before changing its visuals.</summary>
    public static void RequireAdmittedIfReserved(string modsRoot, string packDirectory) =>
        ReadAdmittedManifest(modsRoot, packDirectory);

    /// <summary>Requires development receipts and the tested runtime before launch.</summary>
    public static void RequireLaunchAdmission(string packDirectory, string runtimeExecutable)
    {
        var modsRoot = Path.GetDirectoryName(Path.GetFullPath(packDirectory))!;
        try { ReadAdmittedManifest(modsRoot, packDirectory, runtimeExecutable); }
        catch (InvalidDataException error) when (IsDevelopmentRefusal(error))
        {
            throw new InvalidOperationException(error.Message, error);
        }
        catch (InvalidDataException)
        {
            // The ordinary selectors retain responsibility for malformed ordinary packs.
        }
        catch (IOException)
        {
            // An unreadable ordinary optional pack is skipped by the legacy selectors.
        }
        catch (UnauthorizedAccessException) { }
    }
}
