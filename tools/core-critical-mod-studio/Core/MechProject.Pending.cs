using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

public sealed partial class MechProject
{
    public DonorProjectState State { get; }
    public bool IsPending => State == DonorProjectState.Pending;
    public JsonObject? Fit { get; }
    public JsonObject? Loadout { get; }
    public JsonObject? NormalMaps { get; }

    public void RequireActive()
    {
        if (IsPending)
            throw new InvalidOperationException(
                "This project is waiting for a confirmed donor fit. Convert, Export and Install & Test are unavailable.");
    }

    public static MechProject CreatePending(string folder, string model, string? installRoot = null) =>
        CreatePendingInternal(folder, model, installRoot, hooks: null);

    internal static MechProject CreatePendingInternal(string folder, string model, string? installRoot,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        if (!IdentifierPattern.IsMatch(model) || model is "soil" or "icon")
            throw new ArgumentException("Model must start with a lowercase letter and contain at most 15 lowercase letters, digits or underscores.", nameof(model));
        RequireOutsideInstall(folder, installRoot);
        folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        using var prefix = ProjectFileAccess.PinExistingPrefix(folder, hooks);
        if (prefix.TargetExists && ProjectFileAccess.EnumerateDirectory(prefix.ExistingAncestor)
            .Any(entry => entry.Name != ".studio-write.lock"))
            throw new IOException("Choose an empty folder for the new project.");
        using var created = prefix.TargetExists ? null : ProjectFileAccess.CreateAndPinRelativeDirectory(
            prefix.ExistingAncestor, prefix.MissingSegments, true, false, hooks);
        var target = created ?? prefix.ExistingAncestor;
        using (var writer = ProjectFileAccess.AcquireWriterLock(target))
        {
            if (ProjectFileAccess.EnumerateDirectory(target).Any(entry => entry.Name != ".studio-write.lock"))
                throw new IOException("Choose an empty folder for the new project.");
            var studio = new JsonObject
            {
                ["version"] = 1, ["type"] = "mech", ["state"] = "pending",
                ["camera"] = new JsonObject(), ["layout"] = new JsonObject()
            };
            var fit = new JsonObject
            {
                ["version"] = 1, ["model"] = model, ["motion_donor"] = null,
                ["target_height"] = null, ["donor_import"] = null,
                ["stock_summary"] = null, ["loadout_sha256"] = null, ["accepted"] = null
            };
            var writes = new[] { ("studio.json", studio), ("fit.json", fit),
                ("loadout.json", DonorLoadout.Create()) }.Select(document =>
                    new ProjectFileAccess.DocumentWrite(document.Item1,
                        JsonFieldWriter.CreateNew(document.Item2).Bytes, null)).ToArray();
            ProjectFileAccess.WritePendingTransaction(target, writes, hooks);
        }
        return OpenDetected(target, hooks);
    }

    internal static void ValidatePendingDocuments(ProjectFileAccess.PinnedDirectory folder,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        foreach (string name in new[] { "fit.json", "loadout.json" })
        {
            using var handle = ProjectFileAccess.TryOpenRegularFileForRead(folder, name, name, hooks);
            if (handle is null) throw new InvalidDataException($"Required project file {name} is missing.");
            JsonObject model;
            try { model = JsonFieldWriter.Parse(ProjectFileAccess.ReadAllBytes(handle), name).Model; }
            catch (JsonException error) { throw new InvalidDataException($"Malformed {name}: {error.Message}", error); }
            if (name == "fit.json") ValidatePendingFit(model);
            else DonorLoadout.Validate(model);
        }
    }

    private static void ValidatePendingFit(JsonObject fit)
    {
        string[] required = ["version", "model", "motion_donor", "target_height", "donor_import",
            "stock_summary", "loadout_sha256", "accepted"];
        string[] optional = ["joint_mappings", "part_assignments", "preset", "authored_lod1"];
        if (required.Any(field => !fit.ContainsKey(field))
            || fit.Any(field => !required.Contains(field.Key) && !optional.Contains(field.Key))
            || fit["version"] is not JsonValue version || !version.TryGetValue<int>(out int value)
            || value != 1 || !IsIdentifier(fit["model"]) || fit["accepted"] is not null
            || (fit["motion_donor"] is not null && !IsIdentifier(fit["motion_donor"])))
            throw new InvalidDataException("fit.json must identify a version 1 pending model without an accepted fit.");
        if (fit["target_height"] is { } height
            && (height is not JsonValue number || !number.TryGetValue<double>(out double amount)
                || !double.IsFinite(amount) || amount <= 0 || amount > 1e12))
            throw new InvalidDataException("fit.json target_height must be a positive finite height.");
        foreach (string field in new[] { "donor_import", "stock_summary", "preset", "authored_lod1" })
        {
            if (fit[field] is null) continue;
            if (fit[field] is not JsonObject reference || reference.Count != 2
                || reference["path"] is not JsonValue path || !path.TryGetValue<string>(out var name)
                || name.Length is < 1 or > 1024 || name.Any(character => character < ' ')
                || name.Contains('\\') || name.Contains(':') || name.StartsWith('/')
                || name.Split('/').Any(segment => segment is "" or "." or "..")
                || !IsDigest(reference["sha256"]))
                throw new InvalidDataException($"fit.json {field} must be a project-relative path and digest.");
        }
        if (fit["loadout_sha256"] is not null && !IsDigest(fit["loadout_sha256"]))
            throw new InvalidDataException("fit.json has an invalid loadout digest.");
        if (fit.ContainsKey("joint_mappings"))
            DonorLoadout.ValidateMap(fit["joint_mappings"], 4096, node =>
            {
                if (!DonorLoadout.IsStableId(node)) throw new InvalidDataException("Invalid mapped joint ID.");
            });
        if (fit.ContainsKey("part_assignments"))
            DonorLoadout.ValidateMap(fit["part_assignments"], 4096, node =>
            {
                var part = DonorLoadout.ValidateRecord(node, ["joint", "faces"], []);
                if (!DonorLoadout.IsStableId(part["joint"])) throw new InvalidDataException("Invalid part joint ID.");
                DonorLoadout.ValidateIds(part["faces"], 139810);
            });
    }

    private static bool IsIdentifier(JsonNode? node) => node is JsonValue value
        && value.TryGetValue<string>(out var name) && IdentifierPattern.IsMatch(name)
        && name is not ("soil" or "icon");

    private static bool IsDigest(JsonNode? node) => node is JsonValue value
        && value.TryGetValue<string>(out var digest)
        && System.Text.RegularExpressions.Regex.IsMatch(digest, @"\A[0-9a-f]{64}\z");

    private void SavePending(ProjectFileAccess.PinnedDirectory folder,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        RequirePendingState(folder, hooks);
        ValidatePendingFit(Fit!);
        DonorLoadout.Validate(Loadout!);
        foreach (var document in documents) document.CheckUnchangedOnDisk(hooks);
        var prepared = documents.Select(document => (Document: document, Candidate: document.PrepareSave()))
            .Where(item => item.Candidate is not null).ToArray();
        // Verify unchanged documents in the same transaction without requesting write access.
        var writes = documents.Select(document =>
        {
            var candidate = prepared.FirstOrDefault(item => item.Document == document).Candidate;
            return new ProjectFileAccess.DocumentWrite(document.RelativePath,
                candidate?.Bytes ?? document.Snapshot!.Bytes, document.Snapshot, Write: candidate is not null);
        }).ToArray();
        if (prepared.Length > 0) ProjectFileAccess.WritePendingTransaction(folder, writes, hooks);
        foreach (var item in prepared) item.Document.Accept(item.Candidate!);
        pendingDirty = false;
    }

    private void RequirePendingState(ProjectFileAccess.PinnedDirectory folder,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        using var activeFile = ProjectFileAccess.TryOpenRegularFileForRead(
            folder, "project.json", "project.json", hooks);
        if (activeFile is not null)
            throw new IOException("project.json appeared on disk. Reopen the project before saving.");
        if (DonorProjectStateReader.Read(Studio) != DonorProjectState.Pending)
            throw new InvalidDataException("A pending project cannot activate itself by editing studio.json.");
    }
}
