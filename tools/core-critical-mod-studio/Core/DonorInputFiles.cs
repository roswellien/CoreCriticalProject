using System.IO;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// The files that an import or an MW3 mech consists of. Their own documents only name them, so
/// an unchanged document doesn't prove that the files behind it are unchanged.
/// </summary>
internal static class DonorInputFiles
{
    public static IReadOnlyList<RecordedFile> OfImport(string importFolder, JsonObject import)
    {
        var files = new List<RecordedFile> { RecordedFile.Read(import["exterior"], "imported model") };
        if (import["skeleton"] is not null)
            files.Add(RecordedFile.Read(import["skeleton"], "imported skeleton"));
        if (import["cockpit"] is not null)
            files.Add(RecordedFile.Read(import["cockpit"], "imported cockpit"));
        if (import["textures"] is JsonObject textures)
            foreach (var (name, texture) in textures)
                files.Add(ReadWithoutLength(importFolder, texture, $"texture {name}"));
        return files;
    }

    public static IReadOnlyList<RecordedFile> OfMotionDonor(JsonObject summary)
    {
        var files = new List<RecordedFile> { RecordedFile.Read(summary["definition"], "MW3 mech") };
        foreach (var controller in summary["controllers"]!.AsArray())
            files.Add(RecordedFile.Read(controller, "MW3 skeleton"));
        foreach (var (name, motion) in summary["motions"]!.AsObject())
            files.Add(RecordedFile.Read(motion, $"MW3 {name} movement"));
        return files;
    }

    /// <summary>Some records hold no length. The digest alone still shows every change.</summary>
    public static RecordedFile ReadWithoutLength(string folder, JsonNode? node, string label)
    {
        if (node?["path"] is not JsonValue path || node["sha256"] is not JsonValue digest)
            throw new InvalidDataException($"The {label} record is damaged. Press Fit again.");
        string name = path.GetValue<string>();
        string file = DonorRunFiles.Resolve(folder, name);
        // Whoever opens a missing file says so.
        long length = File.Exists(file) ? new FileInfo(file).Length : 0;
        return new RecordedFile(name, digest.GetValue<string>(), length);
    }
}
