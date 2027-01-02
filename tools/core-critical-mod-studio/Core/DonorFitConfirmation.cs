using System.IO;
using System.Text;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Makes the fit a person looked at the project's mech. Everything it was made from is read
/// again first, because files can change while the window is open.
/// </summary>
internal static class DonorFitConfirmation
{
    private const long MaximumImageBytes = 512L * 1024 * 1024;

    public static void Confirm(MechProject project, DonorFitRun reviewed, BridgeClient bridge,
        ProjectFileAccess.FileAccessHooks? hooks = null)
    {
        DonorImportFeature.RequireEnabled();
        if (!project.IsPending)
            throw new InvalidOperationException("This project already has a confirmed fit.");

        var held = new List<FileStream>();
        try
        {
            string runFolder = DonorRunFiles.Resolve(project.Folder, reviewed.RelativePath);
            var reportBytes = DonorFitView.ReadReport(runFolder);
            string reportHash = DonorRunFiles.Hash(reportBytes);
            if (reportHash != reviewed.ReportSha256)
                throw new InvalidDataException(
                    "The fit report changed after you opened it. Press Fit again.");
            held.Add(DonorRunFiles.OpenVerified(runFolder,
                new RecordedFile(DonorFitView.ReportName, reportHash, reportBytes.Length),
                DonorRunFiles.MaximumJsonBytes));
            var report = DonorRunFiles.ParseObject(reportBytes, DonorFitView.ReportName);

            var candidateRecord = HoldRecorded(
                held, runFolder, report["candidate"], "fitted project");
            for (int lod = 0; lod < 2; lod++)
                HoldRecorded(held, runFolder, report["lods"]?[lod], DonorFitView.DescribeLod(lod));
            if (report["cockpit"] is not null)
                HoldRecorded(held, runFolder, report["cockpit"], "cockpit");
            var presetRecord = HoldRecorded(held, runFolder, report["preset"], "fitting preset");

            string settingsHash = RequireCurrentInputs(
                held, project, report, bridge, presetRecord.Sha256,
                out string inputsHash);
            var candidateBytes = DonorRunFiles.ReadVerified(
                runFolder, candidateRecord, DonorRunFiles.MaximumJsonBytes);
            var projectBytes = MoveToProjectRoot(
                held, candidateBytes, runFolder, reviewed.RelativePath);
            var accepted = new JsonObject
            {
                ["run"] = reviewed.RelativePath,
                ["candidate_sha256"] = candidateRecord.Sha256,
                ["report_sha256"] = reportHash,
                ["inputs_sha256"] = inputsHash,
                ["preset_sha256"] = presetRecord.Sha256
            };
            project.ActivateFit(projectBytes, accepted, settingsHash, hooks);
        }
        finally
        {
            // Open streams stop other programs from changing these files before the commit.
            foreach (var stream in held) stream.Dispose();
        }
    }

    private static RecordedFile HoldRecorded(
        List<FileStream> held, string folder, JsonNode? node, string label)
    {
        var record = RecordedFile.Read(node, label);
        held.Add(DonorRunFiles.OpenVerified(folder, record, SceneFile.MaximumBytes));
        return record;
    }

    /// <summary>Returns the digest of the settings that the fit was made with.</summary>
    private static string RequireCurrentInputs(List<FileStream> held, MechProject project,
        JsonObject report, BridgeClient bridge, string presetHash, out string inputsHash)
    {
        var inputs = report["inputs"];
        var import = HoldRecorded(held, project.Folder, inputs?["import"], "imported model");
        var summary = HoldRecorded(held, project.Folder, inputs?["summary"], "MW3 mech");
        var settings = RecordedFile.Read(inputs?["settings"], "fit settings");
        if (!IsSameFile(project.Fit!["donor_import"], import)
            || !IsSameFile(project.Fit["stock_summary"], summary))
            throw new InvalidOperationException(
                "This fit was made from another import or MW3 mech. Press Fit again.");

        var importDocument = DonorRunFiles.ParseObject(DonorRunFiles.ReadVerified(
            project.Folder, import, DonorRunFiles.MaximumJsonBytes), "donor-import.json");
        string importFolder = FolderOf(project, import);
        HoldAll(held, importFolder, DonorInputFiles.OfImport(importFolder, importDocument));
        if (project.Fit["authored_lod1"] is { } distanceModel)
            HoldAll(held, project.Folder, [DonorInputFiles.ReadWithoutLength(
                project.Folder, distanceModel, "hand-made far-away model")]);
        if (HoldCurrentPreset(held, project, importDocument, bridge) != presetHash)
            throw new InvalidOperationException(
                "The fitting preset changed after this fit was made. "
                + "Press Fit again and look at the new result.");
        var summaryDocument = DonorRunFiles.ParseObject(DonorRunFiles.ReadVerified(
            project.Folder, summary, DonorRunFiles.MaximumJsonBytes), "stock-summary.json");
        HoldAll(held, FolderOf(project, summary), DonorInputFiles.OfMotionDonor(summaryDocument));
        if (!DonorFitFlow.HoldGameFiles(
            held, summaryDocument, bridge.ResolveDonorInputs().StockRoot))
            throw new InvalidOperationException(
                "The MW3 game files changed after this fit was made. "
                + "Press Fit again and look at the new result.");

        string digests = string.Join("\n", import.Sha256, summary.Sha256, settings.Sha256);
        inputsHash = DonorRunFiles.Hash(Encoding.ASCII.GetBytes(digests));
        return settings.Sha256;
    }

    private static bool IsSameFile(JsonNode? reference, RecordedFile record) =>
        reference?["path"]?.GetValue<string>() == record.Path
        && reference["sha256"]?.GetValue<string>() == record.Sha256;

    private static string FolderOf(MechProject project, RecordedFile document) =>
        Path.GetDirectoryName(DonorRunFiles.Resolve(project.Folder, document.Path))!;

    private static void HoldAll(
        List<FileStream> held, string folder, IReadOnlyList<RecordedFile> files)
    {
        foreach (var file in files)
            held.Add(DonorRunFiles.OpenVerified(folder, file, SceneFile.MaximumBytes));
    }

    /// <summary>Returns the digest of the preset that Fit would use now.</summary>
    private static string HoldCurrentPreset(List<FileStream> held, MechProject project,
        JsonObject import, BridgeClient bridge)
    {
        string path;
        if (project.Fit!["preset"] is JsonObject chosen)
            path = DonorFitFlow.ResolveReference(project, chosen, "fitting preset");
        else
        {
            // donor_fit.py picks its built-in preset the same way.
            string name = import["source_kind"]?.GetValue<string>() == "mw5" ? "mw5-v1.json"
                : "default-v1.json";
            path = Path.Combine(bridge.ToolsFolder, "donor_data", "presets", name);
        }
        var stream = DonorRunFiles.OpenHeld(path);
        held.Add(stream);
        return DonorRunFiles.Hash(stream);
    }

    /// <summary>
    /// The candidate names its scenes and textures from inside the run folder. project.json sits
    /// in the project folder, so those paths get the run folder in front; the files stay put.
    /// </summary>
    private static byte[] MoveToProjectRoot(
        List<FileStream> held, byte[] candidate, string runFolder, string runPath)
    {
        var writer = JsonFieldWriter.Parse(candidate, "project.candidate.json");
        var project = writer.CreateEditableModel();
        foreach (var lod in project["lods"]!.AsArray())
            lod!["source"] = $"{runPath}/{lod["source"]!.GetValue<string>()}";
        foreach (var (name, material) in project["materials"]!.AsObject())
        {
            if (material?["image"] is not JsonValue image) continue;
            string path = image.GetValue<string>();
            string file = DonorRunFiles.Resolve(runFolder, path);
            // The fitter names each texture after its own digest.
            var record = new RecordedFile(
                path, Path.GetFileNameWithoutExtension(file), new FileInfo(file).Length);
            held.Add(DonorRunFiles.OpenVerified(runFolder, record, MaximumImageBytes));
            material["image"] = $"{runPath}/{path}";
        }
        return writer.Prepare(project, "project.json")!.Bytes;
    }
}
