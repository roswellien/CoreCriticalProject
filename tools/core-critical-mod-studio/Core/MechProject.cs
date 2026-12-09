using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>Owns editable JSON while retaining bytes of documents that were not edited.</summary>
public sealed class MechProject
{
    private static readonly JsonSerializerOptions SaveOptions = new() { WriteIndented = true };
    private readonly List<ProjectDocument> documents;

    public string Folder { get; }
    public JsonObject Project { get; }
    public JsonObject? MechSource { get; }
    public JsonObject? Pack { get; }
    public JsonObject Studio { get; }

    private MechProject(string folder)
    {
        Folder = Path.GetFullPath(folder);
        documents = new List<ProjectDocument>();
        Project = Load("project.json", required: true)!;
        if (Project["version"]?.GetValue<int>() != 1 || Project["lods"] is not JsonArray lods
            || lods.Count != 2 || lods.Any(lod => lod is not JsonObject))
            throw new InvalidDataException(
                "project.json must be a version 1 project with two LODs.");
        MechSource = Load(Path.Combine("source", "mech-source.json"));
        Pack = Load(Path.Combine("source", "payload", "pack.json"));
        // A "blender" key in an existing studio.json is deliberately ignored and left
        // byte-for-byte untouched: the Blender path is a per-machine setting
        // (ModStudioSettings), never project data, so a shared project cannot name an
        // executable for import to run.
        Studio = Load("studio.json") ?? new JsonObject
        {
            ["camera"] = new JsonObject(),
            ["layout"] = new JsonObject()
        };
        if (!documents.Any(document => document.Path == Path.Combine(Folder, "studio.json")))
            documents.Add(new ProjectDocument(Path.Combine(Folder, "studio.json"), Studio, null));
    }

    public static MechProject Open(string folder) => new(folder);

    public static MechProject Create(string folder, string templateFolder)
    {
        folder = Path.GetFullPath(folder);
        templateFolder = Path.GetFullPath(templateFolder);
        if (!Directory.Exists(templateFolder))
            throw new DirectoryNotFoundException("The Hatamoto project template is missing.");
        if (Directory.Exists(folder) && Directory.EnumerateFileSystemEntries(folder).Any())
            throw new IOException("Choose an empty folder for the new project.");
        if (folder.Equals(templateFolder, StringComparison.OrdinalIgnoreCase)
            || folder.StartsWith(templateFolder + Path.DirectorySeparatorChar,
                StringComparison.OrdinalIgnoreCase))
            throw new IOException("Create the project outside the template folder.");

        var files = TemplateFiles(templateFolder).ToList();
        bool hasProject = files.Any(file =>
            Path.GetRelativePath(templateFolder, file) == "project.example.json");
        if (!hasProject)
            throw new FileNotFoundException("The template is missing project.example.json.");
        Directory.CreateDirectory(folder);
        foreach (var file in files)
        {
            var relative = Path.GetRelativePath(templateFolder, file);
            var destination = relative == "project.example.json" ? "project.json" : relative;
            var target = Path.Combine(folder, destination);
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            File.Copy(file, target, overwrite: false);
        }
        return Open(folder);
    }

    private static IEnumerable<string> TemplateFiles(string folder)
    {
        // Refuse linked template entries so a packaged template cannot copy unrelated files.
        foreach (var entry in Directory.EnumerateFileSystemEntries(folder))
        {
            var attributes = File.GetAttributes(entry);
            if (attributes.HasFlag(FileAttributes.ReparsePoint))
                throw new IOException("Project templates cannot contain linked files or folders.");
            if (attributes.HasFlag(FileAttributes.Directory))
            {
                foreach (var file in TemplateFiles(entry)) yield return file;
                continue;
            }
            var name = Path.GetFileName(entry);
            if (name.Equals("README.md", StringComparison.OrdinalIgnoreCase)) continue;
            if (name.EndsWith(".example.json", StringComparison.OrdinalIgnoreCase)
                && name != "project.example.json") continue;
            yield return entry;
        }
    }

    public JsonObject Lod(int index)
    {
        if (index is < 0 or > 1) throw new ArgumentOutOfRangeException(nameof(index));
        return (JsonObject)Project["lods"]![index]!;
    }

    // The converter and bridge refuse collection/armature selectors on a non-Blender source,
    // and the HTM-26T template sets a collection on both LODs. Importing a GLB in place of a
    // .blend therefore drops them, or every GLB import into a new project would fail.
    public static void RemoveBlenderSelectorsUnlessBlend(JsonObject lodConfig, string source)
    {
        bool isBlend = Path.GetExtension(source).Equals(".blend",
            StringComparison.OrdinalIgnoreCase);
        if (isBlend) return;
        lodConfig.Remove("collection");
        lodConfig.Remove("armature");
        lodConfig.Remove("armature_world");
    }

    public void Save()
    {
        // Check every document first; an external edit must not be silently overwritten.
        foreach (var document in documents) document.CheckUnchangedOnDisk();
        foreach (var document in documents) document.Save();
    }

    private JsonObject? Load(string relative, bool required = false)
    {
        var path = Path.Combine(Folder, relative);
        if (!File.Exists(path))
        {
            if (required)
                throw new FileNotFoundException("Select a folder containing project.json.", path);
            return null;
        }
        var bytes = File.ReadAllBytes(path);
        var text = Encoding.UTF8.GetString(bytes).TrimStart('\uFEFF');
        var model = JsonNode.Parse(text) as JsonObject
            ?? throw new InvalidDataException($"{relative} must contain a JSON object.");
        documents.Add(new ProjectDocument(path, model, bytes));
        return model;
    }

    private sealed class ProjectDocument(string path, JsonObject model, byte[]? originalBytes)
    {
        public string Path { get; } = path;
        private JsonNode savedModel = model.DeepClone();
        private byte[]? savedBytes = originalBytes;

        public void CheckUnchangedOnDisk()
        {
            bool unchanged = savedBytes is null
                ? !File.Exists(Path)
                : File.Exists(Path) && File.ReadAllBytes(Path).AsSpan().SequenceEqual(savedBytes);
            if (!unchanged)
                throw new IOException($"{Path} changed on disk. Reopen the project before saving.");
        }

        public void Save()
        {
            if (savedBytes is not null && JsonNode.DeepEquals(model, savedModel)) return;
            var bytes = Encoding.UTF8.GetBytes(model.ToJsonString(SaveOptions) + "\n");
            var temporary = Path + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try
            {
                File.WriteAllBytes(temporary, bytes);
                if (File.Exists(Path)) File.Replace(temporary, Path, null);
                else File.Move(temporary, Path);
                savedBytes = bytes;
                savedModel = model.DeepClone();
            }
            finally
            {
                if (File.Exists(temporary)) File.Delete(temporary);
            }
        }
    }
}
