using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;

namespace CoreCriticalModStudio.Core;

/// <summary>A group of faces that one bone moves. Geometry is in the viewport's frame.</summary>
public sealed record DonorFitPart(string Name, string Bone, int Triangles, MeshGeometry3D Geometry);

/// <summary>Where a bone turns, and the bone it hangs from.</summary>
public sealed record DonorFitJoint(string Bone, string? Parent, Vector3 Position);

/// <summary>One level of detail, with the MW3 mech it is compared with.</summary>
public sealed record DonorFitLod(IReadOnlyList<DonorFitPart> Parts, MeshGeometry3D MotionDonor);

/// <summary>A finished fit that the person can look at and confirm.</summary>
public sealed record DonorFitRun(
    string Id,
    string ReportSha256,
    string MotionDonor,
    double Height,
    double MotionDonorHeight,
    double HeightError,
    int SourceTriangles,
    IReadOnlyList<DonorFitLod> Lods,
    IReadOnlyList<DonorFitJoint> Joints,
    IReadOnlyList<string> Warnings,
    bool HasCockpit)
{
    public string RelativePath => $"{DonorFitFlow.FitFolder}/{Id}";

    public string FormatReport()
    {
        var lines = new List<string>
        {
            $"Fit {Id}, moved like the MW3 {MotionDonor}",
            "",
            $"Height: {Height:0.00} units (the {MotionDonor} stands {MotionDonorHeight:0.00})",
            $"Largest height error: {HeightError:P2}",
            $"Imported model: {SourceTriangles:N0} triangles",
        };
        for (int lod = 0; lod < Lods.Count; lod++)
        {
            string use = lod == 0 ? "close up" : "far away";
            int triangles = Lods[lod].Parts.Sum(part => part.Triangles);
            int parts = Lods[lod].Parts.Count;
            lines.Add($"LOD {lod} ({use}): {triangles:N0} triangles in {parts} parts");
        }
        lines.Add($"Joints: {Joints.Count}");
        lines.Add($"Cockpit: {(HasCockpit ? "fitted" : "none in the import")}");
        lines.Add("");
        const string movementNote = "Movement note: ";
        var notes = Warnings.Where(warning => warning.StartsWith(movementNote,
            StringComparison.Ordinal)).ToList();
        var warnings = Warnings.Where(warning => !warning.StartsWith(movementNote,
            StringComparison.Ordinal)).ToList();
        if (notes.Count != 0)
        {
            lines.Add("Notes:");
            foreach (string note in notes) lines.Add("• " + note[movementNote.Length..]);
            lines.Add("");
        }
        if (warnings.Count == 0) lines.Add("No warnings.");
        else
        {
            lines.Add($"Fit and movement checks ({warnings.Count}):");
            foreach (string warning in warnings) lines.Add("• " + warning);
        }
        return string.Join("\n", lines);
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
                RecordedFile.Read(report["lods"]?[lod], $"LOD {lod}"), SceneFile.MaximumBytes);
            var controller = ReadRecorded(readFolder, summary["controllers"]?[lod], "MW3 skeleton");
            lods.Add(new DonorFitLod(
                ReadParts(SceneFile.Read(sceneBytes), report["preview"]?[lod]?["parts"], candidate),
                Mw3StandingMech.Build(controller, stand)));
        }

        return new DonorFitRun(runId, DonorRunFiles.Hash(reportBytes),
            candidate["motion_donor"]!.GetValue<string>(),
            report["height"]!.GetValue<double>(), candidate["donor_height"]!.GetValue<double>(),
            report["height_error"]!.GetValue<double>(),
            report["counts"]!["source_triangles"]!.GetValue<int>(), lods,
            ReadJoints(report["preview"]?[0]?["joints"], candidate),
            report["warnings"]!.AsArray().Select(warning => warning!.GetValue<string>()).ToList(),
            report["cockpit"] is JsonObject);
    }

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
