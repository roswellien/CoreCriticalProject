using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Editable MW3_CAMPAIGN_V1 project backed by JsonDocumentStore for campaign.json and an
/// optional studio.json, preserving unknown fields and checking external edits before writes.
/// </summary>
public sealed class CampaignProject : StudioProject
{
    public const string CampaignFormat = "MW3_CAMPAIGN_V1";

    private static readonly string[] TopLevelTextFields =
        ["campaign_id", "campaign_title", "author", "version", "description"];

    private static readonly string[] MissionTextFields =
        ["mission_id", "title", "pack_id", "world", "pack_version", "pack_fingerprint",
            "briefing_text"];

    private static readonly Regex GeneratedMissionIdPattern =
        new("^m([0-9]+)$", RegexOptions.Compiled);

    private readonly JsonDocumentStore campaignStore;
    private readonly JsonDocumentStore? studioStore;
    private readonly JsonArray missionsArray;
    private readonly List<CampaignMissionEntry> missions;
    private JsonFieldWriter campaignSnapshot;
    private JsonFieldWriter? studioSnapshot;
    private bool pendingDirty;

    public override ProjectKind Kind => ProjectKind.Campaign;

    public string CampaignFilePath => campaignStore.FilePath;
    public JsonObject Document => campaignStore.Root;
    public JsonObject? Studio => studioStore?.Root;

    public override bool IsDirty
    {
        get => pendingDirty || campaignStore.IsDirty || (studioStore?.IsDirty ?? false);
        set => pendingDirty = value;
    }

    public string Id
    {
        get => ReadString(campaignStore.Root, "campaign_id");
        set => WriteString(campaignStore.Root, "campaign_id", value);
    }

    public string Title
    {
        get => ReadString(campaignStore.Root, "campaign_title");
        set => WriteString(campaignStore.Root, "campaign_title", value);
    }

    public string Author
    {
        get => ReadString(campaignStore.Root, "author");
        set => WriteString(campaignStore.Root, "author", value);
    }

    public string Version
    {
        get => ReadString(campaignStore.Root, "version");
        set => WriteString(campaignStore.Root, "version", value);
    }

    public string Description
    {
        get => ReadString(campaignStore.Root, "description");
        set => WriteString(campaignStore.Root, "description", value);
    }

    public IReadOnlyList<CampaignMissionEntry> Missions => missions;

    private CampaignProject(
        ProjectFileAccess.PinnedDirectory pinnedFolder,
        ProjectFileAccess.FileAccessHooks? hooks = null)
        : base(pinnedFolder.FullPath)
    {
        var campaignPath = Path.Combine(Folder, "campaign.json");
        byte[] campaignBytes;
        using (var campaignHandle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedFolder, "campaign.json", "campaign.json", hooks))
        {
            if (campaignHandle is null)
                throw new FileNotFoundException(
                    "Select a folder containing campaign.json.", campaignPath);
            campaignBytes = ProjectFileAccess.ReadAllBytes(campaignHandle);
        }

        campaignSnapshot = ParseObject(campaignBytes, "campaign.json");
        campaignStore = JsonDocumentStore.OpenInternal(campaignPath, hooks);
        if (!JsonNode.DeepEquals(campaignSnapshot.Model, campaignStore.Root))
            throw new IOException($"{campaignPath} changed on disk while opening.");

        byte[]? studioBytes;
        using (var studioHandle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedFolder, "studio.json", "studio.json", hooks))
        {
            studioBytes = studioHandle is null
                ? null
                : ProjectFileAccess.ReadAllBytes(studioHandle);
        }

        if (studioBytes is not null)
        {
            var studioPath = Path.Combine(Folder, "studio.json");
            studioSnapshot = ParseObject(studioBytes, "studio.json");
            studioStore = JsonDocumentStore.OpenInternal(studioPath, hooks);
            if (!JsonNode.DeepEquals(studioSnapshot.Model, studioStore.Root))
                throw new IOException($"{studioPath} changed on disk while opening.");
        }

        missionsArray = ValidateCampaignDocument(campaignStore.Root);
        missions = new List<CampaignMissionEntry>(missionsArray.Count);
        foreach (var node in missionsArray)
            missions.Add(new CampaignMissionEntry((JsonObject)node!));
    }

    public static CampaignProject Create(
        string folder, string id, string title, string? installRoot = null,
        bool requireNewFolder = false) =>
        CreateInternal(folder, id, title, installRoot, hooks: null, requireNewFolder);

    internal static CampaignProject CreateInternal(
        string folder,
        string id,
        string title,
        string? installRoot,
        ProjectFileAccess.FileAccessHooks? hooks,
        bool requireNewFolder = false)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(folder);
        ArgumentNullException.ThrowIfNull(id);
        ArgumentNullException.ThrowIfNull(title);
        // The campaign id becomes a folder name when the campaign is installed as a pack
        // entry, so a device name is refused here as well.
        if (NewProjectFolder.IsDeviceName(id))
            throw new ArgumentException(
                $"\"{id}\" is a reserved Windows device name.", nameof(id));
        RequireOutsideInstall(folder, installRoot);
        folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        if (requireNewFolder && (File.Exists(folder) || Directory.Exists(folder)))
            throw new IOException(
                $"A project with this name already exists: {folder}. Choose another name.");

        var campaignDocument = new JsonObject
        {
            ["format"] = CampaignFormat,
            ["campaign_id"] = id,
            ["campaign_title"] = title,
            ["author"] = string.Empty,
            ["version"] = "1.0.0",
            ["description"] = string.Empty,
            ["missions"] = new JsonArray()
        };
        var studioDocument = new JsonObject { ["type"] = "campaign" };
        var campaignCandidate = JsonFieldWriter.CreateNew(campaignDocument, "campaign.json");
        var studioCandidate = JsonFieldWriter.CreateNew(studioDocument, "studio.json");

        CampaignProject? opened = null;
        Exception? failure = null;
        var writtenFiles = new List<CreatedFile>();
        using (var destPrefix = ProjectFileAccess.PinExistingPrefix(folder, hooks))
        {
            RequireFreshProjectFolder(folder, requireNewFolder, destPrefix);
            if (destPrefix.TargetExists
                && !ProjectFileAccess.IsDirectoryEmpty(destPrefix.ExistingAncestor))
                throw new IOException("Choose an empty folder for the new project.");

            using (var createdTarget = !destPrefix.TargetExists
                ? ProjectFileAccess.CreateAndPinRelativeDirectory(
                    destPrefix.ExistingAncestor, destPrefix.MissingSegments,
                    allowExistingIntermediate: true, allowExistingLeaf: false, hooks)
                : null)
            {
                var pinnedTarget = createdTarget ?? destPrefix.ExistingAncestor;
                if (destPrefix.TargetExists && !ProjectFileAccess.IsDirectoryEmpty(pinnedTarget))
                    throw new IOException("Choose an empty folder for the new project.");

                try
                {
                    ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
                        pinnedTarget, "campaign.json", campaignCandidate.Bytes,
                        expectedContentMatcher: null, expectExisting: false, hooks);
                    // Record each file only after its write succeeded, so the cleanup
                    // removes only what this attempt really wrote.
                    writtenFiles.Add(new CreatedFile("campaign.json", campaignCandidate.Bytes));
                    ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
                        pinnedTarget, "studio.json", studioCandidate.Bytes,
                        expectedContentMatcher: null, expectExisting: false, hooks);
                    writtenFiles.Add(new CreatedFile("studio.json", studioCandidate.Bytes));

                    var kind = DetectPinned(pinnedTarget, hooks);
                    if (kind != ProjectKind.Campaign)
                    {
                        throw new InvalidDataException(
                            $"Expected a campaign project, but found a "
                            + $"{kind.ToString().ToLowerInvariant()} project.");
                    }
                    opened = OpenDetected(pinnedTarget, hooks);
                }
                catch (Exception error)
                {
                    failure = error;
                }
            }
            if (failure is not null)
            {
                // The ancestor pin is still held here, so the created path can't be
                // swapped for a link while the cleanup runs; the pins on the created
                // folders themselves are released.
                RemoveFailedCreation(destPrefix, writtenFiles);
                throw failure;
            }
        }
        return opened!;
    }

    public static new CampaignProject Open(string folder, string? installRoot = null) =>
        OpenInternal(folder, installRoot, hooks: null);

    internal static CampaignProject OpenInternal(
        string folder, string? installRoot, ProjectFileAccess.FileAccessHooks? hooks)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(folder);
        RequireOutsideInstall(folder, installRoot);
        var fullFolder = Path.GetFullPath(folder);
        using var pinnedFolder = ProjectFileAccess.PinDirectory(fullFolder, hooks);
        var kind = DetectPinned(pinnedFolder, hooks);
        if (kind != ProjectKind.Campaign)
        {
            throw new InvalidDataException(
                $"Expected a campaign project, but found a {kind.ToString().ToLowerInvariant()} "
                + "project.");
        }
        return OpenDetected(pinnedFolder, hooks);
    }

    internal static CampaignProject OpenDetected(
        ProjectFileAccess.PinnedDirectory pinnedFolder,
        ProjectFileAccess.FileAccessHooks? hooks = null) => new(pinnedFolder, hooks);

    public CampaignMissionEntry AddMission(CampaignMapMission choice)
    {
        ArgumentNullException.ThrowIfNull(choice);
        ArgumentNullException.ThrowIfNull(choice.Map);

        var missionId = NextUniqueMissionId();
        var missionNode = new JsonObject
        {
            ["mission_id"] = missionId,
            ["title"] = $"{choice.World} {choice.Number}",
            ["pack_id"] = choice.Map.Id,
            ["world"] = choice.World,
            ["mission_number"] = choice.Number,
            ["pack_version"] = choice.Map.Version,
            ["pack_fingerprint"] = choice.Map.Fingerprint,
            ["briefing_text"] = string.Empty,
            ["next_mission_id"] = null
        };
        missionsArray.Add(missionNode);
        var entry = new CampaignMissionEntry(missionNode);
        missions.Add(entry);
        return entry;
    }

    public void RemoveMission(int index)
    {
        if (index < 0 || index >= missions.Count)
            throw new ArgumentOutOfRangeException(nameof(index));
        missionsArray.RemoveAt(index);
        missions.RemoveAt(index);
    }

    public void MoveMission(int from, int to)
    {
        if (from < 0 || from >= missions.Count)
            throw new ArgumentOutOfRangeException(nameof(from));
        if (to < 0 || to >= missions.Count)
            throw new ArgumentOutOfRangeException(nameof(to));
        if (from == to)
            return;

        var node = missionsArray[from];
        missionsArray.RemoveAt(from);
        missionsArray.Insert(to, node);

        var entry = missions[from];
        missions.RemoveAt(from);
        missions.Insert(to, entry);
    }

    /// <summary>Points a mission at another map mission and keeps everything else in it.</summary>
    public void SetMissionMap(int index, CampaignMapMission choice)
    {
        ArgumentNullException.ThrowIfNull(choice);
        ArgumentNullException.ThrowIfNull(choice.Map);
        if (index < 0 || index >= missions.Count)
            throw new ArgumentOutOfRangeException(nameof(index));
        missions[index].SetMap(choice);
    }

    public int AcceptMapUpdate(CampaignMap map)
    {
        ArgumentNullException.ThrowIfNull(map);
        int updated = 0;
        foreach (var mission in missions)
        {
            if (string.Equals(mission.PackId, map.Id, StringComparison.Ordinal)
                && mission.UpdateMapStamp(map.Version, map.Fingerprint))
            {
                updated++;
            }
        }
        return updated;
    }

    public override void Save()
    {
        // Verify both files before writing either so an external edit in studio.json never
        // leaves campaign.json written on disk.
        RequireUnchangedOnDisk();

        JsonFieldWriter? nextCampaign = campaignStore.IsDirty
            ? JsonFieldWriter.CreateNew(campaignStore.Root, "campaign.json")
            : null;
        JsonFieldWriter? nextStudio = studioStore is not null && studioStore.IsDirty
            ? JsonFieldWriter.CreateNew(studioStore.Root, "studio.json")
            : null;

        if (nextCampaign is not null)
        {
            campaignStore.Save();
            campaignSnapshot = nextCampaign;
        }
        if (nextStudio is not null)
        {
            studioStore!.Save();
            studioSnapshot = nextStudio;
        }
        pendingDirty = false;
    }

    internal void RequireUnchangedOnDisk()
    {
        JsonDocumentStore.RequireUnchangedOnDisk(campaignStore.FilePath, campaignSnapshot);
        if (studioStore is not null)
            JsonDocumentStore.RequireUnchangedOnDisk(studioStore.FilePath, studioSnapshot);
    }

    private string NextUniqueMissionId()
    {
        var existing = new HashSet<string>(StringComparer.Ordinal);
        int highest = 0;
        foreach (var mission in missions)
        {
            var id = mission.MissionId;
            existing.Add(id);
            var match = GeneratedMissionIdPattern.Match(id);
            if (match.Success && int.TryParse(
                match.Groups[1].Value, NumberStyles.None, CultureInfo.InvariantCulture, out int n)
                && n > highest)
            {
                highest = n;
            }
        }

        int next = highest + 1;
        while (true)
        {
            var candidate = $"m{next.ToString("D2", CultureInfo.InvariantCulture)}";
            if (!existing.Contains(candidate))
                return candidate;
            next++;
        }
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

    private static JsonArray ValidateCampaignDocument(JsonObject root)
    {
        if (!root.TryGetPropertyValue("format", out var formatNode)
            || formatNode is not JsonValue formatValue
            || formatValue.GetValueKind() != JsonValueKind.String
            || !formatValue.TryGetValue<string>(out var format)
            || format != CampaignFormat)
        {
            throw new InvalidDataException(
                $"campaign.json \"format\" must be {CampaignFormat}.");
        }

        foreach (var field in TopLevelTextFields)
            RequireStringIfPresent(root, field, $"campaign.json \"{field}\"");

        if (!root.TryGetPropertyValue("missions", out var missionsNode)
            || missionsNode is not JsonArray array)
        {
            throw new InvalidDataException(
                "campaign.json \"missions\" must be an array of objects.");
        }

        for (int index = 0; index < array.Count; index++)
        {
            if (array[index] is not JsonObject missionObject)
            {
                throw new InvalidDataException(
                    $"campaign.json \"missions\"[{index}] must be a JSON object.");
            }

            foreach (var field in MissionTextFields)
                RequireStringIfPresent(
                    missionObject, field, $"campaign.json missions[{index}].{field}");

            if (missionObject.TryGetPropertyValue("next_mission_id", out var nextNode)
                && nextNode is not null
                && (nextNode is not JsonValue nextValue
                    || nextValue.GetValueKind() != JsonValueKind.String))
            {
                throw new InvalidDataException(
                    $"campaign.json missions[{index}].next_mission_id must be a string or null.");
            }

            if (missionObject.TryGetPropertyValue("mission_number", out var numberNode)
                && numberNode is not null
                && (numberNode is not JsonValue numberValue
                    || numberValue.GetValueKind() != JsonValueKind.Number
                    || !numberValue.TryGetValue<int>(out _)))
            {
                throw new InvalidDataException(
                    $"campaign.json missions[{index}].mission_number must be an integer or null.");
            }
        }

        return array;
    }

    private static void RequireStringIfPresent(JsonObject obj, string field, string label)
    {
        if (obj.TryGetPropertyValue(field, out var node)
            && (node is not JsonValue value || value.GetValueKind() != JsonValueKind.String))
        {
            throw new InvalidDataException($"{label} must be a string.");
        }
    }

    internal static string ReadString(JsonObject obj, string key)
    {
        if (obj.TryGetPropertyValue(key, out var node)
            && node is JsonValue value
            && value.GetValueKind() == JsonValueKind.String
            && value.TryGetValue<string>(out var text))
        {
            return text;
        }
        return string.Empty;
    }

    internal static void WriteString(JsonObject obj, string key, string value)
    {
        ArgumentNullException.ThrowIfNull(value);
        if (ReadString(obj, key) == value)
            return;
        obj[key] = value;
    }

    internal static string? ReadNullableString(JsonObject obj, string key)
    {
        if (obj.TryGetPropertyValue(key, out var node)
            && node is JsonValue value
            && value.GetValueKind() == JsonValueKind.String
            && value.TryGetValue<string>(out var text))
        {
            return text;
        }
        return null;
    }

    internal static void WriteNullableString(JsonObject obj, string key, string? value)
    {
        if (ReadNullableString(obj, key) == value)
            return;
        obj[key] = value;
    }

    internal static int? ReadNullableInt(JsonObject obj, string key)
    {
        if (obj.TryGetPropertyValue(key, out var node)
            && node is JsonValue value
            && value.GetValueKind() == JsonValueKind.Number
            && value.TryGetValue<int>(out var number))
        {
            return number;
        }
        return null;
    }

    internal static JsonNode? ReadNode(JsonObject obj, string key) =>
        obj.TryGetPropertyValue(key, out var value) ? value : null;

    internal static void WriteNode(JsonObject obj, string key, JsonNode? value)
    {
        bool existed = obj.TryGetPropertyValue(key, out var existing);
        if (value is null)
        {
            if (!existed || existing is null)
                return;
            obj[key] = null;
            return;
        }
        if (existed && JsonNode.DeepEquals(existing, value))
            return;
        // Clone already-parented nodes so System.Text.Json does not reject re-attachment.
        obj[key] = value.Parent is null ? value : value.DeepClone();
    }
}

/// <summary>Typed wrapper over one mission JsonObject in campaign.json.</summary>
public sealed class CampaignMissionEntry
{
    private readonly JsonObject node;

    internal CampaignMissionEntry(JsonObject node)
    {
        this.node = node;
    }

    public JsonObject Node => node;

    public string MissionId
    {
        get => CampaignProject.ReadString(node, "mission_id");
        set => CampaignProject.WriteString(node, "mission_id", value);
    }

    public string Title
    {
        get => CampaignProject.ReadString(node, "title");
        set => CampaignProject.WriteString(node, "title", value);
    }

    public string PackId => CampaignProject.ReadString(node, "pack_id");

    public string World => CampaignProject.ReadString(node, "world");

    public int? MissionNumber => CampaignProject.ReadNullableInt(node, "mission_number");

    public string PackVersion => CampaignProject.ReadString(node, "pack_version");

    public string PackFingerprint => CampaignProject.ReadString(node, "pack_fingerprint");

    public string BriefingText
    {
        get => CampaignProject.ReadString(node, "briefing_text");
        set => CampaignProject.WriteString(node, "briefing_text", value);
    }

    public string? NextMissionId
    {
        get => CampaignProject.ReadNullableString(node, "next_mission_id");
        set => CampaignProject.WriteNullableString(node, "next_mission_id", value);
    }

    public JsonNode? BranchConditions
    {
        get => CampaignProject.ReadNode(node, "branch_conditions");
        set => CampaignProject.WriteNode(node, "branch_conditions", value);
    }

    public JsonNode? SalvageConfig
    {
        get => CampaignProject.ReadNode(node, "salvage_config");
        set => CampaignProject.WriteNode(node, "salvage_config", value);
    }

    public JsonNode? PilotRoster
    {
        get => CampaignProject.ReadNode(node, "pilot_roster");
        set => CampaignProject.WriteNode(node, "pilot_roster", value);
    }

    internal void SetMap(CampaignMapMission choice)
    {
        CampaignProject.WriteString(node, "pack_id", choice.Map.Id);
        CampaignProject.WriteString(node, "world", choice.World);
        if (MissionNumber != choice.Number)
            node["mission_number"] = choice.Number;
        UpdateMapStamp(choice.Map.Version, choice.Map.Fingerprint);
    }

    internal bool UpdateMapStamp(string version, string fingerprint)
    {
        bool changed = false;
        if (PackVersion != version)
        {
            node["pack_version"] = version;
            changed = true;
        }
        if (PackFingerprint != fingerprint)
        {
            node["pack_fingerprint"] = fingerprint;
            changed = true;
        }
        return changed;
    }
}
