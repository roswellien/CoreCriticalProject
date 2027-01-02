using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// A group of faces that one bone moves. Name is the fitter's own; Label is for people, such as
/// "Left calf 2". Geometry is in the viewport's frame.
/// </summary>
public sealed record DonorFitPart(
    string Name, string Bone, int Triangles, MeshGeometry3D Geometry, string Label = "");

/// <summary>Where a bone turns, and the bone it hangs from.</summary>
public sealed record DonorFitJoint(string Bone, string? Parent, Vector3 Position);

/// <summary>One level of detail, with the MW3 mech it is compared with.</summary>
public sealed record DonorFitLod(IReadOnlyList<DonorFitPart> Parts, MeshGeometry3D MotionDonor);

/// <summary>How tall a mech stands: its body, and with antennas and other thin parts.</summary>
public sealed record DonorFitHeights(double Body, double Full);

/// <summary>A finished fit that the person can look at and confirm.</summary>
public sealed record DonorFitRun(
    string Id,
    string ReportSha256,
    string MotionDonor,
    DonorFitHeights Heights,
    DonorFitHeights MotionDonorHeights,
    double HeightError,
    int SourceTriangles,
    IReadOnlyList<DonorFitLod> Lods,
    IReadOnlyList<DonorFitJoint> Joints,
    IReadOnlyList<string> Warnings,
    IReadOnlyList<string> Notes,
    bool HasCockpit,
    DonorStepRates? StepRates)
{
    public string RelativePath => $"{DonorFitFlow.FitFolder}/{Id}";

    public string FormatReport()
    {
        string mech = "MW3 " + BoneNames.Capitalise(MotionDonor);
        var lines = new List<string>
        {
            $"Fit {Id}, moved like the {mech}",
            "",
            $"Body height: {Heights.Body:0.00} ({mech}: {MotionDonorHeights.Body:0.00})",
            $"With antennas and other thin parts: {Heights.Full:0.00} "
                + $"({mech}: {MotionDonorHeights.Full:0.00})",
            $"Height lost by simplifying: {HeightError:P2} at most",
            $"Imported model: {SourceTriangles:N0} triangles",
        };
        string[] distances = ["Close up", "Far away"];
        for (int lod = 0; lod < Lods.Count; lod++)
        {
            int triangles = Lods[lod].Parts.Sum(part => part.Triangles);
            lines.Add(
                $"{distances[lod]}: {triangles:N0} triangles in {Lods[lod].Parts.Count} parts");
        }
        lines.Add($"Joints: {Joints.Count}");
        lines.Add($"Cockpit: {(HasCockpit ? "fitted" : "none in the import")}");
        AddList(lines, "Warnings", Warnings);
        if (Warnings.Count == 0) lines.AddRange(["", "No warnings."]);
        AddList(lines, "Notes", Notes);
        return string.Join("\n", lines);
    }

    private static void AddList(List<string> lines, string heading, IReadOnlyList<string> items)
    {
        if (items.Count == 0) return;
        lines.AddRange(["", $"{heading} ({items.Count})"]);
        foreach (string item in items) lines.Add("• " + item);
    }
}

/// <summary>Turns a run folder written by the fitter into something the window can show.</summary>
internal static class DonorFitView
{
    public const string ReportName = "fit-report.json";

    public static DonorFitRun Read(string projectFolder, string runId)
    {
        var runFolder = DonorRunFiles.Resolve(projectFolder, $"{DonorFitFlow.FitFolder}/{runId}");
        var reportBytes = ReadReport(runFolder);
        var report = DonorRunFiles.ParseObject(reportBytes, ReportName);
        if (report["version"]?.GetValue<int>() != 1 || report["run"]?.GetValue<string>() != runId)
            throw new InvalidDataException(
                "The fit report belongs to another run. Press Fit again.");

        var candidateBytes = DonorRunFiles.ReadVerified(runFolder,
            RecordedFile.Read(report["candidate"], "fitted project"),
                DonorRunFiles.MaximumJsonBytes);
        var candidate = DonorRunFiles.ParseObject(candidateBytes, "project.candidate.json");

        var summaryRecord = RecordedFile.Read(report["inputs"]?["summary"], "MW3 mech");
        var summaryBytes = DonorRunFiles.ReadVerified(
            projectFolder, summaryRecord, DonorRunFiles.MaximumJsonBytes);
        var summary = DonorRunFiles.ParseObject(summaryBytes, "stock-summary.json");
        var readFolder = Path.GetDirectoryName(
            DonorRunFiles.Resolve(projectFolder, summaryRecord.Path))!;
        var stand = ReadRecorded(readFolder, summary["motions"]?["stand"], "standing pose");

        var lods = new List<DonorFitLod>();
        for (int lod = 0; lod < 2; lod++)
        {
            var sceneBytes = DonorRunFiles.ReadVerified(runFolder,
                RecordedFile.Read(report["lods"]?[lod], DescribeLod(lod)), SceneFile.MaximumBytes);
            var controller = ReadRecorded(readFolder, summary["controllers"]?[lod], "MW3 skeleton");
            lods.Add(new DonorFitLod(
                ReadParts(SceneFile.Read(sceneBytes), report["preview"]?[lod]?["parts"], candidate),
                Mw3StandingMech.Build(controller, stand)));
        }

        LabelParts(lods);
        return new DonorFitRun(runId, DonorRunFiles.Hash(reportBytes),
            candidate["motion_donor"]!.GetValue<string>(),
            new DonorFitHeights(report["body_height"]!.GetValue<double>(),
                report["height"]!.GetValue<double>()),
            new DonorFitHeights(report["donor_body_height"]!.GetValue<double>(),
                candidate["donor_height"]!.GetValue<double>()),
            report["height_error"]!.GetValue<double>(),
            report["counts"]!["source_triangles"]!.GetValue<int>(), lods,
            ReadJoints(report["preview"]?[0]?["joints"], candidate),
            ReadTexts(report["warnings"]), ReadTexts(report["notes"]),
            report["cockpit"] is JsonObject,
            report["gaits"] is null
                ? null
                : DonorStepRates.Read(ReadRecorded(runFolder, report["gaits"], "gait report")));
    }

    public static string DescribeLod(int lod) => lod == 0 ? "close-up model" : "far-away model";

    public static byte[] ReadReport(string runFolder)
    {
        var path = DonorRunFiles.Resolve(runFolder, ReportName);
        if (!File.Exists(path))
            throw new FileNotFoundException("The fit report is missing. Press Fit again.", path);
        if (new FileInfo(path).Length > DonorRunFiles.MaximumJsonBytes)
            throw new InvalidDataException("The fit report is too large.");
        return File.ReadAllBytes(path);
    }

    private static JsonObject ReadRecorded(string folder, JsonNode? record, string label) =>
        DonorRunFiles.ParseObject(DonorRunFiles.ReadVerified(
            folder, RecordedFile.Read(record, label), DonorRunFiles.MaximumJsonBytes), label);

    private static List<DonorFitPart> ReadParts(
        SceneFile scene, JsonNode? preview, JsonObject candidate)
    {
        // The same frame the mech page uses, so the mech looks the same after Confirm.
        var frame = ViewFrame.FromNormalization(candidate["normalization"]);
        var parts = new List<DonorFitPart>();
        // A part with several materials is stored as one object per material.
        foreach (var objects in scene.Objects.GroupBy(item => item.Name))
        {
            string bone = preview?[objects.Key]?["owner"]?.GetValue<string>()
                ?? throw new InvalidDataException(
                    $"The fit report has no bone for {objects.Key}. Press Fit again.");
            var geometry =
                new MeshGeometry3D { Positions = new(), Normals = new(), Indices = new() };
            foreach (var vertex in objects.SelectMany(item => item.Vertices))
            {
                geometry.Indices.Add(geometry.Positions.Count);
                geometry.Positions.Add(frame.Position(ToVector(vertex.Position)));
                geometry.Normals.Add(frame.Normal(ToVector(vertex.Normal)));
            }
            parts.Add(new DonorFitPart(objects.Key, bone, geometry.Positions.Count / 3, geometry));
        }
        return parts;
    }

    /// <summary>
    /// Names every part after its bone, and numbers them when a bone has several. The largest is
    /// number 1, and a part has the same number close up and far away.
    /// </summary>
    private static void LabelParts(List<DonorFitLod> lods)
    {
        var labels = new Dictionary<string, string>();
        var parts = lods.SelectMany(lod => lod.Parts).DistinctBy(part => part.Name);
        foreach (var bone in parts.GroupBy(part => part.Bone))
        {
            var ordered = bone.OrderByDescending(part => part.Triangles)
                .ThenBy(part => part.Name, StringComparer.Ordinal).ToList();
            string name = BoneNames.Describe(bone.Key);
            for (int index = 0; index < ordered.Count; index++)
                labels[ordered[index].Name] =
                    ordered.Count == 1 ? name : $"{name} {index + 1}";
        }
        for (int lod = 0; lod < lods.Count; lod++)
            lods[lod] = lods[lod] with
            {
                Parts = lods[lod].Parts
                    .Select(part => part with { Label = labels[part.Name] }).ToList()
            };
    }

    private static List<string> ReadTexts(JsonNode? list) =>
        list!.AsArray().Select(text => text!.GetValue<string>()).ToList();

    private static List<DonorFitJoint> ReadJoints(JsonNode? preview, JsonObject candidate)
    {
        var frame = ViewFrame.FromNormalization(candidate["normalization"]);
        var bones = candidate["rig"]!["bones"]!.AsArray();
        var joints = new List<DonorFitJoint>();
        foreach (var bone in bones)
        {
            string name = bone!["name"]!.GetValue<string>();
            int parent = bone["parent"]!.GetValue<int>();
            var position = preview?[name]?["position"] as JsonArray
                ?? throw new InvalidDataException(
                    $"The fit report has no joint for {name}. Press Fit again.");
            joints.Add(new DonorFitJoint(name,
                parent < 0 ? null : bones[parent]!["name"]!.GetValue<string>(),
                frame.Position(
                    ToVector(position.Select(value => value!.GetValue<float>()).ToArray()))));
        }
        return joints;
    }

    private static Vector3 ToVector(float[] values) => new(values[0], values[1], values[2]);
}
