using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using Microsoft.Win32.SafeHandles;
using SetFieldChange = CoreCriticalModStudio.Core.SetField;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// The base operations a map project can build on, plus the old biome names the browser Studio
/// maps onto them (the OP_ENV_METADATA aliases in studio.js).
/// </summary>
public static class MapBases
{
    /// <param name="Light">
    /// A short text about the light a map on this base has while it sets none of its own, or
    /// null when the base has none worth naming.
    /// </param>
    /// <param name="LightName">The same in a word or two, for a list of bases.</param>
    public sealed record Base(
        string Id, string Title, bool Available, string? Reason, string? Light = null,
        string? LightName = null);

    // c1 to c4 have the names that the game's own Instant Action menu gives these worlds: the
    // messages 0xe33 to 0xe36 of Mech3Msg.dll, in the order of runtime/mw3-re/docs/menus.md.

    public static readonly IReadOnlyList<Base> All =
    [
        new Base("c1", "Op 1: Big Lake", Available: true, Reason: null,
            Light: "Low evening sun", LightName: "low sun"),
        new Base("c2", "Op 2: Grasslands", Available: true, Reason: null,
            Light: "Daylight, early morning", LightName: "daylight"),
        new Base("c3", "Op 3: Rolling Hills", Available: true, Reason: null,
            Light: "Daylight, noon", LightName: "daylight"),
        new Base("c4", "Op 4: Gorge", Available: true, Reason: null,
            Light: "Night map: very dark, volcanic glow", LightName: "night map"),
        // The world of c4m4 to c4m6. Instant Action doesn't offer it, so the game has no name for
        // it, and this one says what its ground looks like.
        new Base("c4b", "Op 4b: Snow and Crater", Available: true, Reason: null,
            Light: "Dawn, low sun", LightName: "low sun"),
        new Base("t1", "Training Grounds", Available: false,
            Reason: "The training grounds have no exportable base world; build on an operation."),
        new Base("flat", "Flat Plain / Blank Canvas", Available: false,
            Reason: "The flat canvas is preview-only with no game data; choose a base operation."),
    ];

    // Old biome names (OP_ENV_METADATA.<alias> = OP_ENV_METADATA.<base> in studio.js).
    private static readonly Dictionary<string, string> Aliases = new(StringComparer.Ordinal)
    {
        ["coastal"] = "c1",
        ["industrial"] = "c1",
        ["desert"] = "c2",
        ["volcanic"] = "c3",
        ["highland"] = "c4",
        ["training"] = "t1"
    };

    /// <summary>The base operation an old name stands for, or null if it is not an alias.</summary>
    public static string? ResolveAlias(string name) =>
        Aliases.TryGetValue(name, out var baseId) ? baseId : null;

    public static Base? Find(string id) => All.FirstOrDefault(entry => entry.Id == id);
}

/// <summary>
/// Editable MW3_MAP_PACK_V1 project backed by JsonDocumentStore for project.json and an optional
/// studio.json, with reference-stable MapObject wrappers and a MapHistory undo stack. Every edit
/// goes through the history as one step; the two files are checked against disk before any write.
/// </summary>
public sealed class MapProject : StudioProject
{
    internal const long MaxFileBytes = 16L * 1024 * 1024; // 16 MiB

    private static readonly string[] RootStringFields =
        ["pack_id", "pack_title", "author", "version", "description", "base_operation"];

    private static readonly string[] AssetStringFields =
    [
        MapFields.AssetId, MapFields.AssetType, MapFields.Name, MapFields.Faction,
        MapFields.ModelName, MapFields.ObjectiveText, MapFields.TriggerAction,
        MapFields.TriggerMessage, MapFields.TriggerAudio, MapFields.AiSkill,
        MapFields.AiStance, MapFields.AiRange
    ];

    private static readonly string[] AssetNumberFields =
    [
        MapFields.X, MapFields.Y, MapFields.Z, MapFields.YawDegrees,
        MapFields.TriggerRadius, MapFields.HeightOffset
    ];

    private static readonly string[] AssetWholeNumberFields =
        [MapFields.Health, MapFields.AiRetreatHealth];

    private readonly JsonDocumentStore projectStore;
    private JsonDocumentStore? studioStore;
    private JsonFieldWriter projectSnapshot;
    private JsonFieldWriter? studioSnapshot;
    private JsonObject? pendingStudio;
    private readonly List<string> openingNotes = new();
    private readonly Dictionary<JsonObject, MapObject> objectWrappers = new();
    private bool renamesPending;
    private bool pendingDirty;

    public override ProjectKind Kind => ProjectKind.Map;

    public JsonObject Document => projectStore.Root;

    /// <summary>The studio.json root, or the pending new studio.json while the file is absent.
    /// </summary>
    public JsonObject? Studio => studioStore?.Root ?? pendingStudio;

    public MapHistory History { get; }

    /// <summary>One line per asset id repaired while opening (duplicate or empty ids).</summary>
    public IReadOnlyList<string> OpeningNotes => openingNotes;

    /// <summary>Raised after each recorded edit, undo and redo.</summary>
    public event Action? Changed;

    // View-only changes in studio.json deliberately do not count as dirty.
    public override bool IsDirty
    {
        get => pendingDirty || projectStore.IsDirty || renamesPending;
        set => pendingDirty = value;
    }

    private MapProject(
        ProjectFileAccess.PinnedDirectory pinnedFolder,
        ProjectFileAccess.FileAccessHooks? hooks = null)
        : base(pinnedFolder.FullPath)
    {
        History = new MapHistory();
        History.Changed += () => Changed?.Invoke();

        var projectPath = Path.Combine(Folder, "project.json");
        byte[] projectBytes;
        using (var projectHandle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedFolder, "project.json", "project.json", hooks))
        {
            if (projectHandle is null)
                throw new FileNotFoundException(
                    "Select a folder containing project.json.", projectPath);
            RequireWithinSizeLimit(projectHandle, "project.json");
            projectBytes = ProjectFileAccess.ReadAllBytes(projectHandle);
        }
        // JsonFieldWriter.Parse already refuses duplicate property names, so no extra check here.
        projectSnapshot = ParseObject(projectBytes, "project.json");
        projectStore = JsonDocumentStore.OpenInternal(projectPath, hooks);
        if (!JsonNode.DeepEquals(projectSnapshot.Model, projectStore.Root))
            throw new IOException($"{projectPath} changed on disk while opening.");

        var studioPath = Path.Combine(Folder, "studio.json");
        byte[]? studioBytes;
        using (var studioHandle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedFolder, "studio.json", "studio.json", hooks))
        {
            if (studioHandle is null)
            {
                studioBytes = null;
            }
            else
            {
                RequireWithinSizeLimit(studioHandle, "studio.json");
                studioBytes = ProjectFileAccess.ReadAllBytes(studioHandle);
            }
        }
        if (studioBytes is not null)
        {
            studioSnapshot = ParseObject(studioBytes, "studio.json");
            studioStore = JsonDocumentStore.OpenInternal(studioPath, hooks);
            if (!JsonNode.DeepEquals(studioSnapshot.Model, studioStore.Root))
                throw new IOException($"{studioPath} changed on disk while opening.");
        }
        // A project from the browser Studio has no studio.json yet; the first Save creates it.

        ValidateDocument(projectStore.Root);
        RenameDuplicateAssetIds();
    }

    public static new MapProject Open(string folder, string? installRoot = null) =>
        OpenInternal(folder, installRoot, hooks: null);

    internal static MapProject OpenInternal(
        string folder, string? installRoot, ProjectFileAccess.FileAccessHooks? hooks)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(folder);
        RequireOutsideInstall(folder, installRoot);
        var fullFolder = Path.GetFullPath(folder);
        using var pinnedFolder = ProjectFileAccess.PinDirectory(fullFolder, hooks);
        var kind = DetectPinned(pinnedFolder, hooks);
        if (kind != ProjectKind.Map)
        {
            throw new InvalidDataException(
                $"Expected a map project, but found a {kind.ToString().ToLowerInvariant()} "
                + "project.");
        }
        return OpenDetected(pinnedFolder, hooks);
    }

    internal static MapProject OpenDetected(
        ProjectFileAccess.PinnedDirectory pinnedFolder,
        ProjectFileAccess.FileAccessHooks? hooks = null) => new(pinnedFolder, hooks);

    public static MapProject Create(
        string folder, JsonObject document, string? installRoot = null) =>
        CreateInternal(folder, document, installRoot, hooks: null);

    internal static MapProject CreateInternal(
        string folder,
        JsonObject document,
        string? installRoot,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(folder);
        ArgumentNullException.ThrowIfNull(document);
        RequireOutsideInstall(folder, installRoot);
        folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        ValidateDocument(document);

        // Give duplicate or empty asset ids a fresh unique id before writing, so the new project
        // opens clean instead of starting dirty with opening renames.
        var normalized = (JsonObject)document.DeepClone();
        var renameNotes = GiveUniqueAssetIds(normalized);
        var projectCandidate = JsonFieldWriter.CreateNew(normalized, "project.json");
        var studioCandidate = JsonFieldWriter.CreateNew(
            new JsonObject { ["type"] = "map" }, "studio.json");

        bool createdFolder = false;
        bool wroteProject = false;
        bool wroteStudio = false;
        MapProject? opened = null;
        Exception? failure = null;
        using (var destPrefix = ProjectFileAccess.PinExistingPrefix(folder, hooks))
        {
            if (destPrefix.TargetExists
                && !ProjectFileAccess.IsDirectoryEmpty(destPrefix.ExistingAncestor))
                throw new IOException("Choose an empty folder for the new project.");
            createdFolder = !destPrefix.TargetExists;
            using var createdTarget = createdFolder
                ? ProjectFileAccess.CreateAndPinRelativeDirectory(
                    destPrefix.ExistingAncestor, destPrefix.MissingSegments,
                    allowExistingIntermediate: true, allowExistingLeaf: false, hooks)
                : null;
            var pinnedTarget = createdTarget ?? destPrefix.ExistingAncestor;
            if (destPrefix.TargetExists && !ProjectFileAccess.IsDirectoryEmpty(pinnedTarget))
                throw new IOException("Choose an empty folder for the new project.");
            try
            {
                ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
                    pinnedTarget, "project.json", projectCandidate.Bytes,
                    expectedContentMatcher: null, expectExisting: false, hooks);
                wroteProject = true;
                ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
                    pinnedTarget, "studio.json", studioCandidate.Bytes,
                    expectedContentMatcher: null, expectExisting: false, hooks);
                wroteStudio = true;
                var kind = DetectPinned(pinnedTarget, hooks);
                if (kind != ProjectKind.Map)
                {
                    throw new InvalidDataException(
                        $"Expected a map project, but found a "
                        + $"{kind.ToString().ToLowerInvariant()} project.");
                }
                opened = OpenDetected(pinnedTarget, hooks);
                opened.openingNotes.AddRange(renameNotes);
            }
            catch (Exception error)
            {
                failure = error;
            }
        }
        if (failure is not null)
        {
            // The pins above block delete-sharing, so they are released now; remove only the
            // files this call wrote and the folder it created, leaving anything else alone.
            if (wroteStudio)
                DeleteIfUnchanged(Path.Combine(folder, "studio.json"), studioCandidate.Bytes);
            if (wroteProject)
                DeleteIfUnchanged(Path.Combine(folder, "project.json"), projectCandidate.Bytes);
            if (createdFolder)
            {
                try { Directory.Delete(folder, recursive: false); }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            throw failure;
        }
        return opened!;
    }

    /// <summary>The document a brand-new map project starts from; no lighting key is written.
    /// </summary>
    public static JsonObject NewDocument(string id, string title, string baseOperation)
    {
        ArgumentNullException.ThrowIfNull(id);
        ArgumentNullException.ThrowIfNull(title);
        var resolved = MapBases.ResolveAlias(baseOperation) ?? baseOperation;
        if (MapBases.Find(resolved) is null)
            throw new ArgumentException(
                $"'{baseOperation}' is not a known base operation.", nameof(baseOperation));
        return new JsonObject
        {
            ["format"] = MapPackFormat,
            ["pack_id"] = id,
            ["pack_title"] = title,
            ["author"] = "Community Modder",
            ["version"] = "1.0.0",
            ["description"] = string.Empty,
            ["base_operation"] = resolved,
            ["terrain"] = new JsonObject
            {
                ["biome"] = resolved,
                ["height_modifications"] = new JsonObject()
            },
            ["objectives"] = new JsonObject
            {
                ["primary"] = new JsonArray(),
                ["secondary"] = new JsonArray(),
                ["briefing_text"] = string.Empty
            },
            ["drop_config"] = new JsonObject(),
            ["assets"] = new JsonArray()
        };
    }

    public string Id
    {
        get => ReadString(Document, "pack_id") ?? "custom_pack";
        set => EditFields("Edit pack id", MergeKeyFor("pack_id"),
            [(Document, "pack_id", (JsonNode?)value)]);
    }

    public string Title
    {
        get => ReadString(Document, "pack_title") ?? "Custom Map";
        set => EditFields("Edit title", MergeKeyFor("pack_title"),
            [(Document, "pack_title", (JsonNode?)value)]);
    }

    public string Author
    {
        get => ReadString(Document, "author") ?? "Community Modder";
        set => EditFields("Edit author", MergeKeyFor("author"),
            [(Document, "author", (JsonNode?)value)]);
    }

    public string Version
    {
        get => ReadString(Document, "version") ?? "1.0.0";
        set => EditFields("Edit version", MergeKeyFor("version"),
            [(Document, "version", (JsonNode?)value)]);
    }

    public string Description
    {
        get => ReadString(Document, "description") ?? string.Empty;
        set => EditFields("Edit description", MergeKeyFor("description"),
            [(Document, "description", (JsonNode?)value)]);
    }

    /// <summary>
    /// The base operation: "base_operation" when present, otherwise terrain.biome, otherwise
    /// "c1"; old biome names read as the base they alias.
    /// </summary>
    public string BaseOperation
    {
        get
        {
            var raw = ReadString(Document, "base_operation");
            if (raw is null && Document["terrain"] is JsonObject terrain)
                raw = ReadString(terrain, "biome");
            if (raw is null)
                return "c1";
            return MapBases.ResolveAlias(raw) ?? raw;
        }
    }

    /// <summary>Writes base_operation and terrain.biome in one undo step, creating terrain.
    /// </summary>
    public void SetBaseOperation(string baseOperation)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(baseOperation);
        var resolved = MapBases.ResolveAlias(baseOperation) ?? baseOperation;
        if (MapBases.Find(resolved) is null)
            throw new ArgumentException(
                $"'{baseOperation}' is not a known base operation.", nameof(baseOperation));
        if (Document.ContainsKey("terrain")
            && Document["terrain"] is not null and not JsonObject)
            throw new InvalidDataException("project.json \"terrain\" is not an object.");

        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>();
        JsonObject terrain;
        if (Document["terrain"] is JsonObject existing)
        {
            terrain = existing;
        }
        else
        {
            terrain = new JsonObject();
            edits.Add((Document, "terrain", terrain));
        }
        edits.Add((Document, "base_operation", (JsonNode?)resolved));
        edits.Add((terrain, "biome", (JsonNode?)resolved));
        EditFields($"Set base operation to {resolved}", mergeKey: null, edits);
    }

    public IReadOnlyList<MapObject> Objects
    {
        get
        {
            if (Document["assets"] is not JsonArray assets)
                return Array.Empty<MapObject>();
            var list = new List<MapObject>(assets.Count);
            foreach (var node in assets)
            {
                if (node is JsonObject asset)
                    list.Add(Wrap(asset));
            }
            return list;
        }
    }

    /// <summary>Stores the editor view under "map_view" in studio.json, written at the next Save.
    /// </summary>
    public void SetStudioView(JsonObject view)
    {
        ArgumentNullException.ThrowIfNull(view);
        var studio = Studio ?? (pendingStudio = new JsonObject { ["type"] = "map" });
        studio["map_view"] = Unattached(view);
    }

    public MapObject Add(JsonObject asset, int? index = null, string? label = null)
    {
        ArgumentNullException.ThrowIfNull(asset);
        if (asset.Parent is not null)
            throw new ArgumentException(
                "The asset already belongs to a JSON document.", nameof(asset));
        ValidateAsset(asset, "New object");

        var array = Document["assets"] as JsonArray;
        var changes = new List<MapChange>();
        if (array is null)
        {
            if (Document.ContainsKey("assets"))
                throw new InvalidDataException("project.json \"assets\" must be an array.");
            array = new JsonArray();
            changes.Add(new SetFieldChange(Document, "assets", false, null, true, array));
        }
        int insertAt = index ?? array.Count;
        if (insertAt < 0 || insertAt > array.Count)
            throw new ArgumentOutOfRangeException(nameof(index));

        var id = ReadString(asset, MapFields.AssetId);
        if (string.IsNullOrEmpty(id) || IsIdInUse(id, exceptOwner: null))
        {
            var type = ReadString(asset, MapFields.AssetType);
            if (string.IsNullOrEmpty(type))
                type = "prop";
            id = NextId(type, UsedIds());
            changes.Add(new SetFieldChange(
                asset, MapFields.AssetId, asset.ContainsKey(MapFields.AssetId),
                asset[MapFields.AssetId], true, JsonValue.Create(id)));
        }
        changes.Add(new ListChange(array, insertAt, asset, true));
        History.Apply(label ?? $"Add {id}", changes, mergeKey: null);
        return Wrap(asset);
    }

    public void Remove(IReadOnlyCollection<MapObject> objects)
    {
        ArgumentNullException.ThrowIfNull(objects);
        if (objects.Count == 0)
            return;
        if (Document["assets"] is not JsonArray array)
            throw new InvalidDataException("project.json has no assets array.");
        var changes = new List<ListChange>();
        foreach (var obj in objects.Distinct())
        {
            ArgumentNullException.ThrowIfNull(obj);
            int index = IndexOfNode(array, obj.Node);
            if (index < 0)
                throw new ArgumentException(
                    "The object is not in this project's assets array.", nameof(objects));
            changes.Add(new ListChange(array, index, obj.Node, false));
        }
        // Remove higher indices first so every captured index stays valid while applying;
        // reverting in the reverse order restores the original order.
        changes.Sort((left, right) => right.Index.CompareTo(left.Index));
        History.Apply($"Remove {changes.Count} object(s)", changes, mergeKey: null);
    }

    public IReadOnlyList<MapObject> Duplicate(
        IReadOnlyCollection<MapObject> objects, double offsetX, double offsetZ)
    {
        ArgumentNullException.ThrowIfNull(objects);
        if (!double.IsFinite(offsetX) || !double.IsFinite(offsetZ))
            throw new ArgumentOutOfRangeException(
                nameof(offsetX), "Duplicate offsets must be finite numbers.");
        if (objects.Count == 0)
            return Array.Empty<MapObject>();
        if (Document["assets"] is not JsonArray array)
            throw new InvalidDataException("project.json has no assets array.");

        var used = UsedIds();
        var changes = new List<ListChange>();
        var clones = new List<MapObject>();
        foreach (var obj in objects.Distinct())
        {
            ArgumentNullException.ThrowIfNull(obj);
            int index = IndexOfNode(array, obj.Node);
            if (index < 0)
                throw new ArgumentException(
                    "The object is not in this project's assets array.", nameof(objects));
            // DeepClone keeps unknown fields; the clone is fresh, so setting fields on it
            // directly is not a document change and needs no history entry of its own.
            var clone = (JsonObject)obj.Node.DeepClone();
            var type = ReadString(clone, MapFields.AssetType);
            if (string.IsNullOrEmpty(type))
                type = "prop";
            clone["asset_id"] = NextId(type, used);
            clone["x"] = ReadNumber(clone, MapFields.X) + offsetX;
            clone["z"] = ReadNumber(clone, MapFields.Z) + offsetZ;
            changes.Add(new ListChange(array, index + 1, clone, true));
            clones.Add(Wrap(clone));
        }
        changes.Sort((left, right) => right.Index.CompareTo(left.Index));
        History.Apply($"Duplicate {changes.Count} object(s)", changes, mergeKey: null);
        return clones;
    }

    public void SetField(
        IReadOnlyCollection<MapObject> objects,
        string key,
        JsonNode? value,
        string label,
        string? mergeKey = null)
    {
        ArgumentNullException.ThrowIfNull(objects);
        ArgumentException.ThrowIfNullOrEmpty(key);
        ArgumentNullException.ThrowIfNull(label);
        if (objects.Count == 0)
            return;
        if (key == MapFields.AssetId && objects.Count > 1)
            throw new ArgumentException("Two objects can't have the same asset_id.");
        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>(objects.Count);
        foreach (var obj in objects.Distinct())
        {
            ArgumentNullException.ThrowIfNull(obj);
            if (Document["assets"] is not JsonArray array || IndexOfNode(array, obj.Node) < 0)
                throw new ArgumentException(
                    "The object is not in this project's assets array.", nameof(objects));
            edits.Add((obj.Node, key, value));
        }
        EditFields(label, mergeKey, edits);
    }

    public void Move(
        IReadOnlyDictionary<MapObject, (double X, double Y, double Z)> positions,
        string? mergeKey = null)
    {
        ArgumentNullException.ThrowIfNull(positions);
        if (positions.Count == 0)
            return;
        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>(positions.Count * 3);
        foreach (var (obj, position) in positions)
        {
            ArgumentNullException.ThrowIfNull(obj);
            if (!double.IsFinite(position.X) || !double.IsFinite(position.Y)
                || !double.IsFinite(position.Z))
                throw new ArgumentOutOfRangeException(
                    nameof(positions), "Positions must be finite numbers.");
            if (Document["assets"] is not JsonArray array || IndexOfNode(array, obj.Node) < 0)
                throw new ArgumentException(
                    "The object is not in this project's assets array.", nameof(positions));
            edits.Add((obj.Node, MapFields.X, JsonValue.Create(position.X)));
            edits.Add((obj.Node, MapFields.Y, JsonValue.Create(position.Y)));
            edits.Add((obj.Node, MapFields.Z, JsonValue.Create(position.Z)));
        }
        EditFields($"Move {positions.Count} object(s)", mergeKey, edits);
    }

    /// <summary>
    /// Sets one key of any nested object, creating missing parents inside the same step; a null
    /// value removes the key.
    /// </summary>
    public void SetDocumentField(
        IReadOnlyList<string> path,
        string key,
        JsonNode? value,
        string label,
        string? mergeKey = null)
    {
        ArgumentNullException.ThrowIfNull(path);
        ArgumentException.ThrowIfNullOrEmpty(key);
        ArgumentNullException.ThrowIfNull(label);
        if (path.Count == 0)
        {
            EditFields(label, mergeKey, [(Document, key, value)]);
            return;
        }
        var edits = new List<(JsonObject Owner, string Key, JsonNode? Value)>(path.Count + 1);
        JsonObject current = Document;
        foreach (var segment in path)
        {
            ArgumentException.ThrowIfNullOrEmpty(segment);
            if (current[segment] is JsonObject next)
            {
                current = next;
                continue;
            }
            if (current.ContainsKey(segment) && current[segment] is not null)
                throw new InvalidDataException(
                    $"project.json \"{segment}\" is not an object; cannot set \"{key}\" inside "
                    + "it.");
            var created = new JsonObject();
            edits.Add((current, segment, created));
            current = created;
        }
        edits.Add((current, key, value));
        EditFields(label, mergeKey, edits);
    }

    /// <summary>
    /// Applies the given field edits as one undo step. Every value is checked before anything
    /// changes, so a refused edit leaves the document exactly as it was.
    /// </summary>
    public void EditFields(
        string label,
        string? mergeKey,
        IReadOnlyList<(JsonObject Owner, string Key, JsonNode? Value)> edits)
    {
        ArgumentNullException.ThrowIfNull(label);
        ArgumentNullException.ThrowIfNull(edits);
        if (edits.Count == 0)
            return;
        foreach (var (owner, key, value) in edits)
        {
            ArgumentNullException.ThrowIfNull(owner);
            ArgumentException.ThrowIfNullOrEmpty(key);
            ValidateEditValue(owner, key, value);
        }
        var changes = new List<MapChange>(edits.Count);
        var usedValues = new HashSet<JsonNode?>(ReferenceEqualityComparer.Instance);
        foreach (var (owner, key, value) in edits)
        {
            bool hadBefore = owner.TryGetPropertyValue(key, out var before);
            // The same value can be set on several objects, and a node has room for one parent.
            var after = usedValues.Add(value) ? Unattached(value) : value?.DeepClone();
            bool hasAfter = after is not null;
            if (hadBefore && hasAfter && JsonNode.DeepEquals(before, after))
                continue;
            if (!hadBefore && !hasAfter)
                continue;
            changes.Add(new SetFieldChange(owner, key, hadBefore, before, hasAfter, after));
        }
        if (changes.Count == 0)
            return;
        History.Apply(label, changes, mergeKey);
    }

    /// <summary>The first free "&lt;type&gt;_&lt;n&gt;" asset id, starting at n = 1.</summary>
    public string NewObjectId(string type) => NextId(type, UsedIds());

    public override void Save()
    {
        // Verify both files before writing either so an external edit in one file never leaves
        // the other written on disk.
        RequireUnchangedOnDisk();

        // Both files are also turned into text first, because a value that can't be stored must
        // stop the save before either file changes.
        var studioModel = studioStore?.Root ?? pendingStudio ?? new JsonObject { ["type"] = "map" };
        var nextStudio = JsonFieldWriter.CreateNew(studioModel, "studio.json");
        // What is typed after a save is a new undo step, so that undo can return to what was saved.
        History.BreakMerge();

        if (projectStore.IsDirty)
        {
            var nextProject = JsonFieldWriter.CreateNew(projectStore.Root, "project.json");
            projectStore.Save();
            projectSnapshot = nextProject;
        }
        if (studioStore is not null)
        {
            if (studioStore.IsDirty)
            {
                studioStore.Save();
                studioSnapshot = nextStudio;
            }
        }
        else
        {
            // The first Save creates studio.json (a browser project has none yet).
            JsonDocumentStore.WriteAtomically(
                Path.Combine(Folder, "studio.json"), nextStudio, expectedSnapshot: null);
            studioSnapshot = nextStudio;
            studioStore = JsonDocumentStore.OpenInternal(
                Path.Combine(Folder, "studio.json"), hooks: null);
            pendingStudio = null;
        }
        renamesPending = false;
        pendingDirty = false;
    }

    internal void RequireUnchangedOnDisk()
    {
        var projectPath = Path.Combine(Folder, "project.json");
        var studioPath = Path.Combine(Folder, "studio.json");
        JsonDocumentStore.RequireUnchangedOnDisk(projectPath, projectSnapshot);
        if (studioStore is not null)
            JsonDocumentStore.RequireUnchangedOnDisk(studioPath, studioSnapshot);
        else
            JsonDocumentStore.RequireUnchangedOnDisk(studioPath, savedSnapshot: null);
    }

    private static string MergeKeyFor(string key) => "field:" + key;

    private HashSet<string> UsedIds()
    {
        var used = new HashSet<string>(StringComparer.Ordinal);
        foreach (var obj in Objects)
            used.Add(obj.AssetId);
        return used;
    }

    private static string NextId(string type, HashSet<string> used)
    {
        if (string.IsNullOrEmpty(type))
            type = "prop";
        for (int n = 1; ; n++)
        {
            var candidate = $"{type}_{n}";
            if (used.Add(candidate))
                return candidate;
        }
    }

    private bool IsIdInUse(string id, JsonObject? exceptOwner)
    {
        if (Document["assets"] is not JsonArray assets)
            return false;
        foreach (var node in assets)
        {
            if (node is JsonObject asset
                && !ReferenceEquals(asset, exceptOwner)
                && ReadString(asset, MapFields.AssetId) == id)
                return true;
        }
        return false;
    }

    private bool IsAssetNode(JsonObject owner) =>
        Document["assets"] is JsonArray assets && IndexOfNode(assets, owner) >= 0;

    private static int IndexOfNode(JsonArray array, JsonObject node)
    {
        for (int i = 0; i < array.Count; i++)
            if (ReferenceEquals(array[i], node))
                return i;
        return -1;
    }

    private MapObject Wrap(JsonObject node)
    {
        // Keyed by reference so the wrapper for a node stays the same through undo and redo.
        if (!objectWrappers.TryGetValue(node, out var wrapper))
            objectWrappers[node] = wrapper = new MapObject(node);
        return wrapper;
    }

    private void RenameDuplicateAssetIds()
    {
        openingNotes.AddRange(GiveUniqueAssetIds(Document));
        renamesPending = openingNotes.Count > 0;
    }

    /// <summary>
    /// Gives each object with an empty ID, or the ID of an earlier object, a new one, and returns
    /// one line for each.
    /// </summary>
    private static List<string> GiveUniqueAssetIds(JsonObject root)
    {
        var notes = new List<string>();
        if (root["assets"] is not JsonArray assets)
            return notes;
        // Every ID in the file is taken from the start, so a new one can't claim the ID of an
        // object further down.
        var taken = assets.OfType<JsonObject>()
            .Select(asset => ReadString(asset, MapFields.AssetId))
            .Where(id => !string.IsNullOrEmpty(id)).ToHashSet(StringComparer.Ordinal);
        var seen = new HashSet<string>(StringComparer.Ordinal);
        for (int i = 0; i < assets.Count; i++)
        {
            if (assets[i] is not JsonObject asset)
                continue;
            var id = ReadString(asset, MapFields.AssetId);
            if (!string.IsNullOrEmpty(id) && seen.Add(id))
                continue;
            var newId = NextId(ReadString(asset, MapFields.AssetType) ?? "", taken!);
            notes.Add(string.IsNullOrEmpty(id)
                ? $"Object {i + 1}: empty asset_id renamed to '{newId}'."
                : $"Object {i + 1} ({id}): duplicate asset_id renamed to '{newId}'.");
            asset[MapFields.AssetId] = newId;
        }
        return notes;
    }

    private void ValidateEditValue(JsonObject owner, string key, JsonNode? value)
    {
        RequireFiniteNumbers(value, key);
        if (!IsAssetNode(owner))
            return;
        switch (key)
        {
            case MapFields.AssetId:
                if (value is not JsonValue idValue
                    || idValue.GetValueKind() != JsonValueKind.String
                    || !idValue.TryGetValue<string>(out var id)
                    || id.Length == 0)
                    throw new ArgumentException("asset_id must be a non-empty string.");
                if (IsIdInUse(id, exceptOwner: owner))
                    throw new ArgumentException(
                        $"asset_id '{id}' is already used by another object.");
                break;
            case MapFields.AssetType:
            case MapFields.Name:
            case MapFields.Faction:
            case MapFields.ModelName:
            case MapFields.ObjectiveText:
            case MapFields.TriggerAction:
            case MapFields.TriggerMessage:
            case MapFields.TriggerAudio:
            case MapFields.AiSkill:
            case MapFields.AiStance:
            case MapFields.AiRange:
                if (value is not null
                    && (value is not JsonValue stringValue
                        || stringValue.GetValueKind() != JsonValueKind.String))
                    throw new ArgumentException($"{key} must be a string.");
                break;
            case MapFields.X:
            case MapFields.Y:
            case MapFields.Z:
            case MapFields.YawDegrees:
            case MapFields.TriggerRadius:
            case MapFields.HeightOffset:
                if (value is not null && !IsFiniteNumber(value))
                    throw new ArgumentException($"{key} must be a finite number.");
                break;
            case MapFields.Health:
            case MapFields.AiRetreatHealth:
                if (value is not null && (!IsFiniteNumber(value) || !IsWholeNumber(value)))
                    throw new ArgumentException($"{key} must be a whole number.");
                break;
            case MapFields.IsObjective:
                if (value is not null
                    && value.GetValueKind() is not (JsonValueKind.True or JsonValueKind.False))
                    throw new ArgumentException($"{key} must be true or false.");
                break;
        }
    }

    private static void RequireFiniteNumbers(JsonNode? value, string key)
    {
        switch (value)
        {
            case JsonValue scalar when scalar.GetValueKind() == JsonValueKind.Number:
                if (scalar.TryGetValue<double>(out var number) && !double.IsFinite(number))
                    throw new ArgumentException($"\"{key}\" must be a finite number.");
                break;
            case JsonObject obj:
                foreach (var (childKey, child) in obj)
                    RequireFiniteNumbers(child, $"{key}.{childKey}");
                break;
            case JsonArray array:
                for (int i = 0; i < array.Count; i++)
                    RequireFiniteNumbers(array[i], $"{key}[{i}]");
                break;
        }
    }

    internal static void ValidateDocument(JsonObject root)
    {
        if (root["format"] is not JsonValue formatValue
            || formatValue.GetValueKind() != JsonValueKind.String
            || !formatValue.TryGetValue<string>(out var format)
            || format != MapPackFormat)
        {
            throw new InvalidDataException($"project.json \"format\" must be {MapPackFormat}.");
        }

        foreach (var field in RootStringFields)
            RequireStringIfPresent(root, field, $"project.json \"{field}\"");

        RequireObjectIfPresent(root, "terrain", "project.json \"terrain\"");
        RequireObjectIfPresent(root, "lighting", "project.json \"lighting\"");
        RequireObjectIfPresent(root, "objectives", "project.json \"objectives\"");
        if (root.TryGetPropertyValue("drop_config", out var dropConfig)
            && dropConfig is not null and not JsonObject)
            throw new InvalidDataException(
                "project.json \"drop_config\" must be an object or null.");

        if (root.TryGetPropertyValue("assets", out var assetsNode))
        {
            if (assetsNode is not JsonArray assets)
                throw new InvalidDataException(
                    "project.json \"assets\" must be an array of objects.");
            for (int i = 0; i < assets.Count; i++)
            {
                if (assets[i] is not JsonObject asset)
                    throw new InvalidDataException(
                        $"project.json \"assets\"[{i}] must be a JSON object.");
                ValidateAsset(asset, AssetLabel(asset, i));
            }
        }

        if (root["terrain"] is JsonObject terrain
            && terrain.TryGetPropertyValue("height_modifications", out var modifications)
            && modifications is not null)
        {
            if (modifications is not JsonObject mapping)
                throw new InvalidDataException(
                    "project.json terrain \"height_modifications\" must be an object of finite "
                    + "numbers.");
            foreach (var (key, value) in mapping)
                if (!IsFiniteNumber(value))
                    throw new InvalidDataException(
                        $"project.json terrain height_modifications \"{key}\" must be a finite "
                        + "number.");
        }
    }

    private static void ValidateAsset(JsonObject asset, string label)
    {
        foreach (var field in AssetStringFields)
            if (asset.TryGetPropertyValue(field, out var node)
                && (node is not JsonValue value || value.GetValueKind() != JsonValueKind.String))
                throw new InvalidDataException($"{label}: {field} must be a string.");
        foreach (var field in AssetNumberFields)
            if (asset.TryGetPropertyValue(field, out var node) && !IsFiniteNumber(node))
                throw new InvalidDataException($"{label}: {field} must be a finite number.");
        foreach (var field in AssetWholeNumberFields)
            if (asset.TryGetPropertyValue(field, out var node)
                && (!IsFiniteNumber(node) || !IsWholeNumber(node)))
                throw new InvalidDataException($"{label}: {field} must be a whole number.");
        if (asset.TryGetPropertyValue(MapFields.IsObjective, out var objective)
            && objective is not null
            && objective.GetValueKind() is not (JsonValueKind.True or JsonValueKind.False))
            throw new InvalidDataException($"{label}: is_objective must be true or false.");
    }

    private static string AssetLabel(JsonObject asset, int index)
    {
        var id = ReadString(asset, MapFields.AssetId);
        return id is { Length: > 0 }
            ? $"Object {index + 1} ({id})"
            : $"Object {index + 1}";
    }

    private static void RequireStringIfPresent(JsonObject obj, string field, string label)
    {
        if (obj.TryGetPropertyValue(field, out var node)
            && (node is not JsonValue value || value.GetValueKind() != JsonValueKind.String))
            throw new InvalidDataException($"{label} must be a string.");
    }

    private static void RequireObjectIfPresent(JsonObject obj, string field, string label)
    {
        if (obj.TryGetPropertyValue(field, out var node) && node is not JsonObject)
            throw new InvalidDataException($"{label} must be an object.");
    }

    private static bool IsFiniteNumber(JsonNode? node) =>
        JsonNumber.TryRead(node, out var number) && double.IsFinite(number);

    private static bool IsWholeNumber(JsonNode? node) =>
        JsonNumber.TryRead(node, out var number) && double.IsFinite(number)
        && number == Math.Truncate(number);

    private static double ReadNumber(JsonObject obj, string key) =>
        JsonNumber.TryRead(obj[key], out var number) ? number : 0.0;

    internal static string? ReadString(JsonObject obj, string key) =>
        obj.TryGetPropertyValue(key, out var node)
        && node is JsonValue value
        && value.GetValueKind() == JsonValueKind.String
        && value.TryGetValue<string>(out var text)
            ? text
            : null;

    /// <summary>
    /// The node itself, or a copy when it already belongs to a document. Taking it out of its
    /// place there would be a change that undo doesn't know about.
    /// </summary>
    private static JsonNode? Unattached(JsonNode? node) =>
        node?.Parent is null ? node : node.DeepClone();

    internal static void RequireWithinSizeLimit(SafeFileHandle handle, string name)
    {
        long length = RandomAccess.GetLength(handle);
        if (length > MaxFileBytes)
            throw new InvalidDataException(
                $"{name} is {length} bytes, over the {MaxFileBytes}-byte (16 MiB) limit for a "
                + "project file; refusing to read it.");
    }

    private static JsonFieldWriter ParseObject(byte[] bytes, string relativeName)
    {
        try
        {
            return JsonFieldWriter.Parse(bytes, relativeName);
        }
        catch (JsonException error)
        {
            throw new InvalidDataException($"Malformed {relativeName}: {error.Message}", error);
        }
    }

    // Another program can have changed the file since this one wrote it. Then it is theirs.
    private static void DeleteIfUnchanged(string path, byte[] written)
    {
        try
        {
            if (File.Exists(path) && File.ReadAllBytes(path).AsSpan().SequenceEqual(written))
                File.Delete(path);
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }
}
