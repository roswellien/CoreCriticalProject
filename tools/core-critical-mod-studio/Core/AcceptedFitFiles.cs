using System.IO;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// The confirmed files that a project still uses. They are compared with the fit that the person
/// saw and accepted, and stay open, so that Convert reads exactly those.
/// </summary>
internal sealed class AcceptedFitFiles : IDisposable
{
    private readonly List<FileStream> held = [];

    private AcceptedFitFiles() { }

    /// <param name="fit">fit.json, or null for a project that was never fitted.</param>
    /// <param name="project">project.json as it is saved.</param>
    public static AcceptedFitFiles Hold(string projectFolder, JsonObject? fit, JsonObject project)
    {
        var files = new AcceptedFitFiles();
        if (fit?["accepted"] is not JsonObject accepted) return files;
        try
        {
            files.HoldUsed(projectFolder, accepted, project);
            return files;
        }
        catch { files.Dispose(); throw; }
    }

    public void Dispose()
    {
        foreach (var stream in held) stream.Dispose();
    }

    private void HoldUsed(string projectFolder, JsonObject accepted, JsonObject project)
    {
        string run = accepted["run"]!.GetValue<string>();
        string runFolder = DonorRunFiles.Resolve(projectFolder, run);
        var sources = UsedFrom(run, (project["lods"] as JsonArray)?.Select(lod => lod?["source"]));
        var images = UsedFrom(
            run, (project["materials"] as JsonObject)?.Select(material => material.Value?["image"]));
        // Someone may have replaced every fitted file with their own since.
        if (sources.Count == 0 && images.Count == 0) return;

        var reportBytes = ReadReport(runFolder, run);
        if (DonorRunFiles.Hash(reportBytes) != accepted["report_sha256"]!.GetValue<string>())
            throw Changed($"{run}/{DonorFitView.ReportName}");
        var report = DonorRunFiles.ParseObject(reportBytes, DonorFitView.ReportName);
        var scenes = report["lods"]!.AsArray()
            .Select((record, lod) => RecordedFile.Read(record, DonorFitView.DescribeLod(lod)))
            .ToDictionary(record => record.Path);
        foreach (string source in sources)
            HoldOne(runFolder, run, source, scenes.GetValueOrDefault(source));
        foreach (string image in images)
        {
            // The fitter names each texture after its own digest.
            var digest = new JsonObject
            {
                ["path"] = image, ["sha256"] = Path.GetFileNameWithoutExtension(image)
            };
            HoldOne(runFolder, run, image,
                DonorInputFiles.ReadWithoutLength(runFolder, digest, "texture"));
        }
    }

    /// <summary>The paths that lie in the run, as the run itself names them.</summary>
    private static List<string> UsedFrom(string run, IEnumerable<JsonNode?>? paths) =>
        (paths ?? []).OfType<JsonValue>()
            .Select(value => value.TryGetValue<string>(out var path) ? path : "")
            .Where(path => path.StartsWith(run + "/", StringComparison.Ordinal))
            .Select(path => path[(run.Length + 1)..]).Distinct().ToList();

    private static byte[] ReadReport(string runFolder, string run)
    {
        try { return DonorFitView.ReadReport(runFolder); }
        catch (FileNotFoundException) { throw Changed($"{run}/{DonorFitView.ReportName}"); }
    }

    private void HoldOne(string runFolder, string run, string path, RecordedFile? record)
    {
        if (record is null) throw Changed($"{run}/{path}");
        try { held.Add(DonorRunFiles.OpenVerified(runFolder, record, SceneFile.MaximumBytes)); }
        catch (Exception error) when (error is FileNotFoundException or InvalidDataException)
        {
            throw Changed($"{run}/{path}");
        }
    }

    // A confirmed project can't be fitted again, so this names the two ways that work.
    private static InvalidDataException Changed(string path) => new(
        $"{path} belongs to the fit that you confirmed, but it was changed or deleted since. "
        + "Put the original file back, or import the model into a new project and fit it again.");
}
