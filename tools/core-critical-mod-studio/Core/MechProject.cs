using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

/// <summary>Owns editable JSON while preserving untouched bytes across saves.</summary>
public sealed partial class MechProject : StudioProject
{
    private readonly List<ProjectDocument> documents;
    private readonly ProjectDocument studioDocument;
    private bool pendingDirty;

    public override ProjectKind Kind => ProjectKind.Mech;
    public override bool IsDirty
    {
        get => pendingDirty || HasUnsavedDocumentChanges();
        set => pendingDirty = value;
    }

    public JsonObject Project { get; }
    public JsonObject? MechSource { get; }
    public JsonObject? Pack { get; }
    public JsonObject Studio { get; }

    private MechProject(
        ProjectFileAccess.PinnedDirectory pinnedFolder,
        ProjectFileAccess.FileAccessHooks? hooks = null)
        : base(pinnedFolder.FullPath)
    {
        documents = new List<ProjectDocument>();
        MechSource = Load(pinnedFolder, ["source"], "mech-source.json", required: false, hooks);
        Pack = Load(pinnedFolder, ["source", "payload"], "pack.json", required: false, hooks);
        // A "blender" key in an existing studio.json is deliberately ignored and left
        // byte-for-byte untouched: the Blender path is a per-machine setting
        // (ModStudioSettings), never project data, so a shared project cannot name an
        // executable for import to run.
        Studio = Load(pinnedFolder, [], "studio.json", required: false, hooks) ?? new JsonObject
        {
            ["camera"] = new JsonObject(),
            ["layout"] = new JsonObject()
        };
        State = DonorProjectStateReader.Read(Studio);
        Fit = Load(pinnedFolder, [], "fit.json", required: IsPending, hooks);
        Loadout = Load(pinnedFolder, [], "loadout.json", required: IsPending, hooks);
        NormalMaps = Load(pinnedFolder, [], "normal-maps.json", required: false, hooks);
        if (IsPending)
        {
            ValidatePendingFit(Fit!);
            DonorLoadout.Validate(Loadout!);
            // Pending editor values live in fit.json; this is never a converter document.
            Project = Fit!;
        }
        else
        {
            if (Fit is not null && Studio["state"] is not null) ValidateAcceptedFit(Fit);
            Project = Load(pinnedFolder, [], "project.json", required: true, hooks)!;
            if (!IsMechProjectDocument(Project))
                throw new InvalidDataException(
                    "project.json must be a version 1 project with two LODs.");
        }
        var studioPath = Path.Combine(Folder, "studio.json");
        var existingStudio = documents.FirstOrDefault(document => document.Path == studioPath);
        if (existingStudio is null)
        {
            existingStudio = new ProjectDocument(studioPath, "studio.json", Studio, snapshot: null);
            documents.Add(existingStudio);
        }
        studioDocument = existingStudio;
    }

    public static new MechProject Open(string folder, string? installRoot = null) =>
        OpenInternal(folder, installRoot, hooks: null);

    internal static MechProject OpenInternal(
        string folder, string? installRoot, ProjectFileAccess.FileAccessHooks? hooks)
    {
        RequireOutsideInstall(folder, installRoot);
        var fullFolder = Path.GetFullPath(folder);
        using var pinnedFolder = ProjectFileAccess.PinDirectory(fullFolder, hooks);
        var kind = DetectPinned(pinnedFolder, hooks);
        if (kind != ProjectKind.Mech)
        {
            throw new InvalidDataException(
                $"Expected a mech project, but found a {kind.ToString().ToLowerInvariant()} "
                + "project.");
        }
        return OpenDetected(pinnedFolder, hooks);
    }

    internal static MechProject OpenDetected(
        ProjectFileAccess.PinnedDirectory pinnedFolder,
        ProjectFileAccess.FileAccessHooks? hooks = null) => new(pinnedFolder, hooks);

    public static MechProject Create(string folder, string templateFolder, string? installRoot = null) =>
        CreateInternal(folder, templateFolder, installRoot, hooks: null);

    internal static MechProject CreateInternal(
        string folder,
        string templateFolder,
        string? installRoot,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        RequireOutsideInstall(folder, installRoot);
        folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        templateFolder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(templateFolder));
        if (folder.Equals(templateFolder, StringComparison.OrdinalIgnoreCase)
            || folder.StartsWith(templateFolder + Path.DirectorySeparatorChar,
                StringComparison.OrdinalIgnoreCase))
            throw new IOException("Create the project outside the template folder.");

        ProjectFileAccess.PinnedDirectory pinnedTemplate;
        try
        {
            pinnedTemplate = ProjectFileAccess.PinDirectory(templateFolder, hooks);
        }
        catch (DirectoryNotFoundException)
        {
            throw new DirectoryNotFoundException("The Hatamoto project template is missing.");
        }

        using (pinnedTemplate)
        using (var destPrefix = ProjectFileAccess.PinExistingPrefix(folder, hooks))
        {
            if (destPrefix.TargetExists
                && !ProjectFileAccess.IsDirectoryEmpty(destPrefix.ExistingAncestor))
                throw new IOException("Choose an empty folder for the new project.");

            var entries = new List<TemplateEntry>();
            ReadTemplateEntries(pinnedTemplate, [], entries, hooks);
            ValidateAndPrepareTemplateEntries(entries);

            using var createdTarget = destPrefix.TargetExists
                ? null
                : ProjectFileAccess.CreateAndPinRelativeDirectory(
                    destPrefix.ExistingAncestor, destPrefix.MissingSegments,
                    allowExistingIntermediate: true, allowExistingLeaf: false, hooks);
            var pinnedTarget = createdTarget ?? destPrefix.ExistingAncestor;
            if (destPrefix.TargetExists && !ProjectFileAccess.IsDirectoryEmpty(pinnedTarget))
                throw new IOException("Choose an empty folder for the new project.");

            var subdirMap = new Dictionary<string, ProjectFileAccess.PinnedDirectory>(
                StringComparer.OrdinalIgnoreCase);
            var ownedSubdirs = new List<ProjectFileAccess.PinnedDirectory>();
            try
            {
                foreach (var entry in entries)
                {
                    var destDir = EnsurePinnedSubdirectory(
                        pinnedTarget, entry.DirectorySegments, subdirMap, ownedSubdirs, hooks);
                    ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
                        destDir, entry.DestinationLeafName, entry.Bytes,
                        expectedContentMatcher: null, expectExisting: false, hooks);
                }

                var kind = DetectPinned(pinnedTarget, hooks);
                if (kind != ProjectKind.Mech)
                {
                    throw new InvalidDataException(
                        $"Expected a mech project, but found a {kind.ToString().ToLowerInvariant()} "
                        + "project.");
                }
                return OpenDetected(pinnedTarget, hooks);
            }
            finally
            {
                for (int i = ownedSubdirs.Count - 1; i >= 0; i--)
                    ownedSubdirs[i].Dispose();
            }
        }
    }

    private sealed record TemplateEntry(
        IReadOnlyList<string> DirectorySegments,
        string DestinationLeafName,
        string RelativePath,
        byte[] Bytes);

    private static void ReadTemplateEntries(
        ProjectFileAccess.PinnedDirectory pinnedDirectory,
        IReadOnlyList<string> currentSegments,
        List<TemplateEntry> entries,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        // Enumerate and read through pinned handles so template entries cannot be redirected.
        foreach (var item in ProjectFileAccess.EnumerateDirectory(pinnedDirectory))
        {
            if (item.IsReparsePoint)
                throw new IOException("Project templates cannot contain linked files or folders.");
            if (item.IsDirectory)
            {
                using var pinnedSub = ProjectFileAccess.TryPinSubdirectory(
                    pinnedDirectory, [item.Name], allowMissing: false, hooks)!;
                ReadTemplateEntries(pinnedSub, [.. currentSegments, item.Name], entries, hooks);
                continue;
            }
            if (item.Name.Equals("README.md", StringComparison.OrdinalIgnoreCase)) continue;
            if (item.Name.EndsWith(".example.json", StringComparison.OrdinalIgnoreCase)
                && item.Name != "project.example.json") continue;

            string relativePath = currentSegments.Count == 0
                ? item.Name
                : string.Join('/', currentSegments) + "/" + item.Name;
            using var handle = ProjectFileAccess.TryOpenRegularFileForRead(
                pinnedDirectory, item.Name, relativePath, hooks)
                ?? throw new FileNotFoundException(
                    $"Template file '{relativePath}' disappeared during project creation.");
            byte[] bytes = ProjectFileAccess.ReadAllBytes(handle);
            string destLeaf = currentSegments.Count == 0 && item.Name == "project.example.json"
                ? "project.json"
                : item.Name;
            entries.Add(new TemplateEntry(currentSegments, destLeaf, relativePath, bytes));
        }
    }

    private static void ValidateAndPrepareTemplateEntries(List<TemplateEntry> entries)
    {
        bool hasProject = entries.Any(entry => entry.RelativePath == "project.example.json");
        if (!hasProject)
            throw new FileNotFoundException("The template is missing project.example.json.");

        bool hasStudio = false;
        for (int i = 0; i < entries.Count; i++)
        {
            var entry = entries[i];
            var name = entry.RelativePath.ToLowerInvariant();
            if (name is not ("project.example.json" or "project.json" or "campaign.json"
                or "studio.json" or "source/mech-source.json" or "source/payload/pack.json"))
                continue;

            JsonFieldWriter snapshot;
            try
            {
                snapshot = JsonFieldWriter.Parse(entry.Bytes, entry.RelativePath);
            }
            catch (JsonException ex)
            {
                throw new InvalidDataException($"Malformed JSON in {entry.RelativePath}", ex);
            }

            var model = snapshot.Model;
            switch (name)
            {
                case "project.json":
                case "campaign.json":
                    throw new InvalidDataException($"Conflicting root JSON file: {entry.RelativePath}");
                case "project.example.json":
                    if (!IsMechProjectDocument(model) || IsMapProjectDocument(model))
                        throw new InvalidDataException($"Invalid project document: {entry.RelativePath}");
                    break;
                case "studio.json":
                    hasStudio = true;
                    if (model.TryGetPropertyValue("type", out var typeNode))
                    {
                        if (typeNode is not JsonValue typeValue
                            || !typeValue.TryGetValue<string>(out var type) || type != "mech")
                            throw new InvalidDataException($"Invalid studio type: {entry.RelativePath}");
                    }
                    else
                    {
                        var editable = snapshot.CreateEditableModel();
                        editable["type"] = "mech";
                        var updated = snapshot.Prepare(editable, "studio.json");
                        if (updated is not null)
                            entries[i] = entry with { Bytes = updated.Bytes };
                    }
                    break;
            }
        }

        if (!hasStudio)
        {
            var studio = new JsonObject
            {
                ["type"] = "mech",
                ["camera"] = new JsonObject(),
                ["layout"] = new JsonObject()
            };
            var candidate = JsonFieldWriter.CreateNew(studio, "studio.json");
            entries.Add(new TemplateEntry([], "studio.json", "studio.json", candidate.Bytes));
        }
    }

    private static ProjectFileAccess.PinnedDirectory EnsurePinnedSubdirectory(
        ProjectFileAccess.PinnedDirectory pinnedTarget,
        IReadOnlyList<string> segments,
        Dictionary<string, ProjectFileAccess.PinnedDirectory> subdirMap,
        List<ProjectFileAccess.PinnedDirectory> ownedSubdirs,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        var current = pinnedTarget;
        string key = string.Empty;
        foreach (var segment in segments)
        {
            key = key.Length == 0 ? segment : key + "/" + segment;
            if (!subdirMap.TryGetValue(key, out var next))
            {
                next = ProjectFileAccess.CreateAndPinRelativeDirectory(
                    current, [segment], allowExistingIntermediate: false, allowExistingLeaf: false, hooks);
                subdirMap[key] = next;
                ownedSubdirs.Add(next);
            }
            current = next;
        }
        return current;
    }

    public JsonObject Lod(int index)
    {
        RequireActive();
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
        new(@"\A[a-z][a-z0-9_]{0,14}\z", RegexOptions.Compiled);

    public void SetModel(string model) => SetIdentifierField("model", model);

    public void SetMotionDonor(string motionDonor) =>
        SetIdentifierField("motion_donor", motionDonor);

    public void SetTargetHeight(double height) => SetPositiveNumberField("target_height", height);

    public void SetDonorHeight(double height)
    {
        RequireActive();
        SetPositiveNumberField("donor_height", height);
    }

    private void SetIdentifierField(string field, string value)
    {
        if (!IdentifierPattern.IsMatch(value) || value is "soil" or "icon")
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
        if (!double.IsFinite(value) || value <= 0 || (IsPending && value > 1e12))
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
        RequireActive();
        var snapshot = (JsonObject)Project.DeepClone();
        var snapshotLod = (JsonObject)snapshot["lods"]![lod]!;
        snapshotLod["source"] = Path.GetFullPath(absoluteSource);
        if (newImport) RemoveBlenderSelectorsUnlessBlend(snapshotLod, absoluteSource);
        return snapshot;
    }

    public override void Save() => SaveInternal(hooks: null);

    internal void SaveInternal(ProjectFileAccess.FileAccessHooks? hooks)
    {
        using var pinned = ProjectFileAccess.PinDirectory(Folder, hooks);
        if (IsPending)
        {
            using var writer = ProjectFileAccess.AcquireWriterLock(pinned);
            SavePending(pinned, hooks);
            return;
        }
        // Check every document on disk and prepare every candidate before writing any file,
        // so an external edit or unsupported structural change in a later document cannot
        // leave an earlier document partially written.
        foreach (var document in documents) document.CheckUnchangedOnDisk(hooks);

        var prepared = new List<(ProjectDocument Document, JsonFieldWriter Candidate)>();
        foreach (var document in documents)
        {
            var candidate = document.PrepareSave();
            if (candidate is not null)
                prepared.Add((document, candidate));
        }

        if (prepared.Count > 0)
        {
            using var writer = ProjectFileAccess.AcquireWriterLock(pinned);
            foreach (var document in documents) document.CheckUnchangedOnDisk(hooks);
            foreach (var (document, candidate) in prepared)
                document.WritePrepared(candidate, hooks);
        }

        pendingDirty = false;
    }

    /// <summary>
    /// Saves only studio.json using the same external-edit check and atomic replace as
    /// <see cref="Save"/>, refreshing its snapshot without checking or touching project.json.
    /// </summary>
    public void SaveStudio() => SaveStudioInternal(hooks: null);

    internal void SaveStudioInternal(ProjectFileAccess.FileAccessHooks? hooks)
    {
        using var pinned = ProjectFileAccess.PinDirectory(Folder, hooks);
        using var writer = ProjectFileAccess.AcquireWriterLock(pinned);
        if (IsPending)
        {
            RequirePendingState(pinned, hooks);
            studioDocument.CheckUnchangedOnDisk(hooks);
            var studioCandidate = studioDocument.PrepareSave();
            if (studioCandidate is not null)
            {
                ProjectFileAccess.WritePendingTransaction(pinned,
                    [new("studio.json", studioCandidate.Bytes, studioDocument.Snapshot)], hooks);
                studioDocument.Accept(studioCandidate);
            }
            return;
        }
        studioDocument.CheckUnchangedOnDisk(hooks);
        var candidate = studioDocument.PrepareSave();
        if (candidate is not null)
            studioDocument.WritePrepared(candidate, hooks);
    }

    private bool HasUnsavedDocumentChanges()
    {
        foreach (var document in documents)
        {
            if (!ReferenceEquals(document, studioDocument) && document.HasUnsavedChanges)
                return true;
        }
        return false;
    }

    private JsonObject? Load(
        ProjectFileAccess.PinnedDirectory pinnedFolder,
        IReadOnlyList<string> subdirs,
        string leafName,
        bool required,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        string relative = subdirs.Count == 0
            ? leafName
            : Path.Combine([.. subdirs, leafName]);
        var path = Path.Combine(Folder, relative);

        byte[]? bytes;
        if (subdirs.Count > 0)
        {
            using var pinnedSub = ProjectFileAccess.TryPinSubdirectory(
                pinnedFolder, subdirs, allowMissing: !required, hooks);
            if (pinnedSub is null)
                return null;
            using var handle = ProjectFileAccess.TryOpenRegularFileForRead(
                pinnedSub, leafName, relative, hooks);
            bytes = handle is null ? null : ProjectFileAccess.ReadAllBytes(handle);
        }
        else
        {
            using var handle = ProjectFileAccess.TryOpenRegularFileForRead(
                pinnedFolder, leafName, relative, hooks);
            bytes = handle is null ? null : ProjectFileAccess.ReadAllBytes(handle);
        }

        if (bytes is null)
        {
            if (required)
                throw new InvalidDataException($"Required project file {relative} is missing.");
            return null;
        }

        JsonFieldWriter snapshot;
        try { snapshot = JsonFieldWriter.Parse(bytes, relative); }
        catch (JsonException error)
        {
            throw new InvalidDataException($"Malformed {relative}: {error.Message}", error);
        }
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

        public JsonFieldWriter? Snapshot => savedSnapshot;
        public string RelativePath => relativePath;
        public JsonObject Model => model;
        public void Accept(JsonFieldWriter candidate) => savedSnapshot = candidate;

        public bool HasUnsavedChanges =>
            savedSnapshot is not null && !JsonNode.DeepEquals(savedSnapshot.Model, model);

        public void CheckUnchangedOnDisk(ProjectFileAccess.FileAccessHooks? hooks = null) =>
            JsonDocumentStore.RequireUnchangedOnDisk(Path, savedSnapshot, hooks);

        public JsonFieldWriter? PrepareSave()
        {
            if (savedSnapshot is null)
                return JsonFieldWriter.CreateNew(model, relativePath);
            return savedSnapshot.Prepare(model, relativePath);
        }

        public void WritePrepared(
            JsonFieldWriter candidate, ProjectFileAccess.FileAccessHooks? hooks = null)
        {
            JsonDocumentStore.WriteAtomically(Path, candidate, savedSnapshot, hooks);
            savedSnapshot = candidate;
        }
    }
}
