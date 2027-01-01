using System.Globalization;
using System.IO;
using System.Numerics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;

namespace CoreCriticalModStudio.Core;

public sealed record DonorImportOptions(
    string SourcePath,
    double[]? PlainColor = null,
    string? UvGeneration = null,
    Mw5DonorSelection? Mw5Selection = null);

public sealed record DonorPreviewPart(
    string Name,
    int Triangles,
    string Materials,
    IReadOnlyList<MeshGeometry3D> Geometry);

public sealed record DonorImportSummary(
    string RunId,
    string RunRelativePath,
    string ImportFilePath,
    string ImportSha256,
    string ExteriorPath,
    string? SkeletonPath,
    string SourceFormat,
    double Units,
    string BasisDescription,
    int TriangleCount,
    int ObjectCount,
    int IslandCount,
    int JointCount,
    int SocketCount,
    IReadOnlyList<string> Materials,
    bool HasRig,
    bool HasUvs,
    string? UvGeneration,
    double[]? PlainColor,
    string? SettingsSha256,
    string RoutingHint,
    IReadOnlyList<string> Omissions,
    string? CockpitPath = null)
{
    public string FormatReport()
    {
        var lines = new List<string>
        {
            $"Donor import run: {RunId} ({SourceFormat})",
            $"Units: {Units.ToString("G6", CultureInfo.InvariantCulture)} · Basis: {BasisDescription}",
            $"Geometry: {TriangleCount:N0} triangles · {ObjectCount} mesh object(s) · {IslandCount} island(s)",
            $"Materials ({Materials.Count}): {(Materials.Count == 0 ? "none" : string.Join(", ", Materials))}",
            $"Rig / Joints: {(HasRig ? $"{JointCount} joint(s)" : "none (skeletonless)")} · Sockets: {SocketCount}",
            $"UVs: {(HasUvs ? (UvGeneration is null ? "present" : $"present; missing UV fallback: {UvGeneration}") : "missing")}",
        };
        if (CockpitPath is not null)
        {
            lines.Add("Cockpit: present");
        }
        else if (SourceFormat.StartsWith("mw5", StringComparison.OrdinalIgnoreCase))
        {
            lines.Add("Cockpit: omitted");
        }
        if (PlainColor is { Length: 3 })
        {
            lines.Add(string.Format(
                CultureInfo.InvariantCulture,
                "Plain colour fallback: RGB({0:0.##}, {1:0.##}, {2:0.##})",
                PlainColor[0], PlainColor[1], PlainColor[2]));
        }
        lines.Add($"Next step: {RoutingHint}");
        if (Omissions.Count > 0)
        {
            lines.Add("Omissions:");
            foreach (var omission in Omissions) lines.Add("  - " + omission);
        }
        else
        {
            lines.Add("Omissions: none.");
        }
        return string.Join("\n", lines);
    }
}

public sealed record DonorImportLoaded(
    DonorImportSummary Summary,
    IReadOnlyList<DonorPreviewPart> PreviewParts);

/// <summary>
/// Orchestrates ordinary-file and MW5 donor imports into immutable `donor/import-###` runs,
/// saves the run reference into pending `fit.json` (invalidating downstream fit), and
/// loads immutable imported previews and reports on reopen without activating conversion.
/// </summary>
public static class DonorImportFlow
{
    public const long MaxGlbBytes = 512L * 1024 * 1024;
    public const long MaxMetadataBytes = 32L * 1024 * 1024;
    public const string SetBlenderMessage =
        "This donor import requires Blender 5.2.2. Select it in File > Set Blender… before importing.";

    private static readonly Regex RunFolderPattern =
        new(@"\Aimport-(\d{3,})\z", RegexOptions.Compiled | RegexOptions.IgnoreCase);

    public static bool RequiresBlender(string sourcePath, string? uvGeneration)
    {
        var ext = Path.GetExtension(sourcePath);
        if (ext.Equals(".blend", StringComparison.OrdinalIgnoreCase)
            || ext.Equals(".fbx", StringComparison.OrdinalIgnoreCase))
            return true;
        return string.Equals(uvGeneration, "blender_smart_project", StringComparison.Ordinal);
    }

    public static string AllocateNextRunDirectory(string projectFolder)
    {
        var fullProject = Path.GetFullPath(projectFolder);
        ExportSource.RequireUnlinkedPath(fullProject);
        var donorRoot = Path.Combine(fullProject, "donor");
        ExportSource.RequireUnlinkedPath(donorRoot, allowMissing: true);
        int nextNumber = 1;
        if (Directory.Exists(donorRoot))
        {
            foreach (var entry in Directory.GetDirectories(donorRoot))
            {
                var name = Path.GetFileName(entry);
                var match = RunFolderPattern.Match(name);
                if (match.Success && int.TryParse(match.Groups[1].Value, NumberStyles.None,
                    CultureInfo.InvariantCulture, out int current) && current >= nextNumber)
                {
                    nextNumber = current + 1;
                }
            }
        }
        while (true)
        {
            var candidate = Path.Combine(donorRoot, $"import-{nextNumber:000}");
            if (!Path.Exists(candidate)) return candidate;
            nextNumber++;
        }
    }

    public static async Task<DonorImportLoaded> ImportAsync(
        MechProject project,
        BridgeClient bridge,
        ModStudioSettings settings,
        DonorImportOptions options,
        CancellationToken cancellation = default)
    {
        ArgumentNullException.ThrowIfNull(project);
        ArgumentNullException.ThrowIfNull(bridge);
        ArgumentNullException.ThrowIfNull(settings);
        ArgumentNullException.ThrowIfNull(options);

        DonorImportFeature.RequireEnabled();
        if (!project.IsPending || project.Fit is null)
            throw new InvalidOperationException("Donor file import requires a pending mech project.");

        var mw5Selection = options.Mw5Selection;
        bool needsBlender = false;
        if (mw5Selection is null)
        {
            if (string.IsNullOrWhiteSpace(options.SourcePath))
                throw new ArgumentException("Choose a local model file to import.", nameof(options));

            needsBlender = RequiresBlender(options.SourcePath, options.UvGeneration);
            if (needsBlender && (string.IsNullOrWhiteSpace(settings.Blender) || !File.Exists(settings.Blender)))
                throw new InvalidOperationException(SetBlenderMessage);
        }
        else
        {
            if (string.IsNullOrWhiteSpace(mw5Selection.InstallRoot)
                || !Path.IsPathFullyQualified(mw5Selection.InstallRoot))
                throw new ArgumentException("Choose a valid MechWarrior 5 install folder.", nameof(options));
            if (string.IsNullOrWhiteSpace(mw5Selection.VariantId)
                || string.IsNullOrWhiteSpace(mw5Selection.BuildId))
                throw new ArgumentException("Choose a valid MechWarrior 5 variant to import.", nameof(options));
        }

        string requestScratch;
        if (mw5Selection is not null)
        {
            var fullProject = Path.GetFullPath(project.Folder);
            ExportSource.RequireUnlinkedPath(fullProject);
            var install = DonorInstallDiscovery.Validate(mw5Selection.InstallRoot);
            var installRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(install.Root));
            var projectRoot = Path.TrimEndingDirectorySeparator(fullProject);
            if (projectRoot.Equals(installRoot, StringComparison.OrdinalIgnoreCase)
                || projectRoot.StartsWith(installRoot + Path.DirectorySeparatorChar,
                    StringComparison.OrdinalIgnoreCase)
                || installRoot.StartsWith(projectRoot + Path.DirectorySeparatorChar,
                    StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("The project must be outside the read-only MW5 install.");
            requestScratch = Path.GetFullPath(
                Path.Combine(fullProject, ".di-" + Guid.NewGuid().ToString("N")[..12]));
            EnsureInsideDirectory(requestScratch, fullProject, "mw5 scratch");
            ExportSource.RequireUnlinkedPath(requestScratch, allowMissing: true);
        }
        else
        {
            requestScratch = Path.Combine(Path.GetTempPath(), "DonorImportReq-" + Guid.NewGuid().ToString("N"));
        }

        Directory.CreateDirectory(requestScratch);
        try
        {
            string sourceKind;
            string bridgeInput;
            if (mw5Selection is not null)
            {
                var extractDir = Path.GetFullPath(Path.Combine(requestScratch, "extract"));
                EnsureInsideDirectory(extractDir, requestScratch, "mw5 extract");
                ExportSource.RequireUnlinkedPath(extractDir, allowMissing: true);

                var neutralInventory = await Task.Run(
                    () => Mw5DonorExtractor.Extract(mw5Selection, extractDir, cancellation),
                    cancellation);
                cancellation.ThrowIfCancellationRequested();

                if (string.IsNullOrWhiteSpace(neutralInventory) || !Path.IsPathFullyQualified(neutralInventory))
                    throw new InvalidDataException("MW5 donor extractor returned an invalid neutral inventory path.");
                var fullNeutral = Path.GetFullPath(neutralInventory);
                EnsureInsideDirectory(fullNeutral, extractDir, "neutral inventory");
                ExportSource.RequireUnlinkedPath(fullNeutral);
                if (!File.Exists(fullNeutral))
                    throw new FileNotFoundException("Extracted MW5 neutral inventory was not found.", fullNeutral);

                sourceKind = "mw5";
                bridgeInput = fullNeutral;
            }
            else
            {
                sourceKind = "file";
                bridgeInput = Path.GetFullPath(options.SourcePath);
            }

            var runDirectory = AllocateNextRunDirectory(project.Folder);
            var requestPath = Path.Combine(requestScratch, "donor-import-request.json");
            var requestPayload = new JsonObject
            {
                ["version"] = 1,
                ["source_kind"] = sourceKind,
                ["input"] = bridgeInput,
                ["output"] = Path.GetFullPath(runDirectory)
            };
            File.WriteAllText(requestPath, requestPayload.ToJsonString(), new UTF8Encoding(false));

            string? plainColorArg = options.PlainColor is { Length: 3 } color
                ? string.Format(CultureInfo.InvariantCulture, "{0:R},{1:R},{2:R}", color[0], color[1], color[2])
                : null;
            string? blenderArg = needsBlender ? settings.Blender : null;

            var response = await bridge.ImportDonorAsync(
                requestPath, blenderArg, cancellation, plainColorArg, options.UvGeneration);
            cancellation.ThrowIfCancellationRequested();

            var returnedImport = RequireResponseFileInsideRun(response, "import", runDirectory);
            _ = RequireResponseFileInsideRun(response, "exterior", runDirectory);

            // Validate candidate metadata, exterior/cockpit/skeleton digests+lengths, and preview
            // off the UI thread BEFORE mutating in-memory Fit or saving fit.json on the caller thread.
            var (importSha256, relativeImportPath, loaded) = await Task.Run(() =>
            {
                var importBytes = ReadBoundedFile(returnedImport, MaxMetadataBytes, "donor-import.json");
                var sha = ComputeSha256Hex(importBytes);
                var relPath = MechProject.SourcePathForProject(project.Folder, returnedImport);
                var candidate = LoadFromReference(project.Folder, relPath, sha);
                return (sha, relPath, candidate);
            }, cancellation);
            cancellation.ThrowIfCancellationRequested();

            // Snapshot prior Fit fields so any save/transaction/external-edit failure
            // restores the exact previous in-memory selection.
            bool hadDonorImport = project.Fit.ContainsKey("donor_import");
            var prevDonorImport = project.Fit["donor_import"]?.DeepClone();
            bool hadAccepted = project.Fit.ContainsKey("accepted");
            var prevAccepted = project.Fit["accepted"]?.DeepClone();
            bool hadJointMappings = project.Fit.ContainsKey("joint_mappings");
            var prevJointMappings = project.Fit["joint_mappings"]?.DeepClone();
            bool hadPartAssignments = project.Fit.ContainsKey("part_assignments");
            var prevPartAssignments = project.Fit["part_assignments"]?.DeepClone();
            bool hadPreset = project.Fit.ContainsKey("preset");
            var prevPreset = project.Fit["preset"]?.DeepClone();
            bool hadAuthoredLod1 = project.Fit.ContainsKey("authored_lod1");
            var prevAuthoredLod1 = project.Fit["authored_lod1"]?.DeepClone();

            try
            {
                // Record the new immutable run reference and invalidate any downstream fit state
                // without modifying any previous immutable donor/import-### directory.
                project.Fit["donor_import"] = new JsonObject
                {
                    ["path"] = relativeImportPath,
                    ["sha256"] = importSha256
                };
                project.Fit["accepted"] = null;
                project.Fit.Remove("joint_mappings");
                project.Fit.Remove("part_assignments");
                project.Fit.Remove("preset");
                project.Fit.Remove("authored_lod1");
                project.Save();
            }
            catch
            {
                RestoreField(project.Fit, "donor_import", hadDonorImport, prevDonorImport);
                RestoreField(project.Fit, "accepted", hadAccepted, prevAccepted);
                RestoreField(project.Fit, "joint_mappings", hadJointMappings, prevJointMappings);
                RestoreField(project.Fit, "part_assignments", hadPartAssignments, prevPartAssignments);
                RestoreField(project.Fit, "preset", hadPreset, prevPreset);
                RestoreField(project.Fit, "authored_lod1", hadAuthoredLod1, prevAuthoredLod1);
                throw;
            }

            return loaded;
        }
        finally
        {
            await RemoveOwnedRequestAsync(requestScratch);
        }
    }

    internal static async Task RemoveOwnedRequestAsync(string requestScratch)
    {
        // Killing a child process can return before Windows releases its last file
        // handle. Retry only this request's owned tree, never enumerate other runs.
        for (int attempt = 0; attempt < 10; attempt++)
        {
            try
            {
                if (!Directory.Exists(requestScratch)) return;
                ExportSource.RequireUnlinkedPath(requestScratch);
                Directory.Delete(requestScratch, recursive: true);
                return;
            }
            catch (IOException) when (attempt < 9) { }
            catch (UnauthorizedAccessException) when (attempt < 9) { }
            await Task.Delay(50);
        }
    }

    private static void RestoreField(JsonObject target, string key, bool existed, JsonNode? value)
    {
        if (existed) target[key] = value;
        else target.Remove(key);
    }

    public static DonorImportLoaded? LoadExisting(MechProject project)
    {
        ArgumentNullException.ThrowIfNull(project);
        DonorImportFeature.RequireEnabled();
        if (project.Fit is null || project.Fit["donor_import"] is not JsonObject reference)
            return null;

        var relativePath = ReadRequiredString(reference, "path", "fit.json donor_import");
        var expectedSha = ReadRequiredString(reference, "sha256", "fit.json donor_import");
        if (string.IsNullOrWhiteSpace(relativePath) || string.IsNullOrWhiteSpace(expectedSha))
            throw new InvalidDataException("fit.json donor_import reference is incomplete.");

        return LoadFromReference(project.Folder, relativePath, expectedSha);
    }

    private static JsonObject ParseStrictJsonObject(byte[] bytes, string label)
    {
        try
        {
            return JsonFieldWriter.Parse(bytes, label).Model;
        }
        catch (JsonException error)
        {
            throw new InvalidDataException($"{label} contains malformed JSON: {error.Message}", error);
        }
    }

    private static int ReadRequiredInt(JsonObject obj, string property, string label)
    {
        if (obj[property] is JsonValue val && val.TryGetValue<int>(out var result))
            return result;
        throw new InvalidDataException($"{label} field '{property}' must be an integer.");
    }

    private static string ReadRequiredString(JsonObject obj, string property, string label)
    {
        if (obj[property] is JsonValue val && val.TryGetValue<string>(out var result))
            return result;
        throw new InvalidDataException($"{label} field '{property}' must be a string.");
    }

    private static double ReadRequiredDouble(JsonObject obj, string property, string label)
    {
        if (obj[property] is JsonValue val && val.TryGetValue<double>(out var result))
            return result;
        throw new InvalidDataException($"{label} field '{property}' must be a number.");
    }

    private static DonorImportLoaded LoadFromReference(
        string projectFolder, string relativePath, string expectedSha)
    {
        var fullProject = Path.GetFullPath(projectFolder);
        ExportSource.RequireUnlinkedPath(fullProject);
        var importFilePath = Path.GetFullPath(Path.Combine(fullProject, relativePath.Replace('/', Path.DirectorySeparatorChar)));
        EnsureInsideDirectory(importFilePath, fullProject, "donor_import");
        ExportSource.RequireUnlinkedPath(importFilePath);
        if (!File.Exists(importFilePath))
            throw new FileNotFoundException("Saved donor import metadata is missing.", importFilePath);

        var importBytes = ReadBoundedFile(importFilePath, MaxMetadataBytes, "donor-import.json");
        var actualSha = ComputeSha256Hex(importBytes);
        if (!actualSha.Equals(expectedSha, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("Saved donor-import.json digest does not match fit.json.");

        var importDoc = ParseStrictJsonObject(importBytes, "donor-import.json");
        if (ReadRequiredInt(importDoc, "version", "donor-import.json") != 1)
            throw new InvalidDataException("Unsupported donor import version.");
        var runDir = Path.GetDirectoryName(importFilePath)!;
        var runId = importDoc.ContainsKey("run")
            ? ReadRequiredString(importDoc, "run", "donor-import.json")
            : Path.GetFileName(runDir);

        var exteriorNode = importDoc["exterior"] as JsonObject
            ?? throw new InvalidDataException("donor-import.json is missing exterior metadata.");
        var (exteriorPath, exteriorSha, exteriorLen) = ReadFileDescriptor(
            exteriorNode, runDir, MaxGlbBytes, "exterior");
        VerifyStoredFile(exteriorPath, exteriorSha, exteriorLen, "exterior.glb");

        string? cockpitPath = null;
        var rawCockpit = importDoc["cockpit"];
        if (rawCockpit is not null)
        {
            var cockpitNode = rawCockpit as JsonObject
                ?? throw new InvalidDataException("donor-import.json cockpit entry must be an object or null.");
            var (ckptPath, ckptSha, ckptLen) = ReadFileDescriptor(
                cockpitNode, runDir, MaxGlbBytes, "cockpit");
            VerifyStoredFile(ckptPath, ckptSha, ckptLen, "cockpit.glb");
            cockpitPath = ckptPath;
        }

        string? skeletonPath = null;
        int jointCount = 0;
        var rawSkeleton = importDoc["skeleton"];
        if (rawSkeleton is not null)
        {
            var skeletonNode = rawSkeleton as JsonObject
                ?? throw new InvalidDataException("donor-import.json skeleton entry must be an object or null.");
            var (skelPath, skelSha, skelLen) = ReadFileDescriptor(
                skeletonNode, runDir, MaxMetadataBytes, "skeleton");
            skeletonPath = skelPath;
            var skelBytes = ReadVerifiedBoundedFile(
                skelPath, skelSha, skelLen, MaxMetadataBytes, "skeleton.json");
            var skelDoc = ParseStrictJsonObject(skelBytes, "skeleton.json");
            if (skelDoc["joints"] is not JsonObject jointsObj)
                throw new InvalidDataException("skeleton.json is missing its joints object.");
            if (ReadRequiredInt(skelDoc, "version", "skeleton.json") != 1 || jointsObj.Count > 4096)
                throw new InvalidDataException("Unsupported or oversized donor skeleton.");
            jointCount = jointsObj.Count;
        }

        var basisObj = importDoc["basis"] as JsonObject
            ?? throw new InvalidDataException("donor-import.json is missing basis metadata.");
        double units = ReadRequiredDouble(basisObj, "units", "donor-import.json basis");
        string forward = ReadRequiredString(basisObj, "forward", "donor-import.json basis");
        string up = ReadRequiredString(basisObj, "up", "donor-import.json basis");
        bool unverifiedMw5Forward = forward == "unverified" && up == "+Y"
            && importDoc["identity"] is JsonObject basisIdentity && IsMw5Identity(importDoc, basisIdentity)
            && importDoc["omissions"]?["forward_axis_unverified"] is JsonObject;
        if (!double.IsFinite(units) || units <= 0 || units > 1e12
            || !((forward == "+X" && up is "+Z" or "+Y")
                || (forward == "-Z" && up == "+Y") || unverifiedMw5Forward))
            throw new InvalidDataException("Invalid donor basis or units.");
        bool sourceIsZUp = up == "+Z";

        var previewDescriptor = importDoc["preview"] as JsonObject
            ?? throw new InvalidDataException("This donor run has no normalized preview. Reimport the source file.");
        var (previewPath, previewSha, previewLength) = ReadFileDescriptor(
            previewDescriptor, runDir, 64L * 1024 * 1024, "preview");
        var previewBytes = ReadVerifiedBoundedFile(
            previewPath, previewSha, previewLength, 64L * 1024 * 1024, "preview.json");
        var glbPreview = ReadPreview(previewBytes, sourceIsZUp);

        var omissions = new List<string>();
        bool hasNoUvsOmission = false;
        if (importDoc["omissions"] is JsonNode omissionsNode)
        {
            if (omissionsNode is not JsonObject omissionsObj)
                throw new InvalidDataException("donor-import.json omissions must be an object.");
            hasNoUvsOmission = omissionsObj.ContainsKey("no_uvs");
            foreach (var entry in omissionsObj)
            {
                if (entry.Value is not JsonObject omissionEntry)
                    throw new InvalidDataException($"donor-import.json omission '{entry.Key}' must be an object.");
                var reason = ReadRequiredString(omissionEntry, "reason", $"donor-import.json omissions.{entry.Key}");
                omissions.Add($"{entry.Key}: {reason}");
            }
        }

        double[]? plainColor = null;
        string? uvGen = null;
        string? settingsSha = null;
        if (importDoc["import_settings"] is JsonNode settingsNode)
        {
            if (settingsNode is not JsonObject settingsObj)
                throw new InvalidDataException("donor-import.json import_settings must be an object.");
            if (settingsObj["plain_color"] is JsonNode colorNode)
            {
                if (colorNode is not JsonArray { Count: 3 } colorArr)
                    throw new InvalidDataException("donor-import.json plain_color must be a 3-element array or null.");
                var channels = new double[3];
                for (int i = 0; i < 3; i++)
                {
                    if (colorArr[i] is not JsonValue cVal || !cVal.TryGetValue<double>(out var channel)
                        || !double.IsFinite(channel) || channel < 0 || channel > 1)
                        throw new InvalidDataException("donor-import.json plain_color values must be finite numbers in [0, 1].");
                    channels[i] = channel;
                }
                plainColor = channels;
            }
            if (settingsObj["uv_generation"] is JsonNode uvNode)
            {
                if (uvNode is not JsonValue uvVal || !uvVal.TryGetValue<string>(out var uvText))
                    throw new InvalidDataException("donor-import.json uv_generation must be a string or null.");
                uvGen = uvText;
            }
            if (settingsObj["settings_sha256"] is JsonNode shaNode)
            {
                if (shaNode is not JsonValue shaVal || !shaVal.TryGetValue<string>(out var shaText))
                    throw new InvalidDataException("donor-import.json settings_sha256 must be a string.");
                settingsSha = shaText;
            }
        }

        string sourceFormat = "file";
        if (importDoc["identity"] is JsonNode identityNode)
        {
            if (identityNode is not JsonObject identityObj)
                throw new InvalidDataException("donor-import.json identity must be an object.");
            var build = ReadRequiredString(identityObj, "build", "donor-import.json identity");
            sourceFormat = IsMw5Identity(importDoc, identityObj)
                && !build.StartsWith("mw5", StringComparison.OrdinalIgnoreCase)
                ? $"mw5 ({build})"
                : build;
        }
        int socketCount = 0;
        if (importDoc["sockets"] is JsonNode socketsNode)
        {
            if (socketsNode is not JsonObject socketsObj || socketsObj.Count > 1024)
                throw new InvalidDataException("donor-import.json sockets must be an object of at most 1024 entries.");
            socketCount = socketsObj.Count;
        }
        bool hasRig = jointCount > 0;
        bool hasUvs = glbPreview.HasUvs && !hasNoUvsOmission;

        string routingHint = hasRig
            ? "Skinned rig detected: ready for joint mapping in the fit step."
            : (sourceFormat.Equals("stl", StringComparison.OrdinalIgnoreCase)
                ? "Skeletonless STL mesh: route to explicit face/island/pivot assignment in the fit step."
                : (glbPreview.Parts.Count > 1
                    ? "Rigid multi-part mesh: ready for rigid part mapping in the fit step."
                    : "Skeletonless mesh: route to explicit face/island/pivot assignment in the fit step."));

        var summary = new DonorImportSummary(
            RunId: runId,
            RunRelativePath: relativePath,
            ImportFilePath: importFilePath,
            ImportSha256: actualSha,
            ExteriorPath: exteriorPath,
            SkeletonPath: skeletonPath,
            SourceFormat: sourceFormat,
            Units: units,
            BasisDescription: $"forward {forward}, up {up}",
            TriangleCount: glbPreview.TotalTriangles,
            ObjectCount: glbPreview.Parts.Count,
            IslandCount: glbPreview.IslandCount,
            JointCount: jointCount,
            SocketCount: socketCount,
            Materials: glbPreview.Materials,
            HasRig: hasRig,
            HasUvs: hasUvs,
            UvGeneration: uvGen,
            PlainColor: plainColor,
            SettingsSha256: settingsSha,
            RoutingHint: routingHint,
            Omissions: omissions,
            CockpitPath: cockpitPath);

        return new DonorImportLoaded(summary, glbPreview.Parts);
    }

    private static bool IsMw5Identity(JsonObject importDoc, JsonObject identityObj)
    {
        if (importDoc["source_kind"] is JsonValue sk && sk.TryGetValue<string>(out var skText)
            && skText.Equals("mw5", StringComparison.OrdinalIgnoreCase))
            return true;
        if (identityObj["game"] is JsonValue game && game.TryGetValue<string>(out var gameText)
            && gameText.Equals("mw5", StringComparison.OrdinalIgnoreCase))
            return true;
        if (identityObj["source"] is JsonValue src && src.TryGetValue<string>(out var srcText)
            && srcText.Equals("mw5", StringComparison.OrdinalIgnoreCase))
            return true;
        return false;
    }

    private static (string FullPath, string Sha256, long ByteLength) ReadFileDescriptor(
        JsonObject descriptor, string runDir, long maxBytes, string label)
    {
        if (descriptor["path"] is not JsonValue pathVal
            || !pathVal.TryGetValue<string>(out var relPath)
            || string.IsNullOrWhiteSpace(relPath))
            throw new InvalidDataException($"donor-import.json {label}.path is missing.");
        if (descriptor["sha256"] is not JsonValue shaVal
            || !shaVal.TryGetValue<string>(out var expectedSha)
            || expectedSha.Length != 64)
            throw new InvalidDataException($"donor-import.json {label}.sha256 is missing or invalid.");
        if (descriptor["bytes"] is not JsonValue lenVal
            || !lenVal.TryGetValue<long>(out var expectedBytes)
            || expectedBytes < 0 || expectedBytes > maxBytes)
            throw new InvalidDataException($"donor-import.json {label}.bytes is missing or out of bounds.");

        if (descriptor.Count != 3 || relPath.Contains('\\') || relPath.Contains(':')
            || relPath.StartsWith('/') || relPath.Split('/').Any(part => part is "" or "." or ".."))
            throw new InvalidDataException($"Donor {label} must be an ordinary run-relative file.");
        var fullPath = Path.GetFullPath(Path.Combine(runDir, relPath.Replace('/', Path.DirectorySeparatorChar)));
        EnsureInsideDirectory(fullPath, runDir, label);
        ExportSource.RequireUnlinkedPath(fullPath);
        return (fullPath, expectedSha, expectedBytes);
    }

    private static byte[] ReadBoundedFile(string path, long maxBytes, string label)
    {
        ExportSource.RequireUnlinkedPath(path);
        if (!File.Exists(path))
            throw new FileNotFoundException($"Referenced donor {label} was not found.", path);
        var info = new FileInfo(path);
        if (info.Length < 0 || info.Length > maxBytes)
            throw new InvalidDataException($"Donor {label} exceeds the {maxBytes} byte limit.");
        var bytes = File.ReadAllBytes(path);
        if (bytes.Length > maxBytes)
            throw new InvalidDataException($"Donor {label} exceeded the {maxBytes} byte limit while reading.");
        return bytes;
    }

    private static byte[] ReadVerifiedBoundedFile(
        string path, string expectedSha256, long expectedBytes, long maxBytes, string label)
    {
        ExportSource.RequireUnlinkedPath(path);
        if (!File.Exists(path))
            throw new FileNotFoundException($"Referenced donor {label} was not found.", path);
        var info = new FileInfo(path);
        if (info.Length != expectedBytes || info.Length > maxBytes)
            throw new InvalidDataException(
                $"Donor {label} length ({info.Length}) does not match recorded length ({expectedBytes}).");
        var bytes = File.ReadAllBytes(path);
        if (bytes.Length != expectedBytes)
            throw new InvalidDataException(
                $"Donor {label} length changed while reading (expected {expectedBytes}, read {bytes.Length}).");
        var actualSha = ComputeSha256Hex(bytes);
        if (!actualSha.Equals(expectedSha256, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException($"Donor {label} SHA-256 digest does not match donor-import.json.");
        return bytes;
    }

    private static string RequireResponseFileInsideRun(JsonObject response, string field, string runDirectory)
    {
        if (response[field] is not JsonValue value || !value.TryGetValue<string>(out var path)
            || string.IsNullOrWhiteSpace(path) || !Path.IsPathFullyQualified(path))
            throw new InvalidDataException($"Bridge returned an invalid {field} path.");
        var full = Path.GetFullPath(path);
        EnsureInsideDirectory(full, Path.GetFullPath(runDirectory), field);
        ExportSource.RequireUnlinkedPath(full);
        if (!File.Exists(full))
            throw new FileNotFoundException($"Bridge output '{field}' was not found.", full);
        return full;
    }

    private static void EnsureInsideDirectory(string path, string root, string label)
    {
        var normalizedRoot = Path.TrimEndingDirectorySeparator(root) + Path.DirectorySeparatorChar;
        if (!path.StartsWith(normalizedRoot, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException($"Donor {label} path escapes the owned directory.");
    }

    private static string ComputeSha256Hex(byte[] bytes) =>
        Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

    private sealed record GlbPreviewData(
        IReadOnlyList<DonorPreviewPart> Parts,
        IReadOnlyList<string> Materials,
        int TotalTriangles,
        int IslandCount,
        bool HasUvs);

    private static GlbPreviewData ReadPreview(byte[] bytes, bool sourceIsZUp)
    {
        // Preflight with a streaming reader before allocating vertex arrays. A forged
        // run cannot use its JSON byte limit to evade the per-LOD corner reservations.
        var reader = new Utf8JsonReader(bytes);
        int vertexArrayDepth = -1;
        bool awaitingVertices = false;
        int corners = 0;
        while (reader.Read())
        {
            if (vertexArrayDepth < 0 && reader.TokenType == JsonTokenType.PropertyName
                && string.Equals(reader.GetString(), "vertices", StringComparison.OrdinalIgnoreCase))
                awaitingVertices = true;
            else if (awaitingVertices)
            {
                if (reader.TokenType != JsonTokenType.StartArray)
                    throw new InvalidDataException("Preview vertices must be an array.");
                vertexArrayDepth = reader.CurrentDepth;
                awaitingVertices = false;
            }
            else if (vertexArrayDepth >= 0 && reader.CurrentDepth == vertexArrayDepth + 1
                && reader.TokenType != JsonTokenType.EndObject)
            {
                if (reader.TokenType != JsonTokenType.StartObject)
                    throw new InvalidDataException("Preview vertices must be objects.");
                corners++;
                if (corners > 139810 * 3)
                    throw new InvalidDataException("Preview exceeds the 512 MiB corner budget.");
            }
            else if (reader.TokenType == JsonTokenType.EndArray && reader.CurrentDepth == vertexArrayDepth)
                vertexArrayDepth = -1;
        }
        var scene = SceneFile.Read(bytes);
        var parts = new List<DonorPreviewPart>();
        int triangles = 0;
        foreach (var group in scene.Objects.GroupBy(item => item.Name))
        {
            var geometries = new List<MeshGeometry3D>();
            int partTriangles = 0;
            foreach (var item in group)
            {
                var geometry = new MeshGeometry3D
                {
                    Positions = new(), Normals = new(), TextureCoordinates = new(), Indices = new()
                };
                foreach (var vertex in item.Vertices)
                {
                    var position = new Vector3(vertex.Position[0], vertex.Position[1], vertex.Position[2]);
                    var normal = new Vector3(vertex.Normal[0], vertex.Normal[1], vertex.Normal[2]);
                    geometry.Indices.Add(geometry.Positions.Count);
                    geometry.Positions.Add(sourceIsZUp ? new Vector3(position.X, position.Z, -position.Y) : position);
                    geometry.Normals.Add(sourceIsZUp ? new Vector3(normal.X, normal.Z, -normal.Y) : normal);
                    geometry.TextureCoordinates.Add(new Vector2(vertex.Uv[0], vertex.Uv[1]));
                }
                partTriangles += item.Vertices.Count / 3;
                geometries.Add(geometry);
            }
            triangles += partTriangles;
            parts.Add(new DonorPreviewPart(group.Key, partTriangles,
                string.Join(", ", group.Select(item => item.Material).Distinct()), geometries));
        }
        if (parts.Count == 0) throw new InvalidDataException("Donor preview contains no mesh objects.");
        return new GlbPreviewData(parts, scene.Objects.Select(item => item.Material).Distinct().ToList(),
            triangles, parts.Count, true);
    }

    private static void VerifyStoredFile(string path, string expectedSha, long expectedLength, string label)
    {
        ExportSource.RequireUnlinkedPath(path);
        using var stream = File.OpenRead(path);
        if (stream.Length != expectedLength)
            throw new InvalidDataException($"Donor {label} length does not match its recorded length.");
        var hash = Convert.ToHexString(SHA256.HashData(stream));
        if (!hash.Equals(expectedSha, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException($"Donor {label} SHA-256 digest does not match donor-import.json.");
    }
}
