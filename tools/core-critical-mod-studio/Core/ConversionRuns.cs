using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

public sealed record ConversionArtifact(string Path, string Sha256, long Bytes);

public sealed record ConversionLodReport(
    int Lod,
    ConversionArtifact BwMesh,
    ConversionArtifact BwTex,
    IReadOnlyList<string> Warnings);

public sealed record ConversionReport(
    int Version,
    string Model,
    string? MotionDonor,
    double? TargetHeight,
    IReadOnlyList<ConversionLodReport> Lods,
    IReadOnlyList<string> Warnings);

public sealed record ConversionRun(
    string Timestamp,
    string Directory,
    string Model,
    string ProjectHash,
    ConversionReport Report)
{
    public IReadOnlyList<string> Warnings => Report.Warnings
        .Concat(Report.Lods.SelectMany(lod => lod.Warnings))
        .ToArray();
}

/// <summary>
/// Allocates timestamped conversion outputs, verifies converter reports and files, persists
/// successful runs in studio.json, and prunes verified runs beyond the newest three.
/// </summary>
public sealed class ConversionRuns
{
    public const int RetainedRunCount = 3;
    public const string TimestampFormat = "yyyyMMdd'T'HHmmssfffffff'Z'";

    private const string DirectoryPrefix = "build/convert-";
    private const int TimestampLength = 23;

    private static readonly Regex ModelIdentifierPattern =
        new("^[a-z][a-z0-9_]{0,14}$", RegexOptions.Compiled);

    private static readonly Regex Sha256HexPattern =
        new("^[0-9a-fA-F]{64}$", RegexOptions.Compiled);

    private readonly MechProject project;
    private readonly BridgeClient bridge;
    private readonly ModStudioSettings settings;
    private readonly Func<DateTimeOffset> utcNow;
    private List<string> cleanupWarnings = new();
    private string? selectedReportHash;

    public ConversionRun? NewestSuccessful { get; private set; }
    public IReadOnlyList<string> CleanupWarnings => cleanupWarnings;

    public ConversionRuns(
        MechProject project,
        BridgeClient bridge,
        ModStudioSettings settings,
        Func<DateTimeOffset>? utcNow = null)
    {
        this.project = project ?? throw new ArgumentNullException(nameof(project));
        this.bridge = bridge ?? throw new ArgumentNullException(nameof(bridge));
        this.settings = settings ?? throw new ArgumentNullException(nameof(settings));
        this.utcNow = utcNow ?? (() => DateTimeOffset.UtcNow);
        NewestSuccessful = ResolveNewestSuccessful();
        RememberSelectedReport();
    }

    public async Task<ConversionRun> ConvertAsync(CancellationToken cancellation = default)
    {
        cancellation.ThrowIfCancellationRequested();
        project.RequireActive();

        if (!TryVerifyProjectAndBuildNotLinked(requireBuildExists: false, out var linkError))
            throw new IOException(linkError);

        var projectJsonPath = Path.Combine(project.Folder, "project.json");
        if (!TryVerifyRegularFileNotReparsePoint(projectJsonPath, "project.json", out var fileError))
            throw new IOException(fileError);

        // Derive model and hash from the saved project.json bytes so unsaved in-memory edits
        // stay untouched and match what the converter actually reads.
        var projectBytes = File.ReadAllBytes(projectJsonPath);
        var projectHash = ComputeSha256Hex(projectBytes);
        var savedProject = JsonFieldWriter.Parse(projectBytes, "project.json").Model;
        if (!TryReadString(savedProject, "model", out var model)
            || !ModelIdentifierPattern.IsMatch(model))
        {
            throw new InvalidDataException(
                "Saved project.json must contain a valid model identifier.");
        }

        if (project.Studio["runs"] is not null and not JsonObject)
            throw new InvalidDataException("studio.json \"runs\" must be a JSON object.");

        var timestamp = FormatTimestamp(utcNow().ToUniversalTime());
        // Refuse a backward wall clock rather than creating a selection that would change
        // on reopen or protecting an extra run outside the newest three timestamps.
        var newestExistingRun = ResolveNewestSuccessful();
        if (newestExistingRun is not null
            && StringComparer.Ordinal.Compare(timestamp, newestExistingRun.Timestamp) < 0)
        {
            throw new IOException(
                "The UTC clock precedes the newest conversion run; correct it before converting.");
        }

        var relativeDirectory = DirectoryPrefix + timestamp;
        var absoluteDirectory = Path.Combine(project.Folder, "build", "convert-" + timestamp);

        if (Path.Exists(absoluteDirectory) || HasRegisteredCollision(timestamp, relativeDirectory))
            throw new IOException(
                $"Conversion output already exists for {timestamp}; refusing to overwrite.");

        // Held until the converter has read them.
        using var acceptedFit = AcceptedFitFiles.Hold(project.Folder, project.Fit, savedProject);

        // Blender comes strictly from per-machine settings, never from studio.json.
        var conversion = await bridge.ConvertAsync(
            projectJsonPath, absoluteDirectory, settings.Blender, cancellation);
        cancellation.ThrowIfCancellationRequested();

        if (!TryVerifyProjectAndBuildNotLinked(requireBuildExists: true, out var postLinkError))
            throw new IOException(postLinkError);
        if (!TryVerifyNoReparsePointsInTree(absoluteDirectory, out var treeError))
            throw new IOException(treeError);
        if (!TryVerifyReportAndFiles(
                absoluteDirectory, conversion.Report, model, out var report, out var reportError))
            throw new InvalidDataException(reportError);

        cancellation.ThrowIfCancellationRequested();

        var run = new ConversionRun(timestamp, absoluteDirectory, model, projectHash, report!);
        PersistRunRecord(run, relativeDirectory);
        NewestSuccessful = run;
        RememberSelectedReport();

        PruneOldRuns(run);
        return run;
    }

    /// <summary>Checks the selected run in place, without selecting a fallback or saving files.</summary>
    public ConversionRun RevalidateNewestSuccessful()
    {
        var selected = NewestSuccessful
            ?? throw new InvalidDataException("No successful conversion. Save and convert again.");
        RevalidateSelected(selected);
        return selected;
    }

    public void RevalidateSelected(ConversionRun selected)
    {
        if (!ReferenceEquals(selected, NewestSuccessful))
            throw new InvalidDataException("The selected conversion changed. Save and convert again.");
        ExportSource.RequireUnlinkedPath(project.Folder);
        if (!TryVerifyProjectAndBuildNotLinked(true, out var reason)
            || !TryParseTimestamp(selected.Timestamp, out _)
            || !selected.Directory.Equals(
                Path.Combine(project.Folder, "build", "convert-" + selected.Timestamp),
                StringComparison.Ordinal))
            throw new IOException(reason ?? "The selected conversion is not an owned run.");

        // Check both the editable bookkeeping and the saved record. External edits must not
        // cause export to trust a registration that only survives in memory.
        VerifySelectedRecord(project.Studio, selected);
        var studioPath = Path.Combine(project.Folder, "studio.json");
        ExportSource.RequireUnlinkedPath(studioPath);
        VerifySelectedRecord(JsonFieldWriter.Parse(File.ReadAllBytes(studioPath), "studio.json").Model,
            selected);

        var projectPath = Path.Combine(project.Folder, "project.json");
        ExportSource.RequireUnlinkedPath(projectPath);
        var savedBytes = File.ReadAllBytes(projectPath);
        var saved = JsonFieldWriter.Parse(savedBytes, "project.json").Model;
        if (!TryReadString(saved, "model", out var model) || model != selected.Model
            || !ComputeSha256Hex(savedBytes).Equals(selected.ProjectHash,
                StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The saved project changed. Save and convert again.");

        ExportSource.RequireUnlinkedPath(selected.Directory);
        var reportPath = Path.Combine(selected.Directory, "report.json");
        if (!TryVerifyNoReparsePointsInTree(selected.Directory, out reason)
            || !TryVerifyReportAndFiles(selected.Directory, reportPath, selected.Model,
                out var currentReport, out reason))
            throw new InvalidDataException(reason);
        if (JsonSerializer.Serialize(currentReport) != JsonSerializer.Serialize(selected.Report))
            throw new InvalidDataException("The selected conversion changed. Save and convert again.");
        ExportSource.RequireUnlinkedPath(reportPath);
        if (ComputeSha256Hex(File.ReadAllBytes(reportPath)) != selectedReportHash)
            throw new InvalidDataException("The selected conversion report changed. Save and convert again.");
    }

    private void RememberSelectedReport()
    {
        try
        {
            selectedReportHash = NewestSuccessful is null ? null : ComputeSha256Hex(
                File.ReadAllBytes(Path.Combine(NewestSuccessful.Directory, "report.json")));
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            // The report can disappear after resolution; that run is no longer selectable.
            NewestSuccessful = null;
            selectedReportHash = null;
        }
    }

    private static void VerifySelectedRecord(JsonObject studio, ConversionRun selected)
    {
        if (studio["runs"] is JsonObject runs)
        {
            foreach (var entry in runs)
            {
                if (TryParseRunRecord(entry.Key, entry.Value, out var record, out _)
                    && record.Timestamp == selected.Timestamp
                    && record.Directory == DirectoryPrefix + selected.Timestamp
                    && record.Model == selected.Model
                    && record.ProjectHash.Equals(selected.ProjectHash,
                        StringComparison.OrdinalIgnoreCase))
                    return;
            }
        }
        throw new InvalidDataException("The selected conversion record changed. Save and convert again.");
    }

    public static string FormatTimestamp(DateTimeOffset utcTimestamp) =>
        utcTimestamp.ToUniversalTime().ToString(TimestampFormat, CultureInfo.InvariantCulture);

    public static bool TryParseTimestamp(string value, out DateTimeOffset parsed)
    {
        parsed = default;
        if (string.IsNullOrEmpty(value) || value.Length != TimestampLength)
            return false;

        for (int index = 0; index < value.Length; index++)
        {
            char character = value[index];
            if (index == 8)
            {
                if (character != 'T') return false;
            }
            else if (index == 22)
            {
                if (character != 'Z') return false;
            }
            else if (character is < '0' or > '9')
            {
                return false;
            }
        }

        if (!DateTimeOffset.TryParseExact(
                value,
                TimestampFormat,
                CultureInfo.InvariantCulture,
                DateTimeStyles.AssumeUniversal | DateTimeStyles.AdjustToUniversal,
                out parsed))
            return false;

        return FormatTimestamp(parsed) == value;
    }

    public static bool TryParseOwnedDirectory(string directory, out string timestampSuffix)
    {
        timestampSuffix = string.Empty;
        if (string.IsNullOrEmpty(directory)
            || !directory.StartsWith(DirectoryPrefix, StringComparison.Ordinal))
            return false;

        var suffix = directory.Substring(DirectoryPrefix.Length);
        if (!TryParseTimestamp(suffix, out _))
            return false;

        timestampSuffix = suffix;
        return true;
    }

    private ConversionRun? ResolveNewestSuccessful()
    {
        if (!TryVerifyProjectAndBuildNotLinked(requireBuildExists: true, out _))
            return null;
        if (project.Studio["runs"] is not JsonObject runsObject)
            return null;

        var candidatesByDirectory = new Dictionary<string, RunRecord>(
            StringComparer.OrdinalIgnoreCase);
        foreach (var entry in runsObject)
        {
            if (!TryParseRunRecord(entry.Key, entry.Value, out var record, out _))
                continue;
            if (!candidatesByDirectory.TryGetValue(record.Directory, out var existing)
                || StringComparer.Ordinal.Compare(record.Timestamp, existing.Timestamp) > 0)
            {
                candidatesByDirectory[record.Directory] = record;
            }
        }

        var ordered = candidatesByDirectory.Values
            .OrderByDescending(record => record.Timestamp, StringComparer.Ordinal);
        foreach (var candidate in ordered)
        {
            var absoluteDirectory = Path.Combine(
                project.Folder, "build", "convert-" + candidate.Timestamp);
            if (!TryVerifyNoReparsePointsInTree(absoluteDirectory, out _))
                continue;
            var reportPath = Path.Combine(absoluteDirectory, "report.json");
            if (!TryVerifyReportAndFiles(
                    absoluteDirectory, reportPath, candidate.Model, out var report, out _))
                continue;

            return new ConversionRun(
                candidate.Timestamp,
                absoluteDirectory,
                candidate.Model,
                candidate.ProjectHash,
                report!);
        }

        return null;
    }

    private bool HasRegisteredCollision(string timestamp, string relativeDirectory)
    {
        if (project.Studio["runs"] is not JsonObject runsObject)
            return false;
        if (runsObject.ContainsKey(timestamp))
            return true;

        foreach (var entry in runsObject)
        {
            if (entry.Value is not JsonObject record)
                continue;
            if (TryReadString(record, "timestamp", out var existingTimestamp)
                && existingTimestamp.Equals(timestamp, StringComparison.Ordinal))
                return true;
            if (TryReadString(record, "directory", out var existingDirectory)
                && existingDirectory.Equals(relativeDirectory, StringComparison.OrdinalIgnoreCase))
                return true;
        }

        return false;
    }

    private void PersistRunRecord(ConversionRun run, string relativeDirectory)
    {
        bool createdRunsObject = false;
        if (project.Studio["runs"] is not JsonObject runsObject)
        {
            runsObject = new JsonObject();
            project.Studio["runs"] = runsObject;
            createdRunsObject = true;
        }

        runsObject[run.Timestamp] = new JsonObject
        {
            ["timestamp"] = run.Timestamp,
            ["directory"] = relativeDirectory,
            ["model"] = run.Model,
            ["project_hash"] = run.ProjectHash
        };

        try
        {
            project.SaveStudio();
        }
        catch
        {
            // Restore in-memory studio bookkeeping so a failed save leaves no phantom run.
            if (createdRunsObject)
                project.Studio.Remove("runs");
            else
                runsObject.Remove(run.Timestamp);
            throw;
        }
    }

    private void PruneOldRuns(ConversionRun newestRun)
    {
        var warnings = new List<string>();
        cleanupWarnings = warnings;

        if (project.Studio["runs"] is not JsonObject runsObject)
            return;

        var snapshot = runsObject.Select(entry => (entry.Key, entry.Value)).ToList();
        if (!TryVerifyProjectAndBuildNotLinked(requireBuildExists: true, out var linkError))
        {
            if (snapshot.Count > 1)
                warnings.Add($"Refused to prune old conversion runs: {linkError}");
            return;
        }

        var validGroups = new Dictionary<string, RunDirectoryGroup>(
            StringComparer.OrdinalIgnoreCase);
        foreach (var (key, value) in snapshot)
        {
            if (!TryParseRunRecord(key, value, out var record, out var parseError))
            {
                warnings.Add($"Refused to prune run '{key}': {parseError}");
                continue;
            }

            if (!validGroups.TryGetValue(record.Directory, out var group))
            {
                group = new RunDirectoryGroup(record.Directory, record.Timestamp);
                validGroups[record.Directory] = group;
            }
            group.Records.Add(record);
        }

        var verifiedGroups = new List<RunDirectoryGroup>();
        foreach (var group in validGroups.Values)
        {
            var absoluteDirectory = Path.Combine(
                project.Folder, "build", "convert-" + group.Timestamp);
            var reportPath = Path.Combine(absoluteDirectory, "report.json");
            if (!TryVerifyNoReparsePointsInTree(absoluteDirectory, out var treeError))
            {
                group.VerificationFailure = treeError;
                continue;
            }

            string? lastReportError = null;
            bool anyVerified = false;
            foreach (var record in group.Records)
            {
                if (TryVerifyReportAndFiles(
                        absoluteDirectory, reportPath, record.Model, out _, out var reportError))
                {
                    anyVerified = true;
                    group.VerifiedModel = record.Model;
                    break;
                }
                lastReportError = reportError;
            }

            if (anyVerified)
            {
                group.IsVerified = true;
                verifiedGroups.Add(group);
            }
            else
            {
                group.VerificationFailure = lastReportError ?? "Conversion report did not verify.";
            }
        }

        var retainedDirectories = new HashSet<string>(
            verifiedGroups
                .OrderByDescending(group => group.Timestamp, StringComparer.Ordinal)
                .Take(RetainedRunCount)
                .Select(group => group.Directory),
            StringComparer.OrdinalIgnoreCase);
        retainedDirectories.Add(DirectoryPrefix + newestRun.Timestamp);

        foreach (var group in validGroups.Values)
        {
            if (!retainedDirectories.Contains(group.Directory))
                continue;
            foreach (var record in group.Records)
            {
                if (!record.Key.Equals(record.Timestamp, StringComparison.Ordinal))
                {
                    warnings.Add(
                        $"Refused to prune duplicate run entry '{record.Key}': "
                        + $"directory '{group.Directory}' is retained.");
                }
            }
        }

        var prunedEntries = new List<(string Key, JsonNode? SavedNode)>();
        foreach (var group in validGroups.Values)
        {
            if (retainedDirectories.Contains(group.Directory))
                continue;

            if (!TryVerifyProjectAndBuildNotLinked(requireBuildExists: true, out var rootError))
            {
                warnings.Add($"Refused to prune '{group.Directory}': {rootError}");
                continue;
            }

            if (!group.IsVerified)
            {
                warnings.Add(
                    $"Refused to prune '{group.Directory}': "
                    + (group.VerificationFailure ?? "Conversion report did not verify."));
                continue;
            }

            var absoluteDirectory = Path.Combine(
                project.Folder, "build", "convert-" + group.Timestamp);
            // The earlier pass chooses retained paths. Recheck this candidate immediately
            // before deletion, since another process may have changed its tree or payload.
            var reportPath = Path.Combine(absoluteDirectory, "report.json");
            if (!TryVerifyNoReparsePointsInTree(absoluteDirectory, out var deletionError)
                || !TryVerifyReportAndFiles(
                    absoluteDirectory, reportPath, group.VerifiedModel!, out _, out deletionError))
            {
                warnings.Add($"Refused to prune '{group.Directory}': {deletionError}");
                continue;
            }

            try
            {
                Directory.Delete(absoluteDirectory, recursive: true);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                warnings.Add(
                    $"Failed to delete old conversion directory '{group.Directory}': "
                    + error.Message);
                continue;
            }

            foreach (var record in group.Records)
            {
                if (runsObject.TryGetPropertyValue(record.Key, out var node))
                    prunedEntries.Add((record.Key, node?.DeepClone()));
            }
        }

        if (prunedEntries.Count == 0)
            return;

        foreach (var (key, _) in prunedEntries)
            runsObject.Remove(key);

        try
        {
            project.SaveStudio();
        }
        catch (Exception error)
        {
            // Keep in-memory studio.json aligned with disk when cleanup bookkeeping fails.
            foreach (var (key, savedNode) in prunedEntries)
                runsObject[key] = savedNode;
            warnings.Add(
                $"Pruned old conversion outputs, but saving studio.json failed: {error.Message}");
        }
    }

    private bool TryVerifyProjectAndBuildNotLinked(bool requireBuildExists, out string? reason)
    {
        if (!TryVerifyDirectoryNotReparsePoint(project.Folder, "project root", out reason))
            return false;

        var buildDirectory = Path.Combine(project.Folder, "build");
        if (!Path.Exists(buildDirectory))
        {
            if (requireBuildExists)
            {
                reason = "The project build directory does not exist.";
                return false;
            }
            reason = null;
            return true;
        }

        return TryVerifyDirectoryNotReparsePoint(buildDirectory, "build directory", out reason);
    }

    private static bool TryVerifyDirectoryNotReparsePoint(
        string path, string label, out string? reason)
    {
        if (!Path.Exists(path))
        {
            reason = $"The {label} does not exist: '{path}'.";
            return false;
        }

        FileAttributes attributes;
        try
        {
            attributes = File.GetAttributes(path);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            reason = $"Could not inspect {label} '{path}': {error.Message}";
            return false;
        }

        if (attributes.HasFlag(FileAttributes.ReparsePoint))
        {
            reason = $"Refused linked {label} '{path}'.";
            return false;
        }

        if (!attributes.HasFlag(FileAttributes.Directory))
        {
            reason = $"Expected {label} '{path}' to be a directory.";
            return false;
        }

        reason = null;
        return true;
    }

    private static bool TryVerifyRegularFileNotReparsePoint(
        string path, string label, out string? reason)
    {
        if (!Path.Exists(path))
        {
            reason = $"The {label} does not exist: '{path}'.";
            return false;
        }

        FileAttributes attributes;
        try
        {
            attributes = File.GetAttributes(path);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            reason = $"Could not inspect {label} '{path}': {error.Message}";
            return false;
        }

        if (attributes.HasFlag(FileAttributes.ReparsePoint))
        {
            reason = $"Refused linked {label} '{path}'.";
            return false;
        }

        if (attributes.HasFlag(FileAttributes.Directory))
        {
            reason = $"Expected {label} '{path}' to be a file.";
            return false;
        }

        reason = null;
        return true;
    }

    private static bool TryVerifyNoReparsePointsInTree(string directory, out string? reason)
    {
        if (!TryVerifyDirectoryNotReparsePoint(directory, "conversion directory", out reason))
            return false;

        // Traverse level-by-level without SearchOption.AllDirectories so every entry is checked
        // for ReparsePoint before descending into any child directory.
        var pending = new Stack<string>();
        pending.Push(directory);
        while (pending.Count > 0)
        {
            var current = pending.Pop();
            try
            {
                foreach (var entry in Directory.EnumerateFileSystemEntries(
                             current, "*", SearchOption.TopDirectoryOnly))
                {
                    FileAttributes attributes;
                    try
                    {
                        attributes = File.GetAttributes(entry);
                    }
                    catch (Exception error) when (
                        error is IOException or UnauthorizedAccessException)
                    {
                        reason = $"Could not read attributes of '{entry}': {error.Message}";
                        return false;
                    }

                    if (attributes.HasFlag(FileAttributes.ReparsePoint))
                    {
                        reason = $"Refused linked entry '{entry}'.";
                        return false;
                    }

                    if (attributes.HasFlag(FileAttributes.Directory))
                        pending.Push(entry);
                }
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                reason = $"Could not inspect '{current}': {error.Message}";
                return false;
            }
        }

        reason = null;
        return true;
    }

    private static bool TryVerifyReportAndFiles(
        string outputDirectory,
        string reportPath,
        string expectedModel,
        out ConversionReport? report,
        out string? reason)
    {
        report = null;
        if (!TryVerifyRegularFileNotReparsePoint(reportPath, "report.json", out reason))
            return false;

        JsonObject model;
        try
        {
            var reportBytes = File.ReadAllBytes(reportPath);
            model = JsonFieldWriter.Parse(reportBytes, "report.json").Model;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException
            or InvalidDataException or JsonException)
        {
            reason = $"Could not read report.json: {error.Message}";
            return false;
        }

        if (!TryReadInt(model, "version", out var version) || version != 1)
        {
            reason = "report.json must have version 1.";
            return false;
        }

        if (!TryReadString(model, "model", out var reportModel)
            || !ModelIdentifierPattern.IsMatch(reportModel)
            || !reportModel.Equals(expectedModel, StringComparison.Ordinal))
        {
            reason = $"report.json model does not match expected model '{expectedModel}'.";
            return false;
        }

        string? motionDonor = null;
        if (model["motion_donor"] is not null)
        {
            if (!TryReadString(model, "motion_donor", out var donor))
            {
                reason = "report.json motion_donor must be a string.";
                return false;
            }
            motionDonor = donor;
        }

        double? targetHeight = null;
        if (model["target_height"] is not null)
        {
            if (!TryReadFiniteDouble(model, "target_height", out var height))
            {
                reason = "report.json target_height must be a finite number.";
                return false;
            }
            targetHeight = height;
        }

        if (!TryReadStringList(model, "warnings", out var topWarnings))
        {
            reason = "report.json warnings must be an array of strings.";
            return false;
        }

        if (model["lods"] is not JsonArray lodsArray || lodsArray.Count != 2)
        {
            reason = "report.json must contain exactly two LOD entries.";
            return false;
        }

        var lodReports = new ConversionLodReport?[2];
        foreach (var item in lodsArray)
        {
            if (item is not JsonObject lodObject
                || !TryReadInt(lodObject, "lod", out var lodIndex)
                || lodIndex is < 0 or > 1)
            {
                reason = "report.json LOD entry must have lod 0 or 1.";
                return false;
            }

            if (lodReports[lodIndex] is not null)
            {
                reason = $"report.json contains duplicate LOD {lodIndex}.";
                return false;
            }

            if (!TryReadStringList(lodObject, "warnings", out var lodWarnings))
            {
                reason = $"report.json LOD {lodIndex} warnings must be an array of strings.";
                return false;
            }

            var expectedMeshName = $"{expectedModel}-lod{lodIndex}.bwmesh";
            var expectedTexName = $"{expectedModel}-lod{lodIndex}.bwtex";
            if (!TryVerifyArtifact(
                    outputDirectory, lodObject["bwmesh"], expectedMeshName,
                    out var bwMesh, out reason))
                return false;
            if (!TryVerifyArtifact(
                    outputDirectory, lodObject["bwtex"], expectedTexName,
                    out var bwTex, out reason))
                return false;

            lodReports[lodIndex] = new ConversionLodReport(
                lodIndex, bwMesh!, bwTex!, lodWarnings);
        }

        if (lodReports[0] is null || lodReports[1] is null)
        {
            reason = "report.json must contain both LOD 0 and LOD 1.";
            return false;
        }

        report = new ConversionReport(
            version,
            reportModel,
            motionDonor,
            targetHeight,
            new[] { lodReports[0]!, lodReports[1]! },
            topWarnings);
        reason = null;
        return true;
    }

    private static bool TryVerifyArtifact(
        string outputDirectory,
        JsonNode? artifactNode,
        string expectedFileName,
        out ConversionArtifact? artifact,
        out string? reason)
    {
        artifact = null;
        if (artifactNode is not JsonObject artifactObject)
        {
            reason = $"report.json entry for '{expectedFileName}' must be an object.";
            return false;
        }

        if (!TryReadString(artifactObject, "path", out var reportedPath)
            || !reportedPath.Equals(expectedFileName, StringComparison.Ordinal))
        {
            reason = $"report.json path '{reportedPath}' did not match '{expectedFileName}'.";
            return false;
        }

        if (!TryReadString(artifactObject, "sha256", out var reportedHash)
            || !Sha256HexPattern.IsMatch(reportedHash))
        {
            reason = $"report.json sha256 for '{expectedFileName}' is invalid.";
            return false;
        }

        if (!TryReadLong(artifactObject, "bytes", out var reportedBytes) || reportedBytes < 0)
        {
            reason = $"report.json byte size for '{expectedFileName}' is invalid.";
            return false;
        }

        // Always build the file path from the expected filename rather than trusting report text.
        var filePath = Path.Combine(outputDirectory, expectedFileName);
        if (!TryVerifyRegularFileNotReparsePoint(filePath, expectedFileName, out reason))
            return false;

        byte[] content;
        try
        {
            content = File.ReadAllBytes(filePath);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            reason = $"Could not read '{expectedFileName}': {error.Message}";
            return false;
        }

        if (content.LongLength != reportedBytes)
        {
            reason = $"File '{expectedFileName}' size {content.LongLength} did not match "
                + $"reported {reportedBytes} bytes.";
            return false;
        }

        var actualHash = ComputeSha256Hex(content);
        if (!actualHash.Equals(reportedHash, StringComparison.OrdinalIgnoreCase))
        {
            reason = $"File '{expectedFileName}' SHA-256 did not match report.json.";
            return false;
        }

        artifact = new ConversionArtifact(expectedFileName, actualHash, content.LongLength);
        reason = null;
        return true;
    }

    private static bool TryParseRunRecord(
        string key, JsonNode? node, out RunRecord record, out string? reason)
    {
        record = default;
        if (node is not JsonObject entry)
        {
            reason = "run record must be a JSON object.";
            return false;
        }

        if (!TryReadString(entry, "timestamp", out var timestamp)
            || !TryParseTimestamp(timestamp, out _))
        {
            reason = "run timestamp is missing or invalid.";
            return false;
        }

        if (!TryReadString(entry, "directory", out var directory)
            || !TryParseOwnedDirectory(directory, out var directoryTimestamp))
        {
            reason = $"directory '{directory}' is outside the owned "
                + "build/convert-<timestamp> pattern.";
            return false;
        }

        if (!directoryTimestamp.Equals(timestamp, StringComparison.Ordinal))
        {
            reason = $"directory timestamp '{directoryTimestamp}' does not match "
                + $"record timestamp '{timestamp}'.";
            return false;
        }

        if (!TryReadString(entry, "model", out var model)
            || !ModelIdentifierPattern.IsMatch(model))
        {
            reason = "run model identifier is missing or invalid.";
            return false;
        }

        if (!TryReadString(entry, "project_hash", out var projectHash)
            || !Sha256HexPattern.IsMatch(projectHash))
        {
            reason = "run project_hash is missing or not a 64-character SHA-256 hex digest.";
            return false;
        }

        record = new RunRecord(key, timestamp, directory, model, projectHash);
        reason = null;
        return true;
    }

    private static string ComputeSha256Hex(byte[] bytes) =>
        Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

    private static bool TryReadString(JsonObject obj, string property, out string value)
    {
        value = string.Empty;
        if (obj[property] is not JsonValue jsonValue || !jsonValue.TryGetValue<string>(out var text))
            return false;
        value = text;
        return true;
    }

    private static bool TryReadInt(JsonObject obj, string property, out int value)
    {
        value = 0;
        return obj[property] is JsonValue jsonValue && jsonValue.TryGetValue<int>(out value);
    }

    private static bool TryReadLong(JsonObject obj, string property, out long value)
    {
        value = 0;
        return obj[property] is JsonValue jsonValue && jsonValue.TryGetValue<long>(out value);
    }

    private static bool TryReadFiniteDouble(JsonObject obj, string property, out double value)
    {
        value = 0;
        return obj[property] is JsonValue jsonValue
            && jsonValue.TryGetValue<double>(out value)
            && double.IsFinite(value);
    }

    private static bool TryReadStringList(
        JsonObject obj, string property, out IReadOnlyList<string> values)
    {
        values = Array.Empty<string>();
        var node = obj[property];
        if (node is null)
            return true;
        if (node is not JsonArray array)
            return false;

        var list = new List<string>(array.Count);
        foreach (var item in array)
        {
            if (item is not JsonValue jsonValue || !jsonValue.TryGetValue<string>(out var text))
                return false;
            list.Add(text);
        }

        values = list;
        return true;
    }

    private readonly record struct RunRecord(
        string Key,
        string Timestamp,
        string Directory,
        string Model,
        string ProjectHash);

    private sealed class RunDirectoryGroup(string directory, string timestamp)
    {
        public string Directory { get; } = directory;
        public string Timestamp { get; } = timestamp;
        public List<RunRecord> Records { get; } = new();
        public bool IsVerified { get; set; }
        public string? VerifiedModel { get; set; }
        public string? VerificationFailure { get; set; }
    }
}
