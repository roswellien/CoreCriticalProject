using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Editable MW3_CAMPAIGN_V1 project backed by JsonDocumentStore for campaign.json and an
/// optional studio.json, preserving unknown fields and checking external edits before writes.
/// </summary>
public sealed class CampaignProject : StudioProject
{
    public const string CampaignFormat = "MW3_CAMPAIGN_V1";
    public const long MaxCardPictureBytes = 64L * 1024 * 1024;
    public const int MaxCardPictureSide = 8192;

    private static readonly string[] TopLevelTextFields =
        ["campaign_id", "campaign_title", "author", "version", "description", "card_picture"];

    private static readonly string[] MissionTextFields =
        ["mission_id", "title", "pack_id", "world", "pack_version", "pack_fingerprint",
            "briefing_text"];

    private static readonly Regex GeneratedMissionIdPattern =
        new("^m([0-9]+)$", RegexOptions.Compiled);

    private static readonly Regex WindowsDeviceNamePattern =
        new(@"\A(CON|CONIN\$|CONOUT\$|PRN|AUX|NUL|COM[0-9]|LPT[0-9])\z",
            RegexOptions.IgnoreCase | RegexOptions.Compiled);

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

    public string CardPicture
    {
        get => ReadString(campaignStore.Root, "card_picture");
        set
        {
            ArgumentNullException.ThrowIfNull(value);
            if (value.Length == 0)
            {
                campaignStore.Root.Remove("card_picture");
                return;
            }
            WriteString(campaignStore.Root, "card_picture", value);
        }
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
        string folder, string id, string title, string? installRoot = null) =>
        CreateInternal(folder, id, title, installRoot, hooks: null);

    internal static CampaignProject CreateInternal(
        string folder,
        string id,
        string title,
        string? installRoot,
        ProjectFileAccess.FileAccessHooks? hooks)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(folder);
        ArgumentNullException.ThrowIfNull(id);
        ArgumentNullException.ThrowIfNull(title);
        RequireOutsideInstall(folder, installRoot);
        folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));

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

        using var destPrefix = ProjectFileAccess.PinExistingPrefix(folder, hooks);
        if (destPrefix.TargetExists
            && !ProjectFileAccess.IsDirectoryEmpty(destPrefix.ExistingAncestor))
            throw new IOException("Choose an empty folder for the new project.");

        using var createdTarget = destPrefix.TargetExists
            ? null
            : ProjectFileAccess.CreateAndPinRelativeDirectory(
                destPrefix.ExistingAncestor, destPrefix.MissingSegments,
                allowExistingIntermediate: true, allowExistingLeaf: false, hooks);
        var pinnedTarget = createdTarget ?? destPrefix.ExistingAncestor;
        if (destPrefix.TargetExists && !ProjectFileAccess.IsDirectoryEmpty(pinnedTarget))
            throw new IOException("Choose an empty folder for the new project.");

        ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
            pinnedTarget, "campaign.json", campaignCandidate.Bytes,
            expectedContentMatcher: null, expectExisting: false, hooks);
        ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
            pinnedTarget, "studio.json", studioCandidate.Bytes,
            expectedContentMatcher: null, expectExisting: false, hooks);

        var kind = DetectPinned(pinnedTarget, hooks);
        if (kind != ProjectKind.Campaign)
        {
            throw new InvalidDataException(
                $"Expected a campaign project, but found a {kind.ToString().ToLowerInvariant()} "
                + "project.");
        }
        return OpenDetected(pinnedTarget, hooks);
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

    /// <summary>
    /// The plain list name of one pack mission: "Mission 1", or "WORLD, mission 1" when the
    /// pack spans more than one world.
    /// </summary>
    public static string PlainMissionListText(CampaignMapMission mission)
    {
        ArgumentNullException.ThrowIfNull(mission);
        bool spansWorlds = SpansWorlds(mission.Map);
        return spansWorlds
            ? $"{mission.World}, mission {mission.Number}"
            : $"Mission {mission.Number}";
    }

    /// <summary>
    /// The title a mission added from a pack gets: the pack's name (its ID when it has none),
    /// with ", mission N" when the pack holds more than one mission, or ", WORLD mission N"
    /// when it spans more than one world.
    /// </summary>
    public static string PlainMissionTitle(CampaignMapMission choice)
    {
        ArgumentNullException.ThrowIfNull(choice);
        var pack = choice.Map ?? throw new ArgumentNullException(nameof(choice.Map));
        var name = string.IsNullOrWhiteSpace(pack.Name) ? pack.Id : pack.Name;
        if (SpansWorlds(pack))
            return $"{name}, {choice.World} mission {choice.Number}";
        return pack.Missions.Count > 1
            ? $"{name}, mission {choice.Number}"
            : name;
    }

    private static bool SpansWorlds(CampaignMap pack)
    {
        ArgumentNullException.ThrowIfNull(pack);
        return pack.Missions.Select(mission => mission.World)
            .Distinct(StringComparer.Ordinal)
            .Count() > 1;
    }

    public CampaignMissionEntry AddMission(CampaignMapMission choice)
    {
        ArgumentNullException.ThrowIfNull(choice);
        ArgumentNullException.ThrowIfNull(choice.Map);

        var missionId = NextUniqueMissionId();
        var missionNode = new JsonObject
        {
            ["mission_id"] = missionId,
            ["title"] = PlainMissionTitle(choice),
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

    /// <summary>
    /// Copies the chosen PNG, JPEG or BMP into the project folder as card.png, card.jpg or
    /// card.bmp (card-2.png and so on when that name holds another picture) through the safe file
    /// helpers, and then sets CardPicture. <paramref name="validate"/> may refuse the image's
    /// bytes by throwing, before anything is written.
    /// </summary>
    public void SetCardPicture(string sourcePath, Action<byte[]>? validate = null) =>
        SetCardPictureInternal(sourcePath, hooks: null, validate);

    internal void SetCardPictureInternal(
        string sourcePath, ProjectFileAccess.FileAccessHooks? hooks,
        Action<byte[]>? validate = null)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(sourcePath);
        var destinationName = CardPictureDestinationName(sourcePath);
        var bytes = ReadBoundedUnlinkedFile(
            sourcePath, Path.GetFileName(sourcePath), MaxCardPictureBytes, hooks);

        validate?.Invoke(bytes);

        // The saved project may still use an earlier picture, and the player may close without
        // saving, so an existing file is never overwritten: the next free name is taken.
        using var pinnedFolder = ProjectFileAccess.PinDirectory(Folder, hooks);
        var stem = Path.GetFileNameWithoutExtension(destinationName);
        var extension = Path.GetExtension(destinationName);
        for (int copy = 2; ; copy++)
        {
            byte[]? existing;
            using (var existingHandle = ProjectFileAccess.TryOpenRegularFileForRead(
                pinnedFolder, destinationName, destinationName, hooks))
            {
                existing = existingHandle is null
                    ? null : ProjectFileAccess.ReadAllBytes(existingHandle, bytes.LongLength);
            }
            if (existing is null)
            {
                ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
                    pinnedFolder, destinationName, bytes, expectedContentMatcher: null,
                    expectExisting: false, hooks);
                break;
            }
            if (existing.SequenceEqual(bytes))
                break;
            destinationName = $"{stem}-{copy}{extension}";
        }

        CardPicture = destinationName;
    }

    /// <summary>Clears CardPicture (removing the key) without deleting the image file.</summary>
    public void ClearCardPicture()
    {
        CardPicture = string.Empty;
    }

    internal byte[] ReadCardPictureBytes(ProjectFileAccess.FileAccessHooks? hooks = null)
    {
        var fileName = CardPicture;
        if (string.IsNullOrEmpty(fileName))
            throw new FileNotFoundException("No card picture is set for this campaign.");
        if (!IsPlainCardPictureName(fileName))
        {
            throw new InvalidDataException(
                $"Card picture '{fileName}' must be a plain file name directly in the project "
                + "folder.");
        }

        using var pinnedFolder = ProjectFileAccess.PinDirectory(Folder, hooks);
        using var handle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedFolder, fileName, fileName, hooks);
        if (handle is null)
        {
            throw new FileNotFoundException(
                $"Card picture '{fileName}' is missing from the project folder.",
                Path.Combine(Folder, fileName));
        }

        var bytes = ProjectFileAccess.ReadAllBytes(handle, MaxCardPictureBytes);
        if (bytes.LongLength > MaxCardPictureBytes)
        {
            throw new InvalidDataException(
                $"Card picture '{fileName}' exceeds the 64 MiB limit.");
        }
        return bytes;
    }

    internal static bool IsPlainCardPictureName(string fileName)
    {
        if (string.IsNullOrEmpty(fileName) || fileName.Length > 240
            || fileName is "." or ".."
            || fileName.EndsWith('.') || fileName.EndsWith(' '))
        {
            return false;
        }
        foreach (var ch in fileName)
        {
            if (ch <= 0x1F || (ch >= 0x7F && ch <= 0x9F))
                return false;
            if (ch is '/' or '\\' or '<' or '>' or ':' or '"' or '|' or '?' or '*')
                return false;
        }
        var dotIndex = fileName.IndexOf('.');
        var stem = dotIndex >= 0 ? fileName[..dotIndex] : fileName;
        return !WindowsDeviceNamePattern.IsMatch(stem);
    }

    private static string CardPictureDestinationName(string sourcePath)
    {
        var extension = Path.GetExtension(sourcePath);
        if (extension.Equals(".png", StringComparison.OrdinalIgnoreCase))
            return "card.png";
        if (extension.Equals(".jpg", StringComparison.OrdinalIgnoreCase)
            || extension.Equals(".jpeg", StringComparison.OrdinalIgnoreCase))
            return "card.jpg";
        if (extension.Equals(".bmp", StringComparison.OrdinalIgnoreCase))
            return "card.bmp";
        throw new InvalidDataException(
            "Choose a PNG, JPEG or BMP image for the campaign card picture.");
    }

    private static byte[] ReadBoundedUnlinkedFile(
        string path, string displayName, long maxBytes, ProjectFileAccess.FileAccessHooks? hooks)
    {
        PackLibrary.RequireOrdinaryPath(path);
        var fullPath = Path.GetFullPath(path);
        PackLibrary.RequireOrdinaryPath(fullPath);
        var parentPath = Path.GetDirectoryName(fullPath)
            ?? throw new IOException($"Cannot determine parent directory for '{fullPath}'.");
        var leafName = Path.GetFileName(fullPath);

        using var pinnedParent = ProjectFileAccess.PinDirectory(parentPath, hooks);
        using var handle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedParent, leafName, displayName, hooks);
        if (handle is null)
            throw new FileNotFoundException($"Could not find file '{fullPath}'.", path);

        var bytes = ProjectFileAccess.ReadAllBytes(handle, maxBytes);
        if (bytes.LongLength > maxBytes)
        {
            throw new InvalidDataException(
                $"Card picture '{displayName}' exceeds the {maxBytes / (1024 * 1024)} MiB limit.");
        }
        return bytes;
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
        // An ID that a next mission or branch still names counts as taken even when its mission
        // was removed; a new mission given that ID would quietly become the old target.
        var usedIds = missions.Select(mission => mission.MissionId)
            .Concat(missions.SelectMany(mission => mission.TargetIds()));
        // The game compares IDs without regard to case.
        var existing = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        int highest = 0;
        foreach (var id in usedIds)
        {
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
    /// <summary>Target word that ends the campaign; no mission may use it as its ID.</summary>
    public const string EndTarget = "end";

    /// <summary>Condition name for "all secondary objectives are done".</summary>
    public const string SecondaryCompleteCondition = "on_secondary_complete";

    /// <summary>Condition name for "a secondary objective is missed".</summary>
    public const string SecondaryFailedCondition = "on_secondary_failed";

    /// <summary>The two branch condition names the game knows, in campaign-file order.</summary>
    public static readonly string[] KnownBranchConditions =
        [SecondaryCompleteCondition, SecondaryFailedCondition];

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

    /// <summary>Target of "all secondary objectives are done"; null when there is no branch.</summary>
    public string? SecondaryCompleteTarget
    {
        get => GetBranchConditionTarget(SecondaryCompleteCondition);
        set => SetBranchConditionTarget(SecondaryCompleteCondition, value);
    }

    /// <summary>Target of "a secondary objective is missed"; null when there is no branch.</summary>
    public string? SecondaryFailedTarget
    {
        get => GetBranchConditionTarget(SecondaryFailedCondition);
        set => SetBranchConditionTarget(SecondaryFailedCondition, value);
    }

    /// <summary>
    /// Reads one branch condition's target from branch_conditions. Returns null when the
    /// condition is absent, when branch_conditions is not a JSON object, or when the stored
    /// value is not a string; unknown condition names stay in the JSON untouched.
    /// </summary>
    public string? GetBranchConditionTarget(string condition)
    {
        if (BranchConditions is JsonObject obj
            && obj.TryGetPropertyValue(condition, out var value)
            && value is JsonValue scalar
            && scalar.GetValueKind() == JsonValueKind.String
            && scalar.TryGetValue<string>(out var text))
        {
            return text;
        }
        return null;
    }

    /// <summary>
    /// Sets one branch condition's target, creating branch_conditions when needed and
    /// removing the key when target is null or empty ("no branch"). A branch_conditions
    /// value that is not a JSON object is never overwritten, so odd saved JSON survives.
    /// </summary>
    public void SetBranchConditionTarget(string condition, string? target)
    {
        if (BranchConditions is JsonObject obj)
        {
            if (string.IsNullOrEmpty(target))
                obj.Remove(condition);
            else
                obj[condition] = target;
            return;
        }
        if (BranchConditions is null && !string.IsNullOrEmpty(target))
        {
            var created = new JsonObject { [condition] = target };
            BranchConditions = created;
        }
    }

    /// <summary>
    /// The stored value to show in a branch picker for one condition: its text target, or
    /// the raw JSON of a non-text value (shown as an invalid entry), or null when the key
    /// is absent or its text is empty. Unlike <see cref="GetBranchConditionTarget"/> this
    /// keeps a non-text value visible so choosing "No branch" can clear it.
    /// </summary>
    public string? GetBranchConditionDisplayTarget(string condition)
    {
        if (BranchConditions is JsonObject obj
            && obj.TryGetPropertyValue(condition, out var value))
        {
            if (value is JsonValue scalar
                && scalar.GetValueKind() == JsonValueKind.String
                && scalar.TryGetValue<string>(out var text))
            {
                return text;
            }
            // JSON null means "no target", as in the bridge. Anything else that isn't text is
            // shown as its raw JSON, an invalid entry.
            return value?.ToJsonString();
        }
        return null;
    }

    /// <summary>
    /// Lists the known condition names whose stored value is not a text target. They are
    /// reported as problems beside the branch lists and cleared by choosing "No branch".
    /// </summary>
    public IReadOnlyList<string> NonTextBranchConditions()
    {
        var names = new List<string>();
        if (BranchConditions is JsonObject obj)
        {
            foreach (var (key, value) in obj)
            {
                if (value is null || Array.IndexOf(KnownBranchConditions, key) < 0)
                    continue;
                if (value is JsonValue scalar
                    && scalar.GetValueKind() == JsonValueKind.String
                    && scalar.TryGetValue<string>(out _))
                {
                    continue;
                }
                names.Add(key);
            }
        }
        return names;
    }

    /// <summary>Every mission ID that the next mission and the branches name.</summary>
    public IEnumerable<string> TargetIds()
    {
        if (!string.IsNullOrEmpty(NextMissionId))
            yield return NextMissionId;
        if (BranchConditions is not JsonObject branches)
            yield break;
        foreach (var (condition, _) in branches)
        {
            if (GetBranchConditionTarget(condition) is { Length: > 0 } target)
                yield return target;
        }
    }

    /// <summary>
    /// Lists the condition names in branch_conditions that the game does not know. They are
    /// kept in the file and reported as problems; they are never deleted here.
    /// </summary>
    public IReadOnlyList<string> UnknownBranchConditionNames()
    {
        var names = new List<string>();
        if (BranchConditions is JsonObject obj)
        {
            foreach (var (key, _) in obj)
            {
                if (Array.IndexOf(KnownBranchConditions, key) < 0)
                    names.Add(key);
            }
        }
        return names;
    }

    /// <summary>True when branch_conditions is absent or a JSON object (editable shape).</summary>
    public bool BranchConditionsIsEditable => BranchConditions is null or JsonObject;

    /// <summary>
    /// True when any branch condition has a non-empty target. An empty string means
    /// "no branch", like a missing key.
    /// </summary>
    public bool HasAnyBranchTarget()
    {
        if (BranchConditions is JsonObject obj)
        {
            foreach (var (_, value) in obj)
            {
                if (value is JsonValue scalar
                    && scalar.GetValueKind() == JsonValueKind.String
                    && scalar.TryGetValue<string>(out var text)
                    && text.Length > 0)
                {
                    return true;
                }
            }
        }
        return false;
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
