using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>Owns editable JSON while preserving untouched bytes across saves.</summary>
public sealed class MechProject
{
    private readonly List<ProjectDocument> documents;
    private readonly ProjectDocument studioDocument;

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
        var studioPath = Path.Combine(Folder, "studio.json");
        var existingStudio = documents.FirstOrDefault(document => document.Path == studioPath);
        if (existingStudio is null)
        {
            existingStudio = new ProjectDocument(studioPath, "studio.json", Studio, snapshot: null);
            documents.Add(existingStudio);
        }
        studioDocument = existingStudio;
    }

    public static MechProject Open(string folder, string? installRoot = null)
    {
        RequireOutsideInstall(folder, installRoot);
        return new(folder);
    }

    private static void RequireOutsideInstall(string folder, string? installRoot)
    {
        PackLibrary.RequireOrdinaryPath(folder);
        if (installRoot is null)
        {
            var application = new DirectoryInfo(AppContext.BaseDirectory);
            if (application.Name.Equals("ModStudio", StringComparison.OrdinalIgnoreCase))
                installRoot = application.Parent!.FullName;
            else
            {
                // The checkout is the source-mode install root, so project writes stay outside it.
                for (var ancestor = application; ancestor is not null; ancestor = ancestor.Parent)
                    if (File.Exists(Path.Combine(ancestor.FullName, "games", "mw3", "mod-tools",
                        "studio_bridge.py")))
                    {
                        installRoot = ancestor.FullName;
                        break;
                    }
                installRoot ??= application.FullName;
            }
        }
        PackLibrary.RequireOrdinaryPath(installRoot);
        var projectFolder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        var applicationRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(installRoot));
        PackLibrary.RequireOrdinaryPath(projectFolder);
        PackLibrary.RequireOrdinaryPath(applicationRoot);
        if (PackLibrary.IsAtOrInside(projectFolder, applicationRoot))
            throw new IOException("Choose a project folder outside the launcher install.");
        try { ExportSource.RequireUnlinkedPath(projectFolder, allowMissing: true); }
        catch (IOException error)
        {
            throw new IOException(
                "Choose a project folder outside the launcher install without linked folders.", error);
        }
    }

    public static MechProject Create(string folder, string templateFolder, string? installRoot = null)
    {
        RequireOutsideInstall(folder, installRoot);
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
        return Open(folder, installRoot);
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

    /// <summary>The four top-level converter fields Mod Studio edits.</summary>
    public static readonly IReadOnlyList<string> EditableFields =
        ["model", "motion_donor", "target_height", "donor_height"];

    // Schema identifier (mech-model-project-v1.schema.json): a lowercase letter followed by
    // up to 14 lowercase letters, digits or underscores.
    private static readonly Regex IdentifierPattern =
        new("^[a-z][a-z0-9_]{0,14}$", RegexOptions.Compiled);

    public void SetModel(string model) => SetIdentifierField("model", model);

    public void SetMotionDonor(string motionDonor) =>
        SetIdentifierField("motion_donor", motionDonor);

    public void SetTargetHeight(double height) => SetPositiveNumberField("target_height", height);

    public void SetDonorHeight(double height) => SetPositiveNumberField("donor_height", height);

    private void SetIdentifierField(string field, string value)
    {
        if (!IdentifierPattern.IsMatch(value))
            throw new ArgumentException(
                $"{field} must match ^[a-z][a-z0-9_]{{0,14}}$ (schema identifier).", nameof(value));
        // Save commits every editor on each Save and Convert. Keep the parsed token when the
        // value is unchanged, so an unedited field keeps its original spelling on disk.
        bool unchanged = Project[field] is JsonValue existing
            && existing.TryGetValue<string>(out var current) && current == value;
        if (!unchanged) Project[field] = value;
    }

    private void SetPositiveNumberField(string field, double value)
    {
        if (!double.IsFinite(value) || value <= 0)
            throw new ArgumentOutOfRangeException(nameof(value),
                $"{field} must be a positive finite number (schema exclusiveMinimum 0).");
        // An equal number may be spelled differently on disk (13.0, 1.25e1); writing the
        // double back would respell it although the user changed nothing.
        bool unchanged = Project[field] is JsonValue existing
            && existing.GetValueKind() == JsonValueKind.Number
            && existing.TryGetValue<double>(out var current) && current == value;
        if (!unchanged) Project[field] = value;
    }

    /// <summary>
    /// The bone names a picker may offer: exactly this project's own rig.bones[].name
    /// entries, so an authored extra bone is a valid choice. The converter's
    /// mandatory-bone list stays in the converter; C# must not duplicate it.
    /// </summary>
    public IReadOnlyList<string> BoneNames()
    {
        if (Project["rig"] is not JsonObject rig || rig["bones"] is not JsonArray bones)
            throw new InvalidDataException(
                "project.json has no rig.bones array; fit the rig before assigning bones.");
        var names = new List<string>(bones.Count);
        foreach (var bone in bones)
        {
            if (bone?["name"] is JsonValue value
                && value.TryGetValue<string>(out var name)
                && name is { Length: > 0 })
                names.Add(name);
        }
        return names;
    }

    /// <summary>
    /// Assigns a rigid bone to one object of one LOD. The bone must be one of this
    /// project's rig.bones[].name entries. An existing part keeps its visibility and its
    /// groups mapping; replacing groups needs <see cref="ReplaceGroupsWithBone"/>.
    /// </summary>
    public BoneAssignment AssignBone(int lod, string objectName, string boneName) =>
        AssignBoneCore(lod, objectName, boneName, replaceGroups: false);

    /// <summary>
    /// Replaces an object's vertex-group mapping with a rigid bone: removes groups and
    /// writes bone together in one edit, keeping any existing visibility.
    /// </summary>
    public BoneAssignment ReplaceGroupsWithBone(int lod, string objectName, string boneName) =>
        AssignBoneCore(lod, objectName, boneName, replaceGroups: true);

    private BoneAssignment AssignBoneCore(
        int lod, string objectName, string boneName, bool replaceGroups)
    {
        if (string.IsNullOrWhiteSpace(objectName))
            throw new ArgumentException("The object name must not be empty.", nameof(objectName));
        var bones = BoneNames();
        if (!bones.Contains(boneName))
            throw new ArgumentException(
                $"'{boneName}' is not one of this project's rig bones: {string.Join(", ", bones)}.",
                nameof(boneName));
        var lodConfig = Lod(lod);
        if (lodConfig["parts"] is not JsonObject parts)
            throw new InvalidDataException($"lods[{lod}] has no parts object to assign into.");
        var part = parts[objectName] as JsonObject;
        if (part is not null && part["groups"] is not null && !replaceGroups)
            throw new InvalidOperationException(
                $"{objectName} on LOD {lod} is mapped with groups; replace that mapping explicitly "
                + "with ReplaceGroupsWithBone.");
        bool created = part is null;
        part ??= new JsonObject();
        if (replaceGroups) part.Remove("groups");
        // Visibility is preserved untouched when present. A new part stays bone-only on
        // purpose: only the modder can author which controls/emitters own its visibility,
        // so the app never infers visibility, controls, emitters or rig data.
        part["bone"] = boneName;
        if (created) parts[objectName] = part;
        return new BoneAssignment(lod, objectName, boneName, created, part["visibility"] is null);
    }

    /// <summary>Outcome of a bone assignment, including the note for incomplete parts.</summary>
    public sealed record BoneAssignment(
        int Lod, string ObjectName, string BoneName, bool CreatedPart, bool NeedsVisibility)
    {
        /// <summary>
        /// User-facing note; a part without visibility must visibly say it is still required.
        /// </summary>
        public string Note => NeedsVisibility
            ? $"{ObjectName} on LOD {Lod} maps to {BoneName}; hand-author its \"visibility\" in "
                + "project.json — the converter requires it."
            : $"{ObjectName} on LOD {Lod} now maps to {BoneName}.";
    }

    /// <summary>Rewrites platform separators as '/', the separator the project uses.</summary>
    public static string NormalizeSourceSeparators(string path) => path.Replace('\\', '/');

    /// <summary>The project-relative, '/'-separated form of an imported source path.</summary>
    public static string SourcePathForProject(string projectFolder, string absoluteSource) =>
        NormalizeSourceSeparators(Path.GetRelativePath(
            Path.GetFullPath(projectFolder), Path.GetFullPath(absoluteSource)));

    /// <summary>
    /// Persists a successful import: the LOD source becomes the project-relative
    /// '/'-separated path, and Blender-only selectors drop for a non-.blend source.
    /// </summary>
    public void SetSource(int lod, string absoluteSource)
    {
        Lod(lod)["source"] = SourcePathForProject(Folder, absoluteSource);
        RemoveBlenderSelectorsUnlessBlend(Lod(lod), absoluteSource);
    }

    /// <summary>
    /// Builds the temporary project the bridge inspects: a copy whose LOD source is the
    /// absolute selected path. The editable model is never modified here, so a failed
    /// inspection leaves the project unchanged.
    /// </summary>
    public JsonObject CreateInspectionSnapshot(int lod, string absoluteSource, bool newImport)
    {
        var snapshot = (JsonObject)Project.DeepClone();
        var snapshotLod = (JsonObject)snapshot["lods"]![lod]!;
        snapshotLod["source"] = Path.GetFullPath(absoluteSource);
        if (newImport) RemoveBlenderSelectorsUnlessBlend(snapshotLod, absoluteSource);
        return snapshot;
    }

    public void Save()
    {
        // Check every document on disk and prepare every candidate before writing any file,
        // so an external edit or unsupported structural change in a later document cannot
        // leave an earlier document partially written.
        foreach (var document in documents) document.CheckUnchangedOnDisk();

        var prepared = new List<(ProjectDocument Document, JsonFieldWriter Candidate)>();
        foreach (var document in documents)
        {
            var candidate = document.PrepareSave();
            if (candidate is not null)
                prepared.Add((document, candidate));
        }

        foreach (var (document, candidate) in prepared)
            document.WritePrepared(candidate);
    }

    /// <summary>
    /// Saves only studio.json using the same external-edit check and atomic replace as
    /// <see cref="Save"/>, refreshing its snapshot without checking or touching project.json.
    /// </summary>
    public void SaveStudio()
    {
        studioDocument.CheckUnchangedOnDisk();
        var candidate = studioDocument.PrepareSave();
        if (candidate is not null)
            studioDocument.WritePrepared(candidate);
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
        var snapshot = JsonFieldWriter.Parse(bytes, relative);
        var model = snapshot.CreateEditableModel();
        documents.Add(new ProjectDocument(path, relative, model, snapshot));
        return model;
    }

    private sealed class ProjectDocument(
        string path,
        string relativePath,
        JsonObject model,
        JsonFieldWriter? snapshot)
    {
        public string Path { get; } = path;
        // Holds the immutable on-disk bytes, spans and baseline model; null until a new
        // studio.json is written for the first time.
        private JsonFieldWriter? savedSnapshot = snapshot;

        public void CheckUnchangedOnDisk()
        {
            bool unchanged = savedSnapshot is null
                ? !File.Exists(Path)
                : File.Exists(Path) && savedSnapshot.Matches(File.ReadAllBytes(Path));
            if (!unchanged)
                throw new IOException($"{Path} changed on disk. Reopen the project before saving.");
        }

        public JsonFieldWriter? PrepareSave()
        {
            if (savedSnapshot is null)
                return JsonFieldWriter.CreateNew(model, relativePath);
            return savedSnapshot.Prepare(model, relativePath);
        }

        public void WritePrepared(JsonFieldWriter candidate)
        {
            var temporary = Path + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try
            {
                candidate.WriteTo(temporary);
                if (File.Exists(Path)) File.Replace(temporary, Path, null);
                else File.Move(temporary, Path);
                savedSnapshot = candidate;
            }
            finally
            {
                if (File.Exists(temporary)) File.Delete(temporary);
            }
        }
    }
}
