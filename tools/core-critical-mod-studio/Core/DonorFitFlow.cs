using System.Globalization;
using System.IO;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>What the person chose in the fitting window. Null means "decide for me".</summary>
public sealed record DonorFitChoices(
    string MotionDonor,
    double? TargetHeight = null,
    int? DistanceTriangles = null,
    string? ModelFaces = null);

/// <summary>
/// Fits an imported model to an MW3 mech: reads the chosen mech from the installed game, saves
/// the choices in fit.json and runs the fitter into a new fit/run-### folder. Nothing that was
/// fitted or confirmed earlier is changed.
/// </summary>
public static class DonorFitFlow
{
    public const string FitFolder = "fit";
    public const string ReadFolder = "mw3";
    private const string RunPrefix = "run-";
    private const string ReadPrefix = "read-";

    // The Python tools build a run under these names first. A cancelled one leaves its folder
    // behind.
    private const string UnfinishedFit = ".donor-fit-";
    private const string UnfinishedRead = ".mw3-donor-";

    public static async Task<DonorFitRun> FitAsync(
        MechProject project,
        BridgeClient bridge,
        ModStudioSettings settings,
        DonorFitChoices choices,
        IReadOnlyList<Mw3MotionDonor> installedMechs,
        IProgress<string>? progress = null,
        CancellationToken cancellation = default)
    {
        DonorImportFeature.RequireEnabled();
        if (!project.IsPending || project.Fit is null)
            throw new InvalidOperationException("This project already has a confirmed fit.");
        if (project.Fit["donor_import"] is not JsonObject donorImport)
            throw new InvalidOperationException("Import a donor model first.");
        // Held until the tidying up after a run is done: that removes every unfinished folder
        // which is new, so another window's running fit would lose its files.
        using var fitLock = ProjectFileAccess.AcquireFitLock(project.Folder);
        string importPath = ResolveReference(project, donorImport, "imported model");

        progress?.Report($"Reading the {choices.MotionDonor} from MW3…");
        var summary = await ReadMotionDonorAsync(
            project, bridge, choices.MotionDonor, cancellation);
        SaveChoices(project, choices, installedMechs, summary);

        progress?.Report("Fitting the model. A detailed mech can take several minutes…");
        string runFolder = DonorRunFiles.NextFolder(project.Folder, FitFolder, RunPrefix);
        string runId = Path.GetFileName(runFolder);
        var request = new JsonObject
        {
            ["version"] = 1,
            ["import"] = importPath,
            ["summary"] = ResolveReference(project, summary, "MW3 mech"),
            ["settings"] = Path.Combine(project.Folder, "fit.json"),
            ["output"] = runFolder
        };
        await RunAsync(project, request, runFolder, UnfinishedFit,
            requestPath => bridge.FitDonorAsync(requestPath, settings.Blender, cancellation));

        progress?.Report("Loading the fitted mech…");
        return await Task.Run(() => DonorFitView.Read(project.Folder, runId), cancellation);
    }

    /// <summary>
    /// The newest run that was fitted with the project's current choices, or null. A run made
    /// before the last change no longer shows what Confirm would accept.
    /// </summary>
    public static DonorFitRun? LoadCurrent(MechProject project)
    {
        DonorImportFeature.RequireEnabled();
        if (!project.IsPending || project.Fit is null) return null;
        string settingsHash = DonorRunFiles.HashFile(Path.Combine(project.Folder, "fit.json"));
        foreach (var (_, name) in DonorRunFiles.Numbered(project.Folder, FitFolder, RunPrefix))
        {
            var folder = DonorRunFiles.Resolve(project.Folder, $"{FitFolder}/{name}");
            if (!File.Exists(Path.Combine(folder, DonorFitView.ReportName))) continue;
            var report = DonorRunFiles.ParseObject(
                DonorFitView.ReadReport(folder), DonorFitView.ReportName);
            // Runs from before bodies were matched would show a size that Fit no longer gives.
            if (report["body_height"] is null) continue;
            if (RecordedFile.Read(report["inputs"]?["settings"], "fit settings")
                .Sha256 == settingsHash)
                return DonorFitView.Read(project.Folder, name);
        }
        return null;
    }

    /// <summary>True while the game files still match the ones a mech was read from.</summary>
    private static bool GameFilesMatch(JsonObject summary, string stockRoot)
    {
        var held = new List<FileStream>();
        try { return HoldGameFiles(held, summary, stockRoot); }
        finally { foreach (var stream in held) stream.Dispose(); }
    }

    /// <summary>
    /// Does the same, and keeps the files open, so that they stay unchanged until the caller
    /// closes them.
    /// </summary>
    internal static bool HoldGameFiles(
        List<FileStream> held, JsonObject summary, string stockRoot)
    {
        if (summary["containers"] is not JsonObject containers) return false;
        foreach (var (name, record) in containers)
        {
            var expected = RecordedFile.Read(record, name);
            var path = Path.Combine(
                stockRoot, expected.Path.Replace('/', Path.DirectorySeparatorChar));
            if (!File.Exists(path)) return false;
            var stream = DonorRunFiles.OpenHeld(path);
            held.Add(stream);
            if (stream.Length != expected.Bytes || DonorRunFiles.Hash(stream) != expected.Sha256)
                return false;
        }
        return true;
    }

    internal static string ResolveReference(MechProject project, JsonObject reference, string label)
    {
        string path = DonorRunFiles.Resolve(project.Folder, reference["path"]!.GetValue<string>());
        if (!File.Exists(path)
            || DonorRunFiles.HashFile(path) != reference["sha256"]!.GetValue<string>())
            throw new InvalidDataException(
                $"The {label} is missing or was changed on disk. "
                + "Import the donor again, then press Fit.");
        return path;
    }

    private static async Task<JsonObject> ReadMotionDonorAsync(
        MechProject project, BridgeClient bridge, string motionDonor,
            CancellationToken cancellation)
    {
        string stockRoot = bridge.ResolveDonorInputs().StockRoot;
        var saved = await Task.Run(
            () => FindSavedRead(project, motionDonor, stockRoot), cancellation);
        if (saved is not null) return saved;

        string output = DonorRunFiles.NextFolder(project.Folder, ReadFolder, ReadPrefix);
        var request = new JsonObject
        {
            ["version"] = 1, ["motion_donor"] = motionDonor, ["output"] = output
        };
        await RunAsync(project, request, output, UnfinishedRead,
            requestPath => bridge.ReadControllerAsync(requestPath, cancellation));
        string summaryPath = Path.Combine(output, "stock-summary.json");
        return new JsonObject
        {
            ["path"] = MechProject.SourcePathForProject(project.Folder, summaryPath),
            ["sha256"] = DonorRunFiles.HashFile(summaryPath)
        };
    }

    /// <summary>
    /// Reuses the mech that was read last time, if it is the same one from the same game.
    /// </summary>
    private static JsonObject? FindSavedRead(
        MechProject project, string motionDonor, string stockRoot)
    {
        if (project.Fit!["stock_summary"] is not JsonObject reference) return null;
        JsonObject summary;
        try
        {
            string path = ResolveReference(project, reference, "MW3 mech");
            summary = DonorRunFiles.ParseObject(File.ReadAllBytes(path), "stock-summary.json");
            foreach (var file in DonorInputFiles.OfMotionDonor(summary))
                DonorRunFiles.OpenVerified(
                    Path.GetDirectoryName(path)!, file, DonorRunFiles.MaximumJsonBytes).Dispose();
        }
        // A damaged copy is simply read from the game again.
        catch (Exception error) when (error is IOException or InvalidDataException) { return null; }
        bool isSameMech = summary["motion_donor"]?.GetValue<string>() == motionDonor;
        return isSameMech && GameFilesMatch(summary, stockRoot)
            ? (JsonObject)reference.DeepClone()
            : null;
    }

    private static void SaveChoices(MechProject project, DonorFitChoices choices,
        IReadOnlyList<Mw3MotionDonor> installedMechs, JsonObject summary)
    {
        var fit = project.Fit!;
        var previous = (JsonObject)fit.DeepClone();
        try
        {
            project.SetMotionDonor(choices.MotionDonor);
            if (choices.TargetHeight is { } height) project.SetTargetHeight(height);
            else fit["target_height"] = null;
            if (choices.DistanceTriangles is { } triangles)
                fit["lod1_target_triangles"] = triangles;
            else fit.Remove("lod1_target_triangles");
            if (choices.ModelFaces is { } forward)
                fit["source_basis"] = DescribeDirection(project, forward);
            else fit.Remove("source_basis");
            fit["stock_summary"] = summary;
            // The fitter names these when the chosen mech's knees bend the other way.
            fit["compatible_donors"] = new JsonArray(
                installedMechs.Select(mech => (JsonNode)new JsonObject
            {
                ["name"] = mech.Name, ["chicken"] = mech.ReverseKnees
            }).ToArray());
            project.Save();
        }
        catch
        {
            fit.Clear();
            foreach (var (field, value) in previous) fit[field] = value?.DeepClone();
            throw;
        }
    }

    internal static JsonObject DescribeDirection(MechProject project, string forward)
    {
        var reference = (JsonObject)project.Fit!["donor_import"]!;
        var bytes = File.ReadAllBytes(ResolveReference(project, reference, "imported model"));
        // Only the facing was asked; the file's own up axis and scale stay as they were read.
        var basis = (JsonObject)DonorRunFiles.ParseObject(
            bytes, "donor-import.json")["basis"]!.DeepClone();
        basis["forward"] = forward;
        return basis;
    }

    /// <summary>
    /// Runs one tool with a request file in the project, then removes what it left behind.
    /// </summary>
    private static async Task RunAsync(MechProject project, JsonObject request, string output,
        string unfinishedPrefix, Func<string, Task<JsonObject>> run)
    {
        string parent = Path.GetDirectoryName(output)!;
        var earlier = UnfinishedFolders(parent, unfinishedPrefix)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        // The tools only write inside the folder that holds the request.
        string requestPath = Path.Combine(project.Folder, $".request-{Guid.NewGuid():N}.json");
        try
        {
            await File.WriteAllTextAsync(
                requestPath, request.ToJsonString(), CancellationToken.None);
            await run(requestPath);
            if (!Directory.Exists(output))
                throw new InvalidDataException(
                    "The tool finished without writing its result. Press Fit again.");
        }
        finally
        {
            await DonorImportFlow.RemoveOwnedRequestAsync(requestPath);
            foreach (string folder in UnfinishedFolders(parent, unfinishedPrefix)
                .Where(name => !earlier.Contains(name)))
                await DonorImportFlow.RemoveOwnedRequestAsync(folder);
            bool isUnused = Directory.Exists(parent)
                && !Directory.EnumerateFileSystemEntries(parent).Any();
            if (isUnused) Directory.Delete(parent);
        }
    }

    private static string[] UnfinishedFolders(string parent, string prefix) =>
        Directory.Exists(parent) ? Directory.GetDirectories(parent, prefix + "*") : [];

    // These only name the step that refused. The sentence after them is clear without it.
    private static readonly string[] UnnamedContexts =
    [
        "", "donor-fit", "mw3-read-controller", "donor-suggest", "basis", "height", "knees",
        "skeleton", "suggestion", "target_height"
    ];

    /// <summary>Explains a refusal: what it is about, what is wrong, and what was named.</summary>
    public static string Explain(Exception error)
    {
        if (error is not BridgeException refusal) return error.Message;
        var named = refusal.Ids.Where(id => id != refusal.Context && !refusal.Detail.Contains(id))
            .ToList();
        string message = UnnamedContexts.Contains(refusal.Context)
            ? refusal.Detail
            : $"{refusal.Context}: {refusal.Detail}";
        return named.Count == 0 ? message : $"{message}\nThis is about: {string.Join(", ", named)}";
    }

}
