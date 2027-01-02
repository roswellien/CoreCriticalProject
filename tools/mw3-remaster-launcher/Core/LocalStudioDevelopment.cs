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
/// installed pack. Readers do not mutate storage. Receipt writes and recovery require
/// the caller to hold the pack storage lock.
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

    /// <summary>Writes a receipt file so its bytes reach the disk before any later rename.</summary>
    private static void WriteBytesDurable(string path, byte[] bytes)
    {
        PackStorage.EnsureNoLinks(path);
        using var file = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None);
        PackStorage.TransactionBoundary("helper-file-created");
        file.Write(bytes);
        PackStorage.TransactionBoundary("helper-file-written");
        file.Flush(flushToDisk: true);
        PackStorage.TransactionBoundary("helper-file-flushed");
    }

    /// <summary>
    /// Sets a bad helper file or folder aside by renaming it (never deleting it silently),
    /// so one unreadable receipt or journal cannot break recovery for every other pack.
    /// </summary>
    internal static void SetAsideBadFile(string path)
    {
        TryCleanup(() =>
        {
            PackStorage.EnsureNoLinks(path);
            var destination = path + ".bad";
            if (File.Exists(destination) || Directory.Exists(destination))
                destination += "-" + Guid.NewGuid().ToString("N");
            if (File.Exists(path)) File.Move(path, destination);
            else if (Directory.Exists(path))
            {
                destination = Path.Combine(Path.GetDirectoryName(Path.GetFullPath(path))!,
                    ".unusable-" + Path.GetFileName(path) + "-" + Guid.NewGuid().ToString("N"));
                Directory.Move(path, destination);
            }
        });
    }

    // Cleanup is separate from admission and is always called under the storage lock.
    // A stuck helper belongs to one pack; it must not stop unrelated pack operations.
    internal static void TryCleanup(Action cleanup)
    {
        try { cleanup(); }
        catch (Exception error) when (IsHelperFailure(error))
        {
            System.Diagnostics.Trace.TraceWarning("Development helper cleanup deferred: " + error.Message);
        }
    }

    private static bool IsHelperFailure(Exception error) =>
        error is InvalidDataException or IOException or UnauthorizedAccessException or JsonException;

    /// <summary>Writes the receipt to a pending file; the transaction commits it by renaming.</summary>
    public static string WritePending(string modsRoot, StudioDevelopmentReceipt receipt)
    {
        var folder = Folder(modsRoot);
        PackStorage.EnsureNoLinks(folder);
        Directory.CreateDirectory(folder);
        var name = PendingPrefix + Guid.NewGuid().ToString("N") + ".json";
        var path = Path.Combine(folder, name);
        WriteBytesDurable(path, receipt.ToBytes());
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
        PackStorage.TransactionBoundary("receipt-committed");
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
    public static void CopyReceiptForRollback(string modsRoot, string packId)
    {
        if (IsDevelopmentDirectory(Path.Combine(modsRoot, packId)))
            CopyOrDelete(ReceiptPath(modsRoot, packId), RollbackReceiptPath(modsRoot, packId));
        else TryCleanup(() =>
        {
            var saved = RollbackReceiptPath(modsRoot, packId);
            PackStorage.EnsureNoLinks(saved);
            File.Delete(saved);
        });
        PackStorage.TransactionBoundary("receipt-rollback-copied");
    }

    /// <summary>Puts back the receipt saved by CopyReceiptForRollback after a failed replacement.</summary>
    public static void RestoreReceiptAfterFailedReplace(string modsRoot, string packId) =>
        CopyOrDelete(RollbackReceiptPath(modsRoot, packId), ReceiptPath(modsRoot, packId));

    private static void CopyOrDelete(string source, string destination)
    {
        PackStorage.EnsureNoLinks(source);
        PackStorage.EnsureNoLinks(destination);
        if (File.Exists(source))
        {
            var pending = destination + ".copy";
            WriteBytesDurable(pending, File.ReadAllBytes(source));
            PackStorage.TransactionBoundary("receipt-copy-written");
            File.Move(pending, destination, overwrite: true);
            PackStorage.TransactionBoundary("receipt-copy-renamed");
        }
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
        StudioDevelopmentReceipt? stranded;
        try { stranded = Read(modsRoot, packId); }
        catch (InvalidDataException) { stranded = null; }
        if (stranded is not null && stranded.InstalledManifestSha256 != receipt.InstalledManifestSha256
            && Directory.GetDirectories(modsRoot, ".staging-*").Any(stage => ReceiptMatches(stranded, stage)))
            WritePending(modsRoot, stranded);
        CommitPending(modsRoot, packId, WritePending(modsRoot, receipt));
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
        bool activeHeld = false;
        bool savedActivated = false;
        try
        {
            if (File.Exists(active))
            {
                File.Move(active, held);
                activeHeld = true;
                PackStorage.TransactionBoundary("receipt-active-held");
            }
            if (File.Exists(saved))
            {
                File.Move(saved, active);
                savedActivated = true;
                PackStorage.TransactionBoundary("receipt-rollback-activated");
            }
            if (activeHeld)
            {
                File.Move(held, saved);
                activeHeld = false;
                PackStorage.TransactionBoundary("receipt-held-retained");
            }
        }
        catch
        {
            // The caller cannot undo a swap that only partly completed.
            if (savedActivated && File.Exists(active)) File.Move(active, saved);
            if (activeHeld && File.Exists(held)) File.Move(held, active);
            throw;
        }
    }

    /// <summary>Removes only the active receipt, keeping a rollback copy for a later rollback.</summary>
    public static void DeleteActive(string modsRoot, string packId)
    {
        var path = ReceiptPath(modsRoot, packId);
        PackStorage.EnsureNoLinks(path);
        if (File.Exists(path))
        {
            File.Delete(path);
            PackStorage.TransactionBoundary("receipt-active-deleted");
        }
    }

    /// <summary>Removes the active and rollback receipts, e.g. for a release replacement or uninstall.</summary>
    public static void DeleteAll(string modsRoot, string packId)
    {
        foreach (var path in new[] { ReceiptPath(modsRoot, packId), RollbackReceiptPath(modsRoot, packId) })
        {
            PackStorage.EnsureNoLinks(path);
            if (File.Exists(path))
            {
                File.Delete(path);
                PackStorage.TransactionBoundary(path == ReceiptPath(modsRoot, packId)
                    ? "receipt-active-revoked" : "receipt-rollback-revoked");
            }
        }
    }

    /// <summary>Deletes leftover pending files; called under the storage lock between transactions.</summary>
    public static void CleanPending(string modsRoot)
    {
        TryCleanup(() =>
        {
            var folder = Folder(modsRoot);
            if (!Directory.Exists(folder)) return;
            PackStorage.EnsureNoLinks(folder);
            foreach (var file in Directory.GetFiles(folder, PendingPrefix + "*"))
                TryCleanup(() =>
                {
                    PackStorage.EnsureNoLinks(file);
                    File.Delete(file);
                    PackStorage.TransactionBoundary("pending-cleaned");
                });
        });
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
        PackManifest? ordinary = null;
        try
        {
            ordinary = PackStorage.ReadManifest(manifestFile);
        }
        catch (InvalidDataException error) when (IsDevelopmentRefusal(error))
        {
            reserved = true;
        }
        catch (Exception error) when (knownDevelopment && PackEntryTicks.IsDiscoveryFailure(error))
        {
            throw DevelopmentRefusal(id, error.Message, error);
        }
        catch (Exception error) when (error is InvalidDataException or JsonException)
        {
            // Native discovery can read metadata that the stricter C# schema refuses.
            // Recognizing a reserved value here can only refuse it, never authorize it.
            if (HasReservedVersionInRejectedMetadata(manifestFile))
                throw DevelopmentRefusal(id, error.Message, error);
            throw;
        }
        if (ordinary is not null)
        {
            // Admission is read-only, including callers that do not hold storage.
            // Helpers have no authority over an ordinary manifest.
            return ordinary;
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

    private static bool HasReservedVersionInRejectedMetadata(string manifestFile)
    {
        // Both native pack finders accept up to 4 MiB, including files beyond the
        // launcher's ordinary metadata cap. Bound the actual read even if a file grows.
        const int nativeManifestLimit = 4 * 1024 * 1024;
        try
        {
            PackStorage.EnsureNoLinks(manifestFile);
            using var input = new FileStream(manifestFile, FileMode.Open, FileAccess.Read, FileShare.Read);
            if (input.Length > nativeManifestLimit) return false;
            using var bytes = new MemoryStream();
            var buffer = new byte[8192];
            while (true)
            {
                var remaining = nativeManifestLimit + 1 - (int)bytes.Length;
                var count = input.Read(buffer, 0, Math.Min(buffer.Length, remaining));
                if (count == 0) break;
                if (bytes.Length + count > nativeManifestLimit) return false;
                bytes.Write(buffer, 0, count);
            }
            PackStorage.EnsureNoLinks(manifestFile);
            // Refusal does not require the strict UTF-8 policy used for pack acceptance.
            var text = Encoding.UTF8.GetString(bytes.ToArray());
            if (text.Length > 0 && text[0] == '\uFEFF') text = text[1..];
            var reader = new Utf8JsonReader(Encoding.UTF8.GetBytes(text),
                new JsonReaderOptions { MaxDepth = int.MaxValue });
            if (!reader.Read() || reader.TokenType != JsonTokenType.StartObject) return false;
            while (reader.Read())
            {
                if (reader.TokenType == JsonTokenType.PropertyName && reader.CurrentDepth == 1
                    && reader.ValueTextEquals("min_engine_version") && reader.Read()
                    && reader.TokenType == JsonTokenType.String
                    && PackCheck.IsReservedEngineVersion(reader.GetString())) return true;
            }
        }
        catch (Exception error) when (error is InvalidDataException or IOException or UnauthorizedAccessException or JsonException)
        {
            // Ordinary optional read failures keep their existing policy at the caller.
        }
        return false;
    }

    internal static bool IsDevelopmentRefusal(InvalidDataException error) =>
        error.Message.StartsWith(PackCheck.ReservedEngineVersionCode + ":", StringComparison.Ordinal);

    private static InvalidDataException DevelopmentRefusal(string id, string reason, Exception? inner = null) =>
        new(PackCheck.ReservedEngineVersionCode + ": the local Mod Studio development pack '" + id +
            "' is refused: " + reason + ". Re-test it in Mod Studio or install a released pack.", inner);

    // Only receipt-bearing transactions need a journal. Ordinary packs retain their existing path.
    internal sealed class Transaction
    {
        private const string JournalName = ".transaction.json";
        public Transaction() { }
        public int Version { get; set; } = 2;
        public string Token { get; set; } = Guid.NewGuid().ToString("N");
        public string Operation { get; set; } = "";
        public string PackId { get; set; } = "";
        public string StageName { get; set; } = "";
        public string? OldManifest { get; set; }
        public string? IncomingManifest { get; set; }
        public byte[]? ActiveReceipt { get; set; }
        public byte[]? RollbackReceipt { get; set; }
        public byte[]? IncomingReceipt { get; set; }
        public bool Committed { get; set; }
        public bool RemovingIncoming { get; set; }
        public bool RemovingStage { get; set; }

        internal static Transaction? Begin(string root, string operation, string id,
            string? stage = null, StudioDevelopmentReceipt? incoming = null)
        {
            var activeDevelopment = IsDevelopmentDirectory(Path.Combine(root, id));
            var rollbackDevelopment = IsDevelopmentDirectory(Path.Combine(root, ".rollback-" + id));
            if (incoming is null && !activeDevelopment && !rollbackDevelopment) return null;
            if (File.Exists(JournalPath(root, id)))
                throw new InvalidOperationException("This development pack transaction needs recovery.");
            var transaction = new Transaction
            {
                Operation = operation, PackId = PackStorage.ValidateId(id),
                StageName = stage is null ? "" : Path.GetFileName(stage),
                ActiveReceipt = activeDevelopment ? Snapshot(ReceiptPath(root, id)) : null,
                RollbackReceipt = rollbackDevelopment ? Snapshot(RollbackReceiptPath(root, id)) : null,
                IncomingReceipt = incoming?.ToBytes(),
                OldManifest = ManifestHash(Path.Combine(root, id)),
                IncomingManifest = operation == "rollback"
                    ? ManifestHash(Path.Combine(root, ".rollback-" + id))
                    : stage is null ? null : ManifestHash(stage)
            };
            transaction.Validate();
            transaction.Save(root, "journal-begin");
            PackStorage.TransactionBoundary("journal-begin");
            return transaction;
        }

        private static byte[]? Snapshot(string path)
        {
            try
            {
                PackStorage.EnsureNoLinks(path);
                if (!File.Exists(path)) return null;
                if (new FileInfo(path).Length > StudioDevelopmentReceipt.MaxBytes)
                    throw new InvalidDataException("The transaction receipt is too large.");
                var bytes = File.ReadAllBytes(path);
                StudioDevelopmentReceipt.ParseStrict(bytes);
                return bytes;
            }
            catch (Exception error) when (IsHelperFailure(error))
            {
                return null;
            }
        }

        private static string? ManifestHash(string directory)
        {
            var manifest = Path.Combine(directory, PackCheck.ManifestName);
            return File.Exists(manifest) ? Sha256File(manifest) : null;
        }

        private void Save(string root, string boundary)
        {
            var folder = Folder(root);
            PackStorage.EnsureNoLinks(folder);
            Directory.CreateDirectory(folder);
            var journal = JournalPath(root, PackId);
            var pending = journal + ".new";
            PackStorage.EnsureNoLinks(journal);
            PackStorage.EnsureNoLinks(pending);
            var bytes = JsonSerializer.SerializeToUtf8Bytes(this);
            PackStorage.FaultStep(boundary + "-write");
            using (var file = new FileStream(pending, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                file.Write(bytes);
                file.Flush(flushToDisk: true);
            }
            PackStorage.TransactionBoundary(boundary + "-written");
            File.Move(pending, journal, overwrite: true);
            PackStorage.TransactionBoundary(boundary + "-renamed");
        }

        internal void Commit(string root)
        {
            Committed = true;
            try { Save(root, "journal-commit"); }
            catch { Committed = false; throw; }
            PackStorage.TransactionBoundary("journal-commit");
        }

        internal static void Complete(string root, Transaction? transaction)
        {
            if (transaction is null) return;
            transaction.CleanDetached(root);
            var journal = transaction.Version == 1 ? Path.Combine(Folder(root), JournalName)
                : JournalPath(root, transaction.PackId);
            PackStorage.EnsureNoLinks(journal);
            PackStorage.FaultStep("journal-clear");
            File.Delete(journal);
            PackStorage.TransactionBoundary("journal-cleared");
            transaction.RemoveEmptyDetached(root);
        }

        internal void Abort(string root)
        {
            Committed = false;
            Save(root, "journal-abort");
            UndoWhileLocked(root);
            RestoreRetainedPrevious(root);
            RestoreReceipt(RollbackReceiptPath(root, PackId), MatchingReceipt(
                PackStorage.Resolve(root, ".rollback-" + PackId), RollbackReceipt, ActiveReceipt, IncomingReceipt));
            Complete(root, this);
        }

        private static string JournalPath(string root, string id) =>
            Path.Combine(Folder(root), ".transaction-" + PackStorage.ValidateId(id) + ".json");

        internal static void Recover(string root)
        {
            TryCleanup(() =>
            {
                var folder = Folder(root);
                if (!Directory.Exists(folder)) return;
                PackStorage.EnsureNoLinks(folder);
                foreach (var journal in Directory.GetFiles(folder, ".transaction*.json"))
                {
                    try
                    {
                        PackStorage.EnsureNoLinks(journal);
                        if (new FileInfo(journal).Length > 4 * StudioDevelopmentReceipt.MaxBytes)
                            throw new InvalidDataException("The development transaction journal is too large.");
                        using var document = JsonDocument.Parse(File.ReadAllBytes(journal));
                        PackStorage.ValidateUniqueProperties(document.RootElement);
                        var fields = new[] { "Version", "Operation", "PackId", "StageName", "OldManifest",
                            "IncomingManifest", "ActiveReceipt", "RollbackReceipt", "IncomingReceipt", "Committed",
                            "RemovingIncoming", "RemovingStage" };
                        if (document.RootElement.ValueKind != JsonValueKind.Object
                            || !document.RootElement.TryGetProperty("Version", out var versionField)
                            || versionField.ValueKind != JsonValueKind.Number
                            || !versionField.TryGetInt32(out var version))
                            throw new InvalidDataException("The development journal has no version.");
                        var expectedFields = version == 2 ? fields.Append("Token").ToArray() : fields;
                        if (document.RootElement.EnumerateObject().Count() != expectedFields.Length
                            || document.RootElement.EnumerateObject().Any(field => !expectedFields.Contains(field.Name)))
                            throw new InvalidDataException("The development journal has an invalid field set.");
                        var transaction = JsonSerializer.Deserialize<Transaction>(document.RootElement.GetRawText())
                            ?? throw new InvalidDataException("The development transaction journal is empty.");
                        // Version 1 did not have a deletion namespace. Its flags never authorize
                        // another deletion at a public path, even if the manifest is identical.
                        if (!document.RootElement.TryGetProperty("Version", out _)
                            || !document.RootElement.TryGetProperty("PackId", out _))
                            throw new InvalidDataException("The development transaction journal has no identity.");
                        transaction.Validate();
                        var expected = transaction.Version == 1 ? Path.Combine(folder, JournalName)
                            : JournalPath(root, transaction.PackId);
                        if (!string.Equals(journal, expected, StringComparison.OrdinalIgnoreCase))
                            throw new InvalidDataException("The development transaction journal has a foreign name.");
                        transaction.RecoverState(root);
                        Complete(root, transaction);
                    }
                    catch (Exception error) when (IsHelperFailure(error))
                    {
                        // Keep transient I/O failures for the next start. Only malformed data
                        // is set aside, and that rename is itself optional.
                        if (error is InvalidDataException or JsonException) SetAsideBadFile(journal);
                    }
                }
            });
        }

        // Recovery reconciles receipts with the folders that survived. An activated payload
        // wins; recovery never removes or swaps a public folder based on a saved intent.
        private void RecoverState(string root)
        {
            var target = PackStorage.Resolve(root, PackId);
            var previous = PackStorage.Resolve(root, ".rollback-" + PackId);
            var stage = StageName.Length == 0 ? null : PackStorage.Resolve(root, StageName);
            if (Version == 1)
            {
                ReconcileReceipt(target, ReceiptPath(root, PackId));
                ReconcileReceipt(previous, RollbackReceiptPath(root, PackId));
                return;
            }
            if (Operation == "rollback" && stage is not null && HasManifest(stage, OldManifest)
                && ((!Directory.Exists(target) && HasManifest(previous, IncomingManifest))
                    || HasManifest(target, IncomingManifest)))
            {
                var destination = !Directory.Exists(target) ? target : previous;
                if (!Directory.Exists(destination))
                {
                    Directory.Move(stage, destination);
                    PackStorage.TransactionBoundary("recovery-rollback-retained");
                }
            }
            if (Operation == "install" && !Directory.Exists(target) && HasManifest(previous, OldManifest))
            {
                Directory.Move(previous, target);
                PackStorage.TransactionBoundary("recovery-install-restored");
            }
            RestoreRetainedPrevious(root);
            ReconcileReceipt(target, ReceiptPath(root, PackId));
            ReconcileReceipt(previous, RollbackReceiptPath(root, PackId));
            if (Operation == "install" && stage is not null && Directory.Exists(stage)
                && HasManifest(stage, IncomingManifest))
            {
                // An unactivated extraction is transaction input, never an installed pack.
                DetachForDeletion(root, stage, "stage");
            }
        }

        private void ReconcileReceipt(string directory, string path)
        {
            TryCleanup(() =>
            {
                // Prefer an already valid receipt, including one from a later Studio install.
                PackStorage.EnsureNoLinks(path);
                var current = Snapshot(path);
                var matching = MatchingReceipt(directory, current, ActiveReceipt, RollbackReceipt, IncomingReceipt);
                if (matching is not null && (current is null || !current.SequenceEqual(matching)))
                    RestoreReceipt(path, matching);
                else if (!IsDevelopmentDirectory(directory) && File.Exists(path))
                {
                    File.Delete(path);
                    PackStorage.TransactionBoundary("recovery-receipt-cleaned");
                }
            });
        }

        private string DetachedPath(string root, string slot) =>
            PackStorage.Resolve(root, ".studio-delete-" + Token + "-" + slot);

        internal void HoldPrevious(string root, string previous)
        {
            if (!Directory.Exists(previous)) return;
            var held = DetachedPath(root, "prior");
            PackStorage.EnsureNoLinks(previous);
            PackStorage.EnsureNoLinks(held);
            Directory.Move(previous, held);
            PackStorage.TransactionBoundary("replacement-rollback-held");
        }

        private void RestoreRetainedPrevious(string root)
        {
            if (Version != 2 || Operation != "install" || Committed) return;
            var held = DetachedPath(root, "prior");
            var previous = PackStorage.Resolve(root, ".rollback-" + PackId);
            var target = PackStorage.Resolve(root, PackId);
            if (Directory.Exists(held) && !Directory.Exists(previous)
                && HasManifest(target, OldManifest))
            {
                Directory.Move(held, previous);
                PackStorage.TransactionBoundary("recovery-prior-rollback-restored");
            }
        }

        internal void DetachForDeletion(string root, string publicPath, string slot)
        {
            var owned = DetachedPath(root, slot);
            PackStorage.EnsureNoLinks(publicPath);
            PackStorage.EnsureNoLinks(owned);
            if (Directory.Exists(publicPath))
            {
                Directory.Move(publicPath, owned);
                PackStorage.TransactionBoundary("deletion-detached-" + slot);
            }
            DeleteContents(owned);
        }

        private static void DeleteContents(string directory)
        {
            if (!Directory.Exists(directory)) return;
            PackStorage.EnsureNoLinks(directory);
            foreach (var entry in Directory.GetFileSystemEntries(directory))
            {
                PackStorage.EnsureNoLinks(entry);
                if (Directory.Exists(entry))
                {
                    DeleteContents(entry);
                    Directory.Delete(entry);
                }
                else File.Delete(entry);
                PackStorage.TransactionBoundary("deletion-entry-removed");
            }
            // Keep the empty root until the journal is gone: it records the atomic detach,
            // even when deletion was cut off after the last file or subdirectory.
        }

        private void CleanDetached(string root)
        {
            if (Version != 2) return;
            var retained = DetachedPath(root, "prior");
            var discarded = DetachedPath(root, "discarded");
            if (Directory.Exists(retained) && !Directory.Exists(discarded))
            {
                PackStorage.EnsureNoLinks(retained);
                PackStorage.EnsureNoLinks(discarded);
                Directory.Move(retained, discarded);
                PackStorage.TransactionBoundary("deletion-prior-discarded");
            }
            foreach (var slot in new[] { "incoming", "active", "rollback", "stage", "discarded" })
                DeleteContents(DetachedPath(root, slot));
        }

        private void RemoveEmptyDetached(string root)
        {
            if (Version != 2) return;
            foreach (var slot in new[] { "incoming", "active", "rollback", "stage", "discarded" })
            {
                var path = DetachedPath(root, slot);
                if (!Directory.Exists(path)) continue;
                PackStorage.EnsureNoLinks(path);
                Directory.Delete(path);
                PackStorage.TransactionBoundary("deletion-root-removed");
            }
        }

        private void Validate()
        {
            if (PackId is null || Operation is null || StageName is null)
                throw new InvalidDataException("The development transaction journal has a missing identity.");
            PackStorage.ValidateId(PackId);
            if (Version is not (1 or 2) || Version == 2 && (Token is null
                || !Regex.IsMatch(Token, @"\A[0-9a-f]{32}\z")) || Operation is not ("install" or "rollback" or "uninstall")
                || (Operation == "uninstall" ? StageName != ""
                    : !Regex.IsMatch(StageName, @"\A\.staging-[0-9a-f]{32}\z")))
                throw new InvalidDataException("The development transaction journal has an invalid operation or path.");
            foreach (var hash in new[] { OldManifest, IncomingManifest })
                if (hash is not null && !Regex.IsMatch(hash, @"\A[0-9a-f]{64}\z"))
                    throw new InvalidDataException("The development transaction journal has an invalid digest.");
            if (Operation != "uninstall" && IncomingManifest is null || Operation == "rollback" && OldManifest is null)
                throw new InvalidDataException("The development transaction journal is missing its payload identities.");
            foreach (var bytes in new[] { ActiveReceipt, RollbackReceipt, IncomingReceipt })
                if (bytes is not null && StudioDevelopmentReceipt.ParseStrict(bytes).PackId != PackId)
                    throw new InvalidDataException("The development transaction journal has a foreign receipt.");
        }

        private static bool HasManifest(string directory, string? expected) =>
            expected is not null && Directory.Exists(directory) && ManifestHash(directory) == expected;

        private void RemoveIncoming(string root, string target)
        {
            if (!HasManifest(target, IncomingManifest))
                throw new InvalidDataException("The interrupted install contains an unknown payload.");
            DetachForDeletion(root, target, "incoming");
        }

        private static void RestoreReceipt(string path, byte[]? bytes)
        {
            PackStorage.EnsureNoLinks(path);
            if (bytes is null)
            {
                File.Delete(path);
                PackStorage.TransactionBoundary("recovery-receipt-deleted");
                return;
            }
            var pending = path + ".restore";
            PackStorage.EnsureNoLinks(pending);
            WriteBytesDurable(pending, bytes!);
            PackStorage.TransactionBoundary("recovery-receipt-written");
            File.Move(pending, path, overwrite: true);
            PackStorage.TransactionBoundary("recovery-receipt-renamed");
        }

        private static byte[]? MatchingReceipt(string directory, params byte[]?[] candidates)
        {
            foreach (var bytes in candidates)
                if (bytes is not null && ReceiptMatches(StudioDevelopmentReceipt.ParseStrict(bytes), directory))
                    return bytes;
            return null;
        }

        // Only Abort on the current in-memory operation calls this, while still holding
        // storage. A journal read from disk never reaches these undo moves.
        private void UndoWhileLocked(string root)
        {
            var target = PackStorage.Resolve(root, PackId);
            var previous = PackStorage.Resolve(root, ".rollback-" + PackId);
            var stage = StageName.Length == 0 ? "" : PackStorage.Resolve(root, StageName);
            PackStorage.EnsureNoLinks(target);
            PackStorage.EnsureNoLinks(previous);
            if (stage.Length != 0) PackStorage.EnsureNoLinks(stage);
            if (Operation == "uninstall")
            {
                RecoverState(root);
                return;
            }
            if (Operation == "rollback")
            {
                if (!HasManifest(target, OldManifest))
                {
                    if (!HasManifest(stage, OldManifest))
                        throw new InvalidDataException("The previous working rollback payload is missing.");
                    if (Directory.Exists(target))
                    {
                        if (!HasManifest(target, IncomingManifest) || Directory.Exists(previous))
                            throw new InvalidDataException("The interrupted rollback payload is inconsistent.");
                        Directory.Move(target, previous);
                    }
                    Directory.Move(stage, target);
                }
                RestoreReceipt(ReceiptPath(root, PackId), ActiveReceipt);
                RestoreReceipt(RollbackReceiptPath(root, PackId), RollbackReceipt);
                return;
            }
            if (OldManifest is null)
            {
                if (Directory.Exists(target))
                {
                    RemoveIncoming(root, target);
                }
                RestoreReceipt(ReceiptPath(root, PackId), null);
                RestoreReceipt(RollbackReceiptPath(root, PackId), null);
            }
            else
            {
                if (!HasManifest(target, OldManifest))
                {
                    if (!HasManifest(previous, OldManifest))
                        throw new InvalidDataException("The previous working install payload is missing.");
                    if (Directory.Exists(target))
                    {
                        RemoveIncoming(root, target);
                    }
                    Directory.Move(previous, target);
                }
                RestoreReceipt(ReceiptPath(root, PackId), ActiveReceipt);
                RestoreReceipt(RollbackReceiptPath(root, PackId),
                    MatchingReceipt(previous, RollbackReceipt, IncomingReceipt));
            }
            if (Directory.Exists(stage))
            {
                if (!HasManifest(stage, IncomingManifest))
                    throw new InvalidDataException("The interrupted staging payload is inconsistent.");
                DetachForDeletion(root, stage, "stage");
            }
        }
    }

    private static bool ReceiptMatches(StudioDevelopmentReceipt receipt, string directory)
    {
        if (!Directory.Exists(directory)) return false;
        if (!IsDevelopmentDirectory(directory)) return false;
        var manifestPath = Path.Combine(directory, PackCheck.ManifestName);
        if (Sha256File(manifestPath) != receipt.InstalledManifestSha256) return false;
        var manifest = PackStorage.ReadManifest(manifestPath, LocalModStudioDevelopment.Development);
        return manifest.Id == receipt.PackId
            && ComputeFilesInventorySha256(manifest) == receipt.FilesInventorySha256
            && PackCheck.CheckPack(directory, LocalModStudioDevelopment.Development).Count == 0;
    }

    internal static bool IsDevelopmentDirectory(string directory)
    {
        var manifest = Path.Combine(directory, PackCheck.ManifestName);
        if (!File.Exists(manifest)) return false;
        try
        {
            var pack = PackStorage.ReadManifest(manifest, LocalModStudioDevelopment.Development);
            return PackCheck.IsReservedEngineVersion(pack.MinEngineVersion);
        }
        catch (Exception error) when (IsHelperFailure(error)) { return false; }
    }

    /// <summary>Optional stale helper cleanup. Caller holds storage; readers never call this.</summary>
    internal static void RecoverPendingAndOrphans(string root)
    {
        TryCleanup(() =>
        {
            var folder = Folder(root);
            if (!Directory.Exists(folder)) return;
            PackStorage.EnsureNoLinks(folder);
            foreach (var file in Directory.GetFiles(folder, "*.json"))
            {
                var name = Path.GetFileName(file);
                if (name.StartsWith(".transaction", StringComparison.Ordinal)
                    || name.StartsWith(PendingPrefix, StringComparison.Ordinal)) continue;
                TryCleanup(() =>
                {
                    var rollback = name.StartsWith(RollbackPrefix, StringComparison.Ordinal);
                    string id;
                    try { id = PackStorage.ValidateId(rollback ? name[RollbackPrefix.Length..^5] : name[..^5]); }
                    catch (InvalidDataException) { SetAsideBadFile(file); return; }
                    var directory = PackStorage.Resolve(root, rollback ? ".rollback-" + id : id);
                    PackStorage.EnsureNoLinks(file);
                    if (!Directory.Exists(directory) || !IsDevelopmentDirectory(directory))
                    {
                        File.Delete(file);
                        PackStorage.TransactionBoundary("orphan-receipt-cleaned");
                    }
                    else SnapshotHelper(file);
                });
            }
        });
        CleanPending(root);
        TryCleanup(() =>
        {
            foreach (var directory in Directory.GetDirectories(root, ".studio-delete-*"))
                TryCleanup(() =>
                {
                    PackStorage.EnsureNoLinks(directory);
                    if (Directory.GetFileSystemEntries(directory).Length != 0) return;
                    var token = Path.GetFileName(directory)[".studio-delete-".Length..].Split('-')[0];
                    if (Directory.GetFiles(Folder(root), ".transaction*.json").Any(journal =>
                        File.ReadAllText(journal).Contains(token, StringComparison.Ordinal))) return;
                    Directory.Delete(directory);
                    PackStorage.TransactionBoundary("deletion-empty-root-cleaned");
                });
        });
    }

    private static void SnapshotHelper(string file)
    {
        try
        {
            if (new FileInfo(file).Length > StudioDevelopmentReceipt.MaxBytes)
                throw new InvalidDataException("The development receipt is too large.");
            StudioDevelopmentReceipt.ParseStrict(File.ReadAllBytes(file));
        }
        catch (InvalidDataException) { SetAsideBadFile(file); }
    }
}
