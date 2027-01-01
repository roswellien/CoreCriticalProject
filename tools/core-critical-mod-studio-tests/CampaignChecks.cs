using System.IO;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

internal static class CampaignChecks
{
    public static void RunProject(string root)
    {
        CheckCreateOpenRoundTripAndUnknownFields(root);
        CheckMissingAndUntypedStudio(root);
        CheckExternalEditRefusal(root);
        CheckNonEmptyAndInstallLocationRefusal(root);
        CheckMissionOperationsAndUniqueIds(root);
        CheckAddMissionTitles(root);
        CheckAcceptMapUpdate(root);
        CheckSetMissionMap(root);
        CheckCardPicture(root);
        CheckMalformedDocuments(root);
        CheckBrowserCampaignOpens(root);
        CheckBranchConditions(root);
    }

    public static async Task RunBridgeAsync(string root)
    {
        await CheckBridgeArgumentsAndValidRepliesAsync(root);
        await CheckBridgeMalformedRepliesAsync(root);
        await CheckBridgeErrorsDeadlinesAndCancellationAsync(root);
    }

    public static async Task RunExportsAndInstallAsync(string root)
    {
        await CheckCampaignExportLifecycleAsync(root);
        await CheckInstallAndTestCampaignAndDefaultAsync(root);
    }

    private static void CheckCreateOpenRoundTripAndUnknownFields(string root)
    {
        var missingTarget = Path.Combine(root, "nested", "created-campaign");
        var created = CampaignProject.Create(missingTarget, "iron_march", "Iron March");
        Require(created.Kind == ProjectKind.Campaign && !created.IsDirty
            && created.Id == "iron_march" && created.Title == "Iron March"
            && created.Author == "" && created.Version == "1.0.0"
            && created.Description == "" && created.CardPicture == ""
            && !created.Document.ContainsKey("card_picture")
            && created.Missions.Count == 0
            && created.Studio is not null,
            "CampaignProject.Create did not initialize expected fields.");

        var studioText = File.ReadAllText(Path.Combine(missingTarget, "studio.json"));
        var studioNode = JsonNode.Parse(studioText)!.AsObject();
        Require(studioNode["type"]?.GetValue<string>() == "campaign",
            "CampaignProject.Create did not write studio.json type.");

        var openedViaStudio = StudioProject.Open(missingTarget);
        Require(openedViaStudio is CampaignProject openedCampaign && !openedCampaign.IsDirty
            && openedCampaign.Id == "iron_march" && openedCampaign.Title == "Iron March",
            "StudioProject.Open did not reopen the created campaign.");

        var emptyTarget = Folder(root, "empty-create");
        var fromEmpty = CampaignProject.Create(emptyTarget, "empty_ok", "Empty OK");
        Require(fromEmpty.Id == "empty_ok" && !fromEmpty.IsDirty,
            "CampaignProject.Create refused an existing empty folder.");

        // Keep unknown fields and formatting byte-for-byte when nothing changes.
        var preserveFolder = Folder(root, "preserve-bytes");
        const string campaignText =
            "{\r\n  \"format\": \"MW3_CAMPAIGN_V1\",\r\n  \"campaign_id\": \"damocles\",\r\n"
            + "  \"campaign_title\": \"Operation Damocles\",\r\n  \"author\": \"Pilot\",\r\n"
            + "  \"version\": \"1.2.3\",\r\n  \"description\": \"Desc\",\r\n"
            + "  \"future_meta\": { \"flag\": true, \"num\": 1e+02 },\r\n"
            + "  \"missions\": [\r\n    {\r\n      \"mission_id\": \"m01\",\r\n"
            + "      \"title\": \"First\",\r\n      \"pack_id\": \"pack_a\",\r\n"
            + "      \"world\": \"alpha\",\r\n      \"mission_number\": 1,\r\n"
            + "      \"pack_version\": \"1.0.0\",\r\n      \"pack_fingerprint\": \"fp1\",\r\n"
            + "      \"briefing_text\": \"Scout\",\r\n      \"next_mission_id\": null,\r\n"
            + "      \"branch_conditions\": { \"win\": \"m01\" },\r\n"
            + "      \"salvage_config\": { \"enabled\": true },\r\n"
            + "      \"pilot_roster\": [ { \"callsign\": \"Viper\" } ],\r\n"
            + "      \"unknown_mission_field\": [1, 2]\r\n    }\r\n  ]\r\n}\r\n";
        const string studioRaw =
            "{\r\n  \"type\": \"campaign\",\r\n  \"extra_view\": { \"zoom\": 1.50 }\r\n}\r\n";
        var bom = Encoding.UTF8.GetPreamble();
        var campaignBytes = bom.Concat(Encoding.UTF8.GetBytes(campaignText)).ToArray();
        var studioBytes = bom.Concat(Encoding.UTF8.GetBytes(studioRaw)).ToArray();
        var campaignPath = Path.Combine(preserveFolder, "campaign.json");
        var studioPath = Path.Combine(preserveFolder, "studio.json");
        File.WriteAllBytes(campaignPath, campaignBytes);
        File.WriteAllBytes(studioPath, studioBytes);

        var project = CampaignProject.Open(preserveFolder);
        Require(!project.IsDirty, "Freshly opened campaign started dirty.");
        project.Id = "damocles";
        project.Title = "Operation Damocles";
        project.Author = "Pilot";
        project.Version = "1.2.3";
        project.Description = "Desc";
        var m0 = project.Missions[0];
        m0.MissionId = "m01";
        m0.Title = "First";
        m0.BriefingText = "Scout";
        m0.NextMissionId = null;
        m0.BranchConditions = JsonNode.Parse("""{"win":"m01"}""");
        m0.SalvageConfig = JsonNode.Parse("""{"enabled":true}""");
        m0.PilotRoster = JsonNode.Parse("""[{"callsign":"Viper"}]""");
        project.MoveMission(0, 0);
        Require(!project.IsDirty, "Setting equal values marked campaign dirty.");

        project.Save();
        Require(File.ReadAllBytes(campaignPath).SequenceEqual(campaignBytes)
            && File.ReadAllBytes(studioPath).SequenceEqual(studioBytes),
            "Saving an unchanged campaign rewrote file bytes.");

        // Edit typed fields and studio.json, then verify unknown fields survive save/reopen.
        project.Title = "Operation Damocles II";
        project.Author = "Commander";
        project.Version = "2.0.0";
        project.Description = "Updated";
        m0.Title = "Updated First";
        m0.BriefingText = "New briefing";
        m0.NextMissionId = "m01";
        m0.BranchConditions = new JsonObject { ["bonus"] = "m01" };
        m0.SalvageConfig = new JsonObject { ["enabled"] = false };
        m0.PilotRoster = new JsonArray("Alpha");
        project.Studio!["note"] = "kept";
        Require(project.IsDirty, "Editing fields did not mark campaign dirty.");
        project.Save();
        Require(!project.IsDirty, "Save did not clear IsDirty.");

        var reopened = CampaignProject.Open(preserveFolder);
        Require(reopened.Title == "Operation Damocles II" && reopened.Author == "Commander"
            && reopened.Version == "2.0.0" && reopened.Description == "Updated"
            && reopened.Document["future_meta"]?["flag"]?.GetValue<bool>() == true
            && reopened.Missions[0].Title == "Updated First"
            && reopened.Missions[0].BriefingText == "New briefing"
            && reopened.Missions[0].NextMissionId == "m01"
            && reopened.Missions[0].BranchConditions?["bonus"]?.GetValue<string>() == "m01"
            && reopened.Missions[0].SalvageConfig?["enabled"]?.GetValue<bool>() == false
            && reopened.Missions[0].PilotRoster?[0]?.GetValue<string>() == "Alpha"
            && reopened.Missions[0].Node["unknown_mission_field"] is JsonArray extraArr
            && extraArr.Count == 2
            && reopened.Studio?["note"]?.GetValue<string>() == "kept"
            && reopened.Studio?["extra_view"]?["zoom"]?.GetValue<double>() == 1.5,
            "Save/reopen lost edited or unknown fields.");
    }

    private static void CheckMissingAndUntypedStudio(string root)
    {
        var noStudio = Folder(root, "no-studio");
        File.WriteAllText(Path.Combine(noStudio, "campaign.json"),
            """{"format":"MW3_CAMPAIGN_V1","campaign_id":"solo","missions":[]}""");
        var opened = CampaignProject.Open(noStudio);
        Require(opened.Studio is null && !opened.IsDirty,
            "Missing studio.json should open cleanly with null Studio.");
        opened.Title = "Solo Title";
        opened.Save();
        Require(!File.Exists(Path.Combine(noStudio, "studio.json")),
            "Save created studio.json when it was absent at open.");

        var untypedStudio = Folder(root, "untyped-studio");
        File.WriteAllText(Path.Combine(untypedStudio, "campaign.json"),
            """{"format":"MW3_CAMPAIGN_V1","campaign_id":"legacy","missions":[]}""");
        var studioPath = Path.Combine(untypedStudio, "studio.json");
        const string legacyStudio = "{\r\n  \"panel\": \"missions\"\r\n}\r\n";
        File.WriteAllText(studioPath, legacyStudio);
        var beforeStudio = File.ReadAllBytes(studioPath);
        var openedUntyped = CampaignProject.Open(untypedStudio);
        Require(openedUntyped.Studio is not null && !openedUntyped.IsDirty,
            "studio.json without type was not accepted.");
        openedUntyped.Title = "Legacy Title";
        openedUntyped.Save();
        Require(File.ReadAllBytes(studioPath).SequenceEqual(beforeStudio),
            "Saving campaign.json altered untouched untyped studio.json.");
    }

    private static void CheckExternalEditRefusal(string root)
    {
        var folder = Path.Combine(root, "external-edit");
        var project = CampaignProject.Create(folder, "ext_test", "External Test");
        var campaignPath = Path.Combine(folder, "campaign.json");
        var studioPath = Path.Combine(folder, "studio.json");

        // External edit to studio.json must block Save before writing campaign.json.
        var campaignBefore = File.ReadAllBytes(campaignPath);
        var studioOriginal = File.ReadAllBytes(studioPath);
        File.AppendAllText(studioPath, " ");
        project.Title = "Should Not Write";
        Expect<IOException>(project.Save,
            "Save did not refuse an externally modified studio.json.");
        Require(File.ReadAllBytes(campaignPath).SequenceEqual(campaignBefore) && project.IsDirty,
            "External edit in studio.json still wrote campaign.json or cleared IsDirty.");

        // Restore studio.json, then externally edit campaign.json while studio is dirty.
        File.WriteAllBytes(studioPath, studioOriginal);
        project.Studio!["pane"] = "details";
        var studioBefore = File.ReadAllBytes(studioPath);
        File.AppendAllText(campaignPath, " ");
        Expect<IOException>(project.Save,
            "Save did not refuse an externally modified campaign.json.");
        Require(File.ReadAllBytes(studioPath).SequenceEqual(studioBefore) && project.IsDirty,
            "External edit in campaign.json still wrote studio.json or cleared IsDirty.");
    }

    private static void CheckNonEmptyAndInstallLocationRefusal(string root)
    {
        var occupied = Folder(root, "occupied-campaign");
        var keepFile = Path.Combine(occupied, "keep.txt");
        File.WriteAllText(keepFile, "stay");
        Expect<IOException>(() => CampaignProject.Create(occupied, "id", "Title"),
            "Create accepted a non-empty folder.");
        Require(File.ReadAllText(keepFile) == "stay"
            && Directory.GetFileSystemEntries(occupied).Length == 1,
            "Refused Create modified the non-empty folder.");

        var install = Folder(root, "install-root");
        var inside = Path.Combine(install, "new-campaign");
        Expect<IOException>(() => CampaignProject.Create(inside, "id", "Title", install),
            "Create accepted a folder inside the install root.");
        Require(!Directory.Exists(inside),
            "Refused Create inside install root created a folder.");
    }

    private static void CheckMissionOperationsAndUniqueIds(string root)
    {
        var folder = Path.Combine(root, "mission-ops");
        var project = CampaignProject.Create(folder, "ops", "Ops");
        var mapA = MakeMap("map_a", "Map A", "1.0.0", "fp-a", ("alpha", 1), ("alpha", 2));
        var mapB = MakeMap("map_b", "Map B", "2.1.0", "fp-b", ("beta", 3));

        var first = project.AddMission(mapA.Missions[0]);
        var second = project.AddMission(mapB.Missions[0]);
        var third = project.AddMission(mapA.Missions[1]);
        Require(first.MissionId == "m01" && second.MissionId == "m02" && third.MissionId == "m03",
            "AddMission did not generate sequential m01, m02, m03 IDs.");
        Require(second.PackId == "map_b" && second.World == "beta" && second.MissionNumber == 3
            && second.PackVersion == "2.1.0" && second.PackFingerprint == "fp-b",
            "AddMission did not copy map pack fields.");

        first.NextMissionId = "m02";
        project.RemoveMission(1);
        Require(project.Missions.Count == 2 && project.Missions[0].MissionId == "m01"
            && project.Missions[1].MissionId == "m03",
            "RemoveMission removed the wrong entry.");
        Require(project.Missions[0].NextMissionId == "m02",
            "RemoveMission silently cleared a dangling next_mission_id.");

        var fourth = project.AddMission(mapB.Missions[0]);
        Require(fourth.MissionId == "m04",
            "AddMission reused or collided with an existing mission ID.");

        project.MoveMission(2, 0);
        project.MoveMission(0, 1);
        Require(project.Missions.Select(m => m.MissionId)
            .SequenceEqual(new[] { "m01", "m04", "m03" }),
            "MoveMission produced the wrong order.");

        project.Save();
        var reopened = CampaignProject.Open(folder);
        Require(reopened.Missions.Select(m => m.MissionId)
            .SequenceEqual(new[] { "m01", "m04", "m03" }),
            "Mission order did not persist across Save/Open.");

        Expect<ArgumentOutOfRangeException>(() => reopened.RemoveMission(-1),
            "RemoveMission accepted negative index.");
        Expect<ArgumentOutOfRangeException>(() => reopened.RemoveMission(3),
            "RemoveMission accepted out-of-range index.");
        Expect<ArgumentOutOfRangeException>(() => reopened.MoveMission(0, 3),
            "MoveMission accepted out-of-range target.");
    }

    // A mission added from a pack is titled with the pack's plain name, plus the mission
    // number or the world when the pack holds more than one of them.
    private static void CheckAddMissionTitles(string root)
    {
        var folder = Folder(root, "mission-titles");
        var project = CampaignProject.Create(folder, "titles", "Titles");
        var single = MakeMap("solo", "Solo Pack", "1.0.0", "fp-s", ("solo", 1));
        var two = MakeMap("duo", "Duo Pack", "1.0.0", "fp-d", ("duo", 1), ("duo", 2));
        var worlds = MakeMap("worlds", "Worlds Pack", "1.0.0", "fp-w", ("alpha", 1), ("beta", 2));
        var unnamed = MakeMap("plain_id", "", "1.0.0", "fp-p", ("plain_id", 1));

        Require(project.AddMission(single.Missions[0]).Title == "Solo Pack",
            "A mission from a one-mission pack did not get the pack's name as title.");
        Require(project.AddMission(two.Missions[1]).Title == "Duo Pack, mission 2",
            "A mission from a two-mission pack did not get ', mission N' in its title.");
        Require(project.AddMission(worlds.Missions[1]).Title == "Worlds Pack, beta mission 2",
            "A mission from a two-world pack did not get ', WORLD mission N' in its title.");
        Require(project.AddMission(unnamed.Missions[0]).Title == "plain_id",
            "A pack without a name did not give its ID as the mission's title.");

        Require(CampaignProject.PlainMissionListText(single.Missions[0]) == "Mission 1"
            && CampaignProject.PlainMissionListText(worlds.Missions[1]) == "beta, mission 2",
            "PlainMissionListText did not give 'Mission N' or 'WORLD, mission N'.");
    }

    private static void CheckAcceptMapUpdate(string root)
    {
        var folder = Path.Combine(root, "map-update");
        var project = CampaignProject.Create(folder, "upd", "Update");
        var mapA = MakeMap("map_a", "Map A", "1.0.0", "fp-old", ("alpha", 1), ("alpha", 2));
        var mapB = MakeMap("map_b", "Map B", "1.0.0", "fp-b", ("beta", 1));

        project.AddMission(mapA.Missions[0]);
        project.AddMission(mapB.Missions[0]);
        project.AddMission(mapA.Missions[1]);
        project.Save();
        Require(!project.IsDirty, "Save did not clear IsDirty.");

        var updatedMapA = MakeMap("map_a", "Map A", "1.1.0", "fp-new", ("alpha", 1), ("alpha", 2));
        int count = project.AcceptMapUpdate(updatedMapA);
        Require(count == 2 && project.IsDirty,
            "AcceptMapUpdate did not refresh every mission of the updated map.");
        Require(project.Missions[0].PackVersion == "1.1.0"
            && project.Missions[0].PackFingerprint == "fp-new"
            && project.Missions[2].PackVersion == "1.1.0"
            && project.Missions[2].PackFingerprint == "fp-new"
            && project.Missions[1].PackVersion == "1.0.0"
            && project.Missions[1].PackFingerprint == "fp-b",
            "AcceptMapUpdate updated the wrong mission stamps.");

        project.Save();
        Require(project.AcceptMapUpdate(updatedMapA) == 0 && !project.IsDirty,
            "AcceptMapUpdate dirtied the project when stamps were already current.");
    }

    private static void CheckSetMissionMap(string root)
    {
        var folder = Path.Combine(root, "set-map");
        Directory.CreateDirectory(folder);
        // A browser project names only the pack; its other fields must survive the repair.
        File.WriteAllText(Path.Combine(folder, "campaign.json"),
            """
            {"format":"MW3_CAMPAIGN_V1","missions":[{"mission_id":"m01","title":"Landing",
            "pack_id":"gone","briefing_text":"Hold the beach","custom":7}]}
            """);
        var project = CampaignProject.Open(folder);
        var map = MakeMap("map_a", "Map A", "2.0.0", "fp-a", ("alpha", 3));
        project.SetMissionMap(0, map.Missions[0]);
        project.Save();

        var mission = CampaignProject.Open(folder).Missions[0];
        Require(mission.PackId == "map_a" && mission.World == "alpha" && mission.MissionNumber == 3
            && mission.PackVersion == "2.0.0" && mission.PackFingerprint == "fp-a",
            "SetMissionMap did not save the whole map choice.");
        Require(mission.MissionId == "m01" && mission.Title == "Landing"
            && mission.BriefingText == "Hold the beach"
            && mission.Node["custom"]?.GetValue<int>() == 7,
            "SetMissionMap lost the mission's own fields.");
        Expect<ArgumentOutOfRangeException>(() => project.SetMissionMap(1, map.Missions[0]),
            "SetMissionMap accepted an out-of-range index.");
    }

    private static void CheckCardPicture(string root)
    {
        var folder = Path.Combine(root, "card-picture");
        var project = CampaignProject.Create(folder, "pic_test", "Picture Test");
        project.Document["future_extra"] = "kept";
        project.Save();

        // Clearing when already unset is a no-op and does not dirty the project.
        project.ClearCardPicture();
        Require(project.CardPicture == "" && !project.IsDirty
            && !project.Document.ContainsKey("card_picture"),
            "Clearing an absent card picture dirtied the project or added a key.");

        var sources = Folder(root, "card-picture-sources");
        var pngOne = Path.Combine(sources, "first.png");
        var pngTwo = Path.Combine(sources, "second.PNG");
        var jpegSrc = Path.Combine(sources, "banner.JPEG");
        var bmpSrc = Path.Combine(sources, "art.bmp");
        var gifSrc = Path.Combine(sources, "unsupported.gif");
        var pngOneBytes = new byte[] { 0x89, 0x50, 0x4E, 0x47, 1, 2, 3, 4 };
        var pngTwoBytes = new byte[] { 0x89, 0x50, 0x4E, 0x47, 5, 6, 7, 8, 9 };
        var jpegBytes = new byte[] { 0xFF, 0xD8, 0xFF, 0xE0, 10, 11 };
        var bmpBytes = new byte[] { 0x42, 0x4D, 12, 13, 14 };
        File.WriteAllBytes(pngOne, pngOneBytes);
        File.WriteAllBytes(pngTwo, pngTwoBytes);
        File.WriteAllBytes(jpegSrc, jpegBytes);
        File.WriteAllBytes(bmpSrc, bmpBytes);
        File.WriteAllBytes(gifSrc, new byte[] { 0x47, 0x49, 0x46, 0x38 });

        // SetCardPicture copies via ProjectFileAccess, sets CardPicture and marks dirty.
        var pinnedDirs = new List<string>();
        var hooks = new ProjectFileAccess.FileAccessHooks
        {
            OnDirectoryPinned = dir => pinnedDirs.Add(dir)
        };
        project.SetCardPictureInternal(pngOne, hooks);
        var cardPngPath = Path.Combine(folder, "card.png");
        var sourcesFull = Path.GetFullPath(sources);
        var folderFull = Path.GetFullPath(folder);
        Require(project.CardPicture == "card.png" && project.IsDirty
            && File.ReadAllBytes(cardPngPath).SequenceEqual(pngOneBytes)
            && pinnedDirs.Any(d => d.Equals(sourcesFull, StringComparison.OrdinalIgnoreCase))
            && pinnedDirs.Any(d => d.Equals(folderFull, StringComparison.OrdinalIgnoreCase)),
            "SetCardPicture did not copy card.png through safe file helpers or set CardPicture.");

        // A second picture takes the next free name: the saved project may still use the first.
        project.SetCardPicture(pngTwo);
        Require(project.CardPicture == "card-2.png"
            && File.ReadAllBytes(Path.Combine(folder, "card-2.png")).SequenceEqual(pngTwoBytes)
            && File.ReadAllBytes(cardPngPath).SequenceEqual(pngOneBytes),
            "Choosing a second picture changed the first before the project was saved.");

        // A picture the caller refuses changes neither the project nor its folder.
        var filesBefore = Directory.GetFiles(folder).Length;
        Expect<InvalidDataException>(
            () => project.SetCardPicture(
                jpegSrc, _ => throw new InvalidDataException("not an image")),
            "SetCardPicture ignored a refused picture.");
        Require(project.CardPicture == "card-2.png"
            && Directory.GetFiles(folder).Length == filesBefore,
            "A refused picture was still copied into the project.");

        // A file over the size limit is refused before the picture decoder sees it.
        var hugeSrc = Path.Combine(sources, "huge.png");
        using (var huge = new FileStream(hugeSrc, FileMode.CreateNew))
            huge.SetLength(CampaignProject.MaxCardPictureBytes + 1);
        Expect<InvalidDataException>(
            () => project.SetCardPicture(
                hugeSrc, _ => throw new Exception("An oversized picture was decoded.")),
            "SetCardPicture accepted a picture over the size limit.");
        File.Delete(hugeSrc);
        Require(project.CardPicture == "card-2.png"
            && Directory.GetFiles(folder).Length == filesBefore,
            "An oversized picture was still copied into the project.");

        // Picking the project's own card.png in place keeps its bytes.
        project.SetCardPicture(cardPngPath);
        Require(project.CardPicture == "card.png"
            && File.ReadAllBytes(cardPngPath).SequenceEqual(pngOneBytes),
            "SetCardPicture failed when given the project's existing card.png.");

        // .jpeg -> card.jpg and .bmp -> card.bmp.
        project.SetCardPicture(jpegSrc);
        Require(project.CardPicture == "card.jpg"
            && File.ReadAllBytes(Path.Combine(folder, "card.jpg")).SequenceEqual(jpegBytes),
            "SetCardPicture did not copy .jpeg as card.jpg.");

        project.SetCardPicture(bmpSrc);
        Require(project.CardPicture == "card.bmp"
            && File.ReadAllBytes(Path.Combine(folder, "card.bmp")).SequenceEqual(bmpBytes),
            "SetCardPicture did not copy .bmp as card.bmp.");

        // Save and reopen preserves card_picture and unknown fields.
        project.Save();
        var reopened = CampaignProject.Open(folder);
        Require(reopened.CardPicture == "card.bmp"
            && reopened.Document["future_extra"]?.GetValue<string>() == "kept"
            && !reopened.IsDirty,
            "Saved card_picture or unknown field did not round-trip.");

        // Unsupported extension and missing source fail without changing CardPicture.
        Expect<InvalidDataException>(() => reopened.SetCardPicture(gifSrc),
            "SetCardPicture accepted an unsupported extension.");
        Expect<FileNotFoundException>(
            () => reopened.SetCardPicture(Path.Combine(sources, "missing.png")),
            "SetCardPicture accepted a missing source file.");
        Require(reopened.CardPicture == "card.bmp" && !reopened.IsDirty,
            "Failed SetCardPicture altered CardPicture or dirtied the project.");

        // ClearCardPicture removes the key and leaves the file on disk.
        reopened.ClearCardPicture();
        Require(reopened.CardPicture == "" && reopened.IsDirty
            && !reopened.Document.ContainsKey("card_picture")
            && File.Exists(Path.Combine(folder, "card.bmp")),
            "ClearCardPicture did not remove card_picture or deleted the image file.");
        reopened.Save();
        var cleared = CampaignProject.Open(folder);
        Require(cleared.CardPicture == ""
            && !cleared.Document.ContainsKey("card_picture")
            && File.Exists(Path.Combine(folder, "card.bmp"))
            && cleared.Document["future_extra"]?.GetValue<string>() == "kept",
            "Cleared card_picture did not stay removed or lost unknown fields.");

        // ReadCardPictureBytes refuses non-plain names and missing files.
        cleared.CardPicture = "sub/card.png";
        Expect<InvalidDataException>(() => cleared.ReadCardPictureBytes(),
            "ReadCardPictureBytes accepted a path with a folder.");
        cleared.CardPicture = "absent.png";
        Expect<FileNotFoundException>(() => cleared.ReadCardPictureBytes(),
            "ReadCardPictureBytes accepted a missing picture.");
    }

    private static void CheckMalformedDocuments(string root)
    {
        var cases = new (string Name, string ExpectedField, string Json)[]
        {
            ("missing-format", "format", """{"missions":[]}"""),
            ("wrong-format", "format", """{"format":"MW3_MAP_PACK_V1","missions":[]}"""),
            ("nonstring-format", "format", """{"format":1,"missions":[]}"""),
            ("missing-missions", "missions", """{"format":"MW3_CAMPAIGN_V1"}"""),
            ("object-missions", "missions", """{"format":"MW3_CAMPAIGN_V1","missions":{}}"""),
            ("nonobject-mission", "missions", """{"format":"MW3_CAMPAIGN_V1","missions":[42]}"""),
            ("bad-id", "campaign_id",
                """{"format":"MW3_CAMPAIGN_V1","campaign_id":7,"missions":[]}"""),
            ("bad-title", "campaign_title",
                """{"format":"MW3_CAMPAIGN_V1","campaign_title":null,"missions":[]}"""),
            ("bad-author", "author",
                """{"format":"MW3_CAMPAIGN_V1","author":true,"missions":[]}"""),
            ("bad-version", "version",
                """{"format":"MW3_CAMPAIGN_V1","version":1,"missions":[]}"""),
            ("bad-description", "description",
                """{"format":"MW3_CAMPAIGN_V1","description":[],"missions":[]}"""),
            ("bad-card-picture", "card_picture",
                """{"format":"MW3_CAMPAIGN_V1","card_picture":123,"missions":[]}"""),
            ("bad-mission-id", "mission_id",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"mission_id":1}]}"""),
            ("bad-mission-title", "title",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"title":false}]}"""),
            ("bad-pack-id", "pack_id",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"pack_id":null}]}"""),
            ("bad-world", "world",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"world":12}]}"""),
            ("bad-pack-version", "pack_version",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"pack_version":2}]}"""),
            ("bad-pack-fingerprint", "pack_fingerprint",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"pack_fingerprint":{}}]}"""),
            ("bad-briefing", "briefing_text",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"briefing_text":[]}]}"""),
            ("bad-next", "next_mission_id",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"next_mission_id":99}]}"""),
            ("bad-number-string", "mission_number",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"mission_number":"1"}]}"""),
            ("bad-number-float", "mission_number",
                """{"format":"MW3_CAMPAIGN_V1","missions":[{"mission_number":1.5}]}""")
        };

        foreach (var (name, expectedField, json) in cases)
        {
            var folder = Folder(root, "malformed-" + name);
            File.WriteAllText(Path.Combine(folder, "campaign.json"), json);
            try
            {
                CampaignProject.Open(folder);
                throw new Exception($"Malformed campaign was accepted: {name}");
            }
            catch (InvalidDataException error)
            {
                Require(error.Message.Contains(expectedField, StringComparison.Ordinal),
                    $"Malformed {name} error did not name '{expectedField}': {error.Message}");
            }
        }

        var mechFolder = Folder(root, "wrong-kind-mech");
        File.WriteAllText(Path.Combine(mechFolder, "project.json"),
            """{"version":1,"lods":[{},{}],"model":"hatamoto"}""");
        Expect<InvalidDataException>(() => CampaignProject.Open(mechFolder),
            "CampaignProject.Open accepted a mech project.");
    }

    private static void CheckBrowserCampaignOpens(string root)
    {
        var folder = Folder(root, "browser-campaign");
        const string browserJson = """
            {
              "format": "MW3_CAMPAIGN_V1",
              "campaign_id": "damocles_campaign",
              "campaign_title": "Operation Damocles",
              "author": "Test Pilot",
              "version": "1.0.0",
              "description": "Browser authored",
              "faction": "Inner Sphere",
              "theater": "Tranquil Sector",
              "missions": [
                {
                  "mission_id": "m01_recon",
                  "pack_id": "c1_recon_pack",
                  "title": "Recon Probe",
                  "briefing_text": "Scout radar.",
                  "next_mission_id": null,
                  "branch_conditions": { "bonus": "m01_recon" },
                  "salvage_config": { "enabled": true, "repair_points": 500 },
                  "pilot_roster": []
                }
              ]
            }
            """;
        var path = Path.Combine(folder, "campaign.json");
        File.WriteAllText(path, browserJson);
        var before = File.ReadAllBytes(path);

        var opened = StudioProject.Open(folder);
        Require(opened is CampaignProject campaign && !campaign.IsDirty
            && campaign.Studio is null && campaign.Missions.Count == 1
            && campaign.Missions[0].MissionId == "m01_recon"
            && campaign.Missions[0].PackId == "c1_recon_pack"
            && campaign.Missions[0].World == ""
            && campaign.Missions[0].MissionNumber is null
            && campaign.Missions[0].PackVersion == ""
            && campaign.Missions[0].PackFingerprint == ""
            && campaign.Missions[0].NextMissionId is null
            && campaign.Missions[0].BranchConditions is JsonObject
            && campaign.Missions[0].SalvageConfig is JsonObject
            && campaign.Missions[0].PilotRoster is JsonArray,
            "Browser-made campaign.json without world fields did not open cleanly.");

        opened.Save();
        Require(File.ReadAllBytes(path).SequenceEqual(before)
            && !File.Exists(Path.Combine(folder, "studio.json")),
            "Saving an unmodified browser campaign altered bytes or created studio.json.");
    }

    private static void CheckBranchConditions(string root)
    {
        // A removed mission's ID is not given to a new one while a branch still names it.
        var removedFolder = Folder(root, "branch-removed-target");
        var removedTarget = CampaignProject.Create(removedFolder, "removed", "Removed");
        var branchMap = MakeMap("map_a", "Map A", "1.0.0", "fp-a", ("alpha", 1)).Missions[0];
        var first = removedTarget.AddMission(branchMap);
        removedTarget.AddMission(branchMap);
        var third = removedTarget.AddMission(branchMap);
        first.NextMissionId = third.MissionId;
        removedTarget.RemoveMission(2);
        removedTarget.Save();
        var added = CampaignProject.Open(removedFolder).AddMission(branchMap);
        Require(third.MissionId == "m03" && added.MissionId == "m04",
            "A new mission took the ID of a removed mission that a branch still names.");

        var folder = Folder(root, "branch-conditions");
        var project = CampaignProject.Create(folder, "branchy", "Branchy");
        var mapA = MakeMap("map_a", "Map A", "1.0.0", "fp-a", ("alpha", 1), ("alpha", 2), ("alpha", 3));
        var m1 = project.AddMission(mapA.Missions[0]);
        var m2 = project.AddMission(mapA.Missions[1]);
        var m3 = project.AddMission(mapA.Missions[2]);

        // Defaults: no next mission and no branches.
        Require(m1.NextMissionId is null && m1.SecondaryCompleteTarget is null
            && m1.SecondaryFailedTarget is null && !m1.HasAnyBranchTarget()
            && m1.UnknownBranchConditionNames().Count == 0 && m1.BranchConditionsIsEditable,
            "A new mission did not start without branch targets.");

        // Typed setters write the two conditions, and "end" is a valid target.
        m1.NextMissionId = CampaignMissionEntry.EndTarget;
        m1.SecondaryCompleteTarget = "m3";
        m1.SecondaryFailedTarget = "m2";
        Require(m1.NextMissionId == "end"
            && m1.SecondaryCompleteTarget == "m3"
            && m1.SecondaryFailedTarget == "m2"
            && m1.HasAnyBranchTarget()
            && m1.BranchConditions is JsonObject branches
            && branches.Count == 2,
            "Typed branch setters did not write the two conditions.");

        // Clearing a target removes just that key.
        m1.SecondaryFailedTarget = null;
        Require(m1.SecondaryFailedTarget is null
            && m1.SecondaryCompleteTarget == "m3"
            && m1.BranchConditions is JsonObject cleared
            && cleared.Count == 1 && cleared.ContainsKey("on_secondary_complete"),
            "Clearing a branch target did not remove only that key.");

        // Unknown condition names are kept and reported, never deleted.
        m2.BranchConditions = new JsonObject
        {
            ["on_secondary_failed"] = "m3",
            ["stealth"] = "m3",
        };
        Require(m2.UnknownBranchConditionNames().SequenceEqual(new[] { "stealth" })
            && m2.SecondaryFailedTarget == "m3"
            && m2.HasAnyBranchTarget(),
            "Unknown branch condition names were not kept and listed.");

        // A non-object branch_conditions value is not editable and is never overwritten.
        m3.BranchConditions = new JsonArray("unusual", 123);
        Require(!m3.BranchConditionsIsEditable
            && m3.SecondaryCompleteTarget is null
            && !m3.HasAnyBranchTarget()
            && m3.UnknownBranchConditionNames().Count == 0,
            "A non-object branch_conditions was not handled safely.");
        m3.SetBranchConditionTarget(CampaignMissionEntry.SecondaryCompleteCondition, "m2");
        Require(m3.BranchConditions is JsonArray,
            "Setting a condition on a non-object branch_conditions overwrote saved JSON.");

        project.Save();
        var reopened = CampaignProject.Open(folder);
        var r1 = reopened.Missions[0];
        var r2 = reopened.Missions[1];
        var r3 = reopened.Missions[2];
        Require(r1.NextMissionId == "end" && r1.SecondaryCompleteTarget == "m3"
            && r1.SecondaryFailedTarget is null && r1.HasAnyBranchTarget(),
            "Branch targets did not round-trip through Save/Open.");
        Require(r2.UnknownBranchConditionNames().SequenceEqual(new[] { "stealth" })
            && r2.BranchConditions?["stealth"]?.GetValue<string>() == "m3"
            && r2.SecondaryFailedTarget == "m3",
            "Unknown branch condition names were lost or deleted on save.");
        Require(JsonNode.DeepEquals(r3.BranchConditions, JsonNode.Parse("""["unusual", 123]""")),
            "A non-object branch_conditions value was altered on save.");
    }

    private static async Task CheckBridgeArgumentsAndValidRepliesAsync(string root)
    {
        var project = Path.Combine(root, "camp space", "campaign.json");
        var output = Path.Combine(root, "camp space", "output");
        var archive = Path.Combine(output, "iron_march.mw3pack");
        var runtime = Path.Combine(root, "rt space", "mw3.exe");
        var stock = Path.Combine(root, "stock space");
        var library = Path.Combine(root, "lib space", "mods");
        using var cancellation = new CancellationTokenSource();
        var seen = new List<string>();

        var bridge = new CampaignBridge("bridge path.py", (arguments, timeout, token) =>
        {
            Require(token == cancellation.Token, "Campaign bridge lost cancellation token.");
            var command = arguments[3];
            seen.Add(command);
            switch (command)
            {
                case "campaign-maps":
                    Require(arguments.SequenceEqual(new[]
                    {
                        "-I", "-B", "bridge path.py", "campaign-maps",
                        "--runtime", runtime, "--install", stock, "--pack-library", library
                    }), "Wrong campaign-maps arguments.");
                    Require(timeout == CampaignBridge.MapsTimeout, "Wrong campaign-maps timeout.");
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["card_keys_supported"] = true,
                        ["branches_supported"] = true,
                        ["packs"] = new JsonArray
                        {
                            new JsonObject
                            {
                                ["id"] = "map_a",
                                ["name"] = "Map A",
                                ["version"] = "1.0.0",
                                ["fingerprint"] = "abc",
                                ["usable"] = true,
                                ["problem"] = null,
                                ["missions"] = new JsonArray
                                {
                                    new JsonObject { ["world"] = "alpha", ["number"] = 1 }
                                }
                            },
                            new JsonObject
                            {
                                ["id"] = "map_bad",
                                ["name"] = "",
                                ["version"] = "",
                                ["fingerprint"] = "",
                                ["usable"] = false,
                                ["problem"] = "missing script",
                                ["missions"] = new JsonArray()
                            }
                        }
                    });

                case "campaign-validate":
                    Require(arguments.SequenceEqual(new[]
                    {
                        "-I", "-B", "bridge path.py", "campaign-validate",
                        "--project", project, "--runtime", runtime, "--install", stock,
                        "--pack-library", library
                    }), "Wrong campaign-validate arguments.");
                    Require(timeout == CampaignBridge.ValidateTimeout,
                        "Wrong campaign-validate timeout.");
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["problems"] = new JsonArray
                        {
                            new JsonObject
                            {
                                ["code"] = "campaign-title",
                                ["message"] = "title missing",
                                ["mission"] = null
                            },
                            new JsonObject
                            {
                                ["code"] = "map-changed",
                                ["message"] = "map updated",
                                ["mission"] = 0
                            }
                        }
                    });

                case "campaign-build":
                    Require(arguments.SequenceEqual(new[]
                    {
                        "-I", "-B", "bridge path.py", "campaign-build",
                        "--project", project, "--output", output, "--runtime", runtime,
                        "--install", stock, "--pack-library", library
                    }), "Wrong campaign-build arguments.");
                    Require(timeout == CampaignBridge.BuildTimeout, "Wrong campaign-build timeout.");
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["archive"] = archive,
                        ["entry"] = "iron_march~iron_march",
                        ["notes"] = new JsonArray("card keys written")
                    });

                case "campaign-check":
                    Require(arguments.SequenceEqual(new[]
                    {
                        "-I", "-B", "bridge path.py", "campaign-check",
                        "--pack", archive, "--runtime", runtime, "--install", stock,
                        "--pack-library", library
                    }), "Wrong campaign-check arguments.");
                    Require(timeout == CampaignBridge.CheckTimeout, "Wrong campaign-check timeout.");
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true,
                        ["pack"] = archive,
                        ["entry"] = "iron_march~iron_march",
                        ["message"] = "campaign ready"
                    });

                default:
                    throw new Exception("Unexpected command: " + command);
            }
        });

        var maps = await bridge.ListMapsAsync(runtime, stock, library, cancellation.Token);
        Require(maps.CardKeysSupported && maps.BranchesSupported && maps.Packs.Count == 2
            && maps.Packs[0].Id == "map_a" && maps.Packs[0].Usable
            && maps.Packs[0].Problem is null && maps.Packs[0].Missions.Count == 1
            && ReferenceEquals(maps.Packs[0].Missions[0].Map, maps.Packs[0])
            && maps.Packs[0].Missions[0].World == "alpha"
            && maps.Packs[0].Missions[0].Number == 1
            && !maps.Packs[1].Usable && maps.Packs[1].Problem == "missing script",
            "ListMapsAsync returned wrong parsed data.");

        var problems = await bridge.ValidateAsync(
            project, runtime, stock, library, cancellation.Token);
        Require(problems.Count == 2
            && problems[0] == new CampaignProblem("campaign-title", "title missing", null)
            && problems[1] == new CampaignProblem("map-changed", "map updated", 0),
            "ValidateAsync returned wrong problems.");

        var built = await bridge.BuildAsync(
            project, output, runtime, stock, library, cancellation.Token);
        Require(built.Archive == archive && built.EntryId == "iron_march~iron_march"
            && built.Notes.SequenceEqual(new[] { "card keys written" }),
            "BuildAsync returned wrong build result.");

        var checkedResult = await bridge.CheckAsync(
            archive, runtime, stock, library, cancellation.Token);
        Require(checkedResult == new CampaignCheckResult(
            archive, "iron_march~iron_march", "campaign ready"),
            "CheckAsync returned wrong check result.");

        Require(seen.SequenceEqual(new[]
            { "campaign-maps", "campaign-validate", "campaign-build", "campaign-check" }),
            "Bridge did not run all four commands.");
    }

    private static async Task CheckBridgeMalformedRepliesAsync(string root)
    {
        var project = Path.Combine(root, "malformed", "campaign.json");
        var output = Path.Combine(root, "malformed", "out");
        var archive = Path.Combine(output, "camp.mw3pack");
        var runtime = Path.Combine(root, "malformed", "mw3.exe");
        var stock = Path.Combine(root, "malformed", "stock");
        var library = Path.Combine(root, "malformed", "mods");

        JsonObject ValidPack() => new()
        {
            ["id"] = "map_a", ["name"] = "A", ["version"] = "1.0.0", ["fingerprint"] = "fp",
            ["usable"] = true, ["problem"] = null,
            ["missions"] = new JsonArray(new JsonObject { ["world"] = "alpha", ["number"] = 1 })
        };

        var badMaps = new[]
        {
            new JsonObject
            {
                ["ok"] = "true", ["card_keys_supported"] = true, ["packs"] = new JsonArray()
            },
            new JsonObject
            {
                ["ok"] = true, ["card_keys_supported"] = "yes", ["packs"] = new JsonArray()
            },
            new JsonObject
            {
                ["ok"] = true, ["card_keys_supported"] = true,
                ["branches_supported"] = "yes", ["packs"] = new JsonArray()
            },
            new JsonObject
            {
                ["ok"] = true, ["card_keys_supported"] = true, ["packs"] = new JsonArray()
            },
            new JsonObject
            {
                ["ok"] = true, ["card_keys_supported"] = true,
                ["branches_supported"] = 1, ["packs"] = new JsonArray()
            },
            new JsonObject
            {
                ["ok"] = true, ["card_keys_supported"] = true,
                ["branches_supported"] = false, ["packs"] = new JsonObject()
            },
            new JsonObject
            {
                ["ok"] = true, ["card_keys_supported"] = true,
                ["branches_supported"] = false, ["packs"] = new JsonArray(1)
            },
            MutatePack(ValidPack(), p => p["id"] = ""),
            MutatePack(ValidPack(), p => p["id"] = 42),
            MutatePack(ValidPack(), p => p["name"] = null),
            MutatePack(ValidPack(), p => p["version"] = 1),
            MutatePack(ValidPack(), p => p["fingerprint"] = false),
            MutatePack(ValidPack(), p => p["usable"] = "true"),
            MutatePack(ValidPack(), p => p.Remove("problem")),
            MutatePack(ValidPack(), p => p["problem"] = 5),
            MutatePack(ValidPack(), p => p["missions"] = new JsonObject()),
            MutatePack(ValidPack(), p => p["missions"] = new JsonArray("bad")),
            MutatePack(ValidPack(), p => p["missions"] = new JsonArray(
                new JsonObject { ["world"] = "", ["number"] = 1 })),
            MutatePack(ValidPack(), p => p["missions"] = new JsonArray(
                new JsonObject { ["world"] = "alpha", ["number"] = "1" })),
            MutatePack(ValidPack(), p => p["missions"] = new JsonArray(
                new JsonObject { ["world"] = "alpha", ["number"] = 0 })),
            MutatePack(ValidPack(), p => p["missions"] = new JsonArray(
                new JsonObject { ["world"] = "alpha", ["number"] = 100 }))
        };
        foreach (var reply in badMaps)
        {
            var bridge = new CampaignBridge("fake", (_, _, _) => Task.FromResult(reply));
            await ExpectAsync<InvalidDataException>(
                () => bridge.ListMapsAsync(runtime, stock, library),
                "Malformed campaign-maps reply was accepted: " + reply.ToJsonString());
        }

        var badValidate = new[]
        {
            new JsonObject { ["ok"] = true },
            new JsonObject { ["ok"] = true, ["problems"] = new JsonObject() },
            new JsonObject { ["ok"] = true, ["problems"] = new JsonArray(42) },
            new JsonObject { ["ok"] = true, ["problems"] = new JsonArray(
                new JsonObject { ["code"] = "", ["message"] = "m", ["mission"] = null }) },
            new JsonObject { ["ok"] = true, ["problems"] = new JsonArray(
                new JsonObject { ["code"] = "c", ["message"] = 1, ["mission"] = null }) },
            new JsonObject { ["ok"] = true, ["problems"] = new JsonArray(
                new JsonObject { ["code"] = "c", ["message"] = "m" }) },
            new JsonObject { ["ok"] = true, ["problems"] = new JsonArray(
                new JsonObject { ["code"] = "c", ["message"] = "m", ["mission"] = "0" }) },
            new JsonObject { ["ok"] = true, ["problems"] = new JsonArray(
                new JsonObject { ["code"] = "c", ["message"] = "m", ["mission"] = -1 }) }
        };
        foreach (var reply in badValidate)
        {
            var bridge = new CampaignBridge("fake", (_, _, _) => Task.FromResult(reply));
            await ExpectAsync<InvalidDataException>(
                () => bridge.ValidateAsync(project, runtime, stock, library),
                "Malformed campaign-validate reply was accepted: " + reply.ToJsonString());
        }

        var badEntries = new[]
        {
            "", "no_tilde", "Upper~stem", "ok~", "~stem",
            "ok~stem\n", "ok~bad space",
            new string('a', 41) + "~stem",
            "ok~" + new string('b', 33)
        };
        var badArchives = new[]
        {
            "relative.mw3pack",
            Path.Combine(output, "..", "escape.mw3pack"),
            Path.Combine(output + "-other", "escape.mw3pack"),
            Path.Combine(output, "wrong.zip"),
            output
        };
        var badBuild = new List<JsonObject>
        {
            new() { ["ok"] = true, ["entry"] = "ok~ok", ["notes"] = new JsonArray() },
            new()
            {
                ["ok"] = true, ["archive"] = archive, ["entry"] = 42, ["notes"] = new JsonArray()
            },
            new() { ["ok"] = true, ["archive"] = archive, ["entry"] = "ok~ok" },
            new()
            {
                ["ok"] = true, ["archive"] = archive, ["entry"] = "ok~ok", ["notes"] = "str"
            },
            new()
            {
                ["ok"] = true, ["archive"] = archive, ["entry"] = "ok~ok",
                ["notes"] = new JsonArray(1)
            }
        };
        foreach (var badArchive in badArchives)
            badBuild.Add(new JsonObject
            {
                ["ok"] = true, ["archive"] = badArchive,
                ["entry"] = "ok~ok", ["notes"] = new JsonArray()
            });
        foreach (var badEntry in badEntries)
            badBuild.Add(new JsonObject
            {
                ["ok"] = true, ["archive"] = archive,
                ["entry"] = badEntry, ["notes"] = new JsonArray()
            });
        foreach (var reply in badBuild)
        {
            var bridge = new CampaignBridge("fake", (_, _, _) => Task.FromResult(reply));
            await ExpectAsync<InvalidDataException>(
                () => bridge.BuildAsync(project, output, runtime, stock, library),
                "Malformed campaign-build reply was accepted: " + reply.ToJsonString());
        }

        var badCheck = new List<JsonObject>
        {
            new()
            {
                ["ok"] = true, ["pack"] = "relative.mw3pack",
                ["entry"] = "ok~ok", ["message"] = "ok"
            },
            new()
            {
                ["ok"] = true, ["pack"] = Path.Combine(output, "other.mw3pack"),
                ["entry"] = "ok~ok", ["message"] = "ok"
            },
            new() { ["ok"] = true, ["pack"] = archive, ["entry"] = "ok~ok" },
            new() { ["ok"] = true, ["pack"] = archive, ["entry"] = "ok~ok", ["message"] = 7 }
        };
        foreach (var badEntry in badEntries)
            badCheck.Add(new JsonObject
            {
                ["ok"] = true, ["pack"] = archive, ["entry"] = badEntry, ["message"] = "ok"
            });
        foreach (var reply in badCheck)
        {
            var bridge = new CampaignBridge("fake", (_, _, _) => Task.FromResult(reply));
            await ExpectAsync<InvalidDataException>(
                () => bridge.CheckAsync(archive, runtime, stock, library),
                "Malformed campaign-check reply was accepted: " + reply.ToJsonString());
        }

        JsonObject MutatePack(JsonObject pack, Action<JsonObject> mutate)
        {
            mutate(pack);
            return new JsonObject
            {
                ["ok"] = true,
                ["card_keys_supported"] = false,
                ["branches_supported"] = false,
                ["packs"] = new JsonArray(pack)
            };
        }
    }

    private static async Task CheckBridgeErrorsDeadlinesAndCancellationAsync(string root)
    {
        var project = Path.Combine(root, "err", "campaign.json");
        var output = Path.Combine(root, "err", "out");
        var archive = Path.Combine(output, "camp.mw3pack");
        var runtime = Path.Combine(root, "err", "mw3.exe");
        var stock = Path.Combine(root, "err", "stock");
        var library = Path.Combine(root, "err", "mods");

        var commands = new (string Name, Func<CampaignBridge, CancellationToken, Task> Call)[]
        {
            ("campaign-maps", (b, t) => b.ListMapsAsync(runtime, stock, library, t)),
            ("campaign-validate", (b, t) => b.ValidateAsync(project, runtime, stock, library, t)),
            ("campaign-build", (b, t) => b.BuildAsync(project, output, runtime, stock, library, t)),
            ("campaign-check", (b, t) => b.CheckAsync(archive, runtime, stock, library, t))
        };

        foreach (var (name, call) in commands)
        {
            foreach (var viaTransport in new[] { false, true })
            {
                var rejected = new JsonObject
                {
                    ["ok"] = false, ["context"] = name, ["message"] = "refused by bridge"
                };
                var bridge = new CampaignBridge("fake", (_, _, _) => viaTransport
                    ? Task.FromException<JsonObject>(new ContentToolException(rejected, "stderr"))
                    : Task.FromResult(rejected));
                try
                {
                    await call(bridge, CancellationToken.None);
                    throw new Exception($"Expected BridgeException for {name}.");
                }
                catch (BridgeException error)
                {
                    Require(error.Context == name && error.Detail == "refused by bridge",
                        $"BridgeException lost details for {name}.");
                }
            }

            var timedOut = new CampaignBridge("fake", (_, _, _) =>
                Task.FromException<JsonObject>(new OperationCanceledException()));
            try
            {
                await call(timedOut, CancellationToken.None);
                throw new Exception($"Expected TimeoutException for {name}.");
            }
            catch (TimeoutException error)
            {
                Require(error.Message.Contains(name, StringComparison.Ordinal),
                    $"TimeoutException lost command name for {name}.");
            }

            using var cts = new CancellationTokenSource();
            cts.Cancel();
            var neverCalled = new CampaignBridge("fake", (_, _, _) =>
                throw new Exception("Cancelled command still ran."));
            await ExpectAsync<OperationCanceledException>(
                () => call(neverCalled, cts.Token),
                $"Pre-cancelled {name} did not throw OperationCanceledException.");
        }
    }

    private static async Task CheckCampaignExportLifecycleAsync(string root)
    {
        var projectFolder = Path.Combine(root, "export-project");
        var project = CampaignProject.Create(projectFolder, "iron_march", "Iron March");
        var campaignPath = Path.Combine(projectFolder, "campaign.json");
        var studioPath = Path.Combine(projectFolder, "studio.json");
        var stock = Folder(root, "export-stock");
        var data = Folder(root, "export-data");
        var customLibrary = Folder(root, "export-library");
        var runtime = Path.Combine(root, "export-runtime", "mw3.exe");
        var layout = new ModStudioLayout(
            Folder(root, "export-app"), "tools", "python.exe", IsInstalled: false);
        var settings = new LauncherSettings { GamePath = stock, PackFolder = customLibrary };
        var expectedModsRoot = PackLibrary.ModsRoot(customLibrary, GameCatalog.Mw3);

        var fixedUtc = new DateTimeOffset(2026, 12, 31, 14, 15, 16, TimeSpan.Zero);
        var phases = new List<string>();
        var calls = new List<string>();
        string? tamperMode = null;
        string? lastArchive = null;
        using var cts = new CancellationTokenSource();

        var bridge = new CampaignBridge("bridge.py", (arguments, _, token) =>
        {
            var command = arguments[3];
            calls.Add(command);
            Require(ArgValue(arguments, "--pack-library") == expectedModsRoot,
                "CampaignExports did not forward resolved MW3 mods root.");
            if (tamperMode == "cancel-build")
            {
                cts.Cancel();
                return Task.FromCanceled<JsonObject>(token);
            }
            if (command == "campaign-build")
            {
                var outDir = ArgValue(arguments, "--output")!;
                lastArchive = Path.Combine(outDir, "iron_march.mw3pack");
                File.WriteAllText(lastArchive, "campaign pack bytes");
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = true,
                    ["archive"] = lastArchive,
                    ["entry"] = "iron_march~iron_march",
                    ["notes"] = new JsonArray("card keys omitted")
                });
            }
            if (tamperMode == "tamper-bytes")
                File.AppendAllText(lastArchive!, "mutated");
            var checkEntry = tamperMode == "tamper-entry"
                ? "other~entry"
                : "iron_march~iron_march";
            return Task.FromResult(new JsonObject
            {
                ["ok"] = true,
                ["pack"] = lastArchive,
                ["entry"] = checkEntry,
                ["message"] = "ok"
            });
        });

        var exports = new CampaignExports(
            project, bridge, layout, data,
            resolveInputs: () => new LauncherInputs(settings, stock, runtime),
            utcNow: () => fixedUtc);

        var campaignBefore = File.ReadAllBytes(campaignPath);
        var studioBefore = File.ReadAllBytes(studioPath);

        var first = await exports.ExportAsync(CancellationToken.None, phases.Add);
        var expectedDir1 = Path.Combine(projectFolder, "build", "campaign-20261231-141516");
        Require(exports.CheckedExport == first
            && first.Run.Directory == expectedDir1
            && first.Run.Archive == Path.Combine(expectedDir1, "iron_march.mw3pack")
            && first.Run.Sha256 == PackExports.HashArchive(first.Run.Archive)
            && first.EntryId == "iron_march~iron_march"
            && first.Notes.SequenceEqual(new[] { "card keys omitted" })
            && phases.SequenceEqual(new[] { "Building", "Checking" })
            && calls.SequenceEqual(new[] { "campaign-build", "campaign-check" }),
            "First campaign export did not produce expected folder, hash or metadata.");
        Require(File.ReadAllBytes(campaignPath).SequenceEqual(campaignBefore)
            && File.ReadAllBytes(studioPath).SequenceEqual(studioBefore),
            "CampaignExports modified project files.");

        // Same-second export must take a numeric suffix instead of reusing the folder.
        var second = await exports.ExportAsync();
        var expectedDir2 = Path.Combine(projectFolder, "build", "campaign-20261231-141516-2");
        Require(second.Run.Directory == expectedDir2 && Directory.Exists(expectedDir1),
            "Second same-second export did not allocate a numeric suffix.");

        // Dirty project must be refused without saving or creating a folder.
        calls.Clear();
        project.Title = "Unsaved Edit";
        await ExpectAsync<InvalidOperationException>(
            () => exports.ExportAsync(),
            "Dirty campaign project was not refused.");
        Require(exports.CheckedExport is null && calls.Count == 0
            && File.ReadAllBytes(campaignPath).SequenceEqual(campaignBefore),
            "Dirty refusal saved files, called bridge or kept CheckedExport.");
        project.Title = "Iron March";

        // Unavailable library must fail with InstallAndTest's exact message before writing.
        settings.PackFolder = Path.Combine(root, "missing-pack-library");
        try
        {
            await exports.ExportAsync();
            throw new Exception("Unavailable library was accepted.");
        }
        catch (IOException error)
        {
            Require(error.Message == InstallAndTest.UnavailableLibraryMessage,
                "Unavailable library message did not match InstallAndTest.");
        }
        settings.PackFolder = customLibrary;

        // Changed archive bytes during check must be refused and clear CheckedExport.
        tamperMode = "tamper-bytes";
        await ExpectAsync<InvalidDataException>(
            () => exports.ExportAsync(),
            "Tampered archive bytes were not refused.");
        Require(exports.CheckedExport is null, "Tampered export kept CheckedExport.");

        tamperMode = "tamper-entry";
        await ExpectAsync<InvalidDataException>(
            () => exports.ExportAsync(),
            "Changed entry ID during check was not refused.");
        Require(exports.CheckedExport is null, "Entry mismatch kept CheckedExport.");

        // Pre-cancelled and in-flight cancellation.
        tamperMode = null;
        using var preCancelled = new CancellationTokenSource();
        preCancelled.Cancel();
        calls.Clear();
        await ExpectAsync<OperationCanceledException>(
            () => exports.ExportAsync(preCancelled.Token),
            "Pre-cancelled export did not throw OperationCanceledException.");
        Require(calls.Count == 0 && exports.CheckedExport is null,
            "Pre-cancelled export called bridge or kept CheckedExport.");

        tamperMode = "cancel-build";
        await ExpectAsync<OperationCanceledException>(
            () => exports.ExportAsync(cts.Token),
            "Cancelled build did not throw OperationCanceledException.");
        Require(exports.CheckedExport is null, "Cancelled build kept CheckedExport.");
    }

    private static async Task CheckInstallAndTestCampaignAndDefaultAsync(string root)
    {
        var stock = Folder(root, "install-stock");
        var data = Folder(root, "install-data");
        var library = Folder(root, "install-library");
        var runtime = Path.Combine(root, "install-runtime", "mw3.exe");
        var layout = new ModStudioLayout(
            Folder(root, "install-app"), "tools", "python.exe", IsInstalled: false);
        var settings = new LauncherSettings { GamePath = stock, PackFolder = library };
        var expectedModsRoot = PackLibrary.ModsRoot(library, GameCatalog.Mw3);

        var exportDir = Folder(root, "install-export");
        var archive = Path.Combine(exportDir, "iron_march.mw3pack");
        File.WriteAllText(archive, "checked campaign pack bytes");
        var exportRun = new ExportRun(exportDir, archive, PackExports.HashArchive(archive));
        var installedPack = new PackManifest
        {
            Id = "iron_march",
            DirectoryPath = Path.Combine(expectedModsRoot, "iron_march")
        };

        // 1. Campaign check runs before installer creation and launches --entry / --entry-play.
        var events = new List<string>();
        var campaignBridge = new CampaignBridge("bridge.py", (arguments, _, _) =>
        {
            events.Add(arguments[3]);
            Require(arguments[3] == "campaign-check"
                && ArgValue(arguments, "--pack") == archive
                && ArgValue(arguments, "--pack-library") == expectedModsRoot,
                "Campaign install check sent wrong arguments.");
            return Task.FromResult(new JsonObject
            {
                ["ok"] = true,
                ["pack"] = archive,
                ["entry"] = "iron_march~iron_march",
                ["message"] = "ok"
            });
        });
        var unusedMechBridge = new BridgeClient("bridge.py", (_, _, _) =>
            throw new Exception("Default mech check-pack should not run for campaign install."));
        var campaignProcess = new StudioProcess();
        var campaignService = new InstallAndTest(
            layout, data, unusedMechBridge,
            loadInputs: () => new LauncherInputs(settings, stock, runtime),
            runningGames: () => Array.Empty<int>(),
            createInstaller: (_, _) =>
            {
                events.Add("factory");
                return new StudioInstaller
                {
                    RefreshAction = _ => events.Add("refresh"),
                    InstallAction = (_, _) =>
                    {
                        events.Add("install");
                        return Task.FromResult(installedPack);
                    }
                };
            },
            launch: (_, _, _, arguments) =>
            {
                events.Add("launch");
                var expectedArgs = new[] { "--entry", "iron_march~iron_march", "--entry-play" };
                Require(arguments.SequenceEqual(expectedArgs),
                    "Campaign install did not pass --entry and --entry-play launch arguments.");
                return new StudioLaunch(campaignProcess, Task.FromResult(0));
            },
            checkPack: (run, inputs, modsRoot, token) =>
            {
                Require(modsRoot == expectedModsRoot,
                    "InstallAndTest did not pass MW3 mods root to checkPack.");
                return campaignBridge.CheckAsync(
                    run.Archive, inputs.RuntimeExecutable, inputs.StockRoot, modsRoot, token);
            },
            launchArguments: new[] { "--entry", "iron_march~iron_march", "--entry-play" });

        var campaignResult = await campaignService.InstallAsync(exportRun);
        await campaignResult.SessionObservation!;
        Require(campaignResult.Launched && campaignProcess.DisposeCount == 1
            && events.SequenceEqual(
                new[] { "campaign-check", "factory", "refresh", "install", "launch" }),
            "Campaign install did not run campaign-check before installer creation and launch.");

        // 2. Failing campaign check stops before installer creation.
        var failingCheckBridge = new CampaignBridge("bridge.py", (_, _, _) =>
            Task.FromResult(new JsonObject
            {
                ["ok"] = false, ["context"] = "campaign-check", ["message"] = "missing map"
            }));
        var refusedService = new InstallAndTest(
            layout, data, unusedMechBridge,
            loadInputs: () => new LauncherInputs(settings, stock, runtime),
            runningGames: () => Array.Empty<int>(),
            createInstaller: (_, _) =>
                throw new Exception("Installer created despite failed campaign check."),
            checkPack: (run, inputs, modsRoot, token) =>
                failingCheckBridge.CheckAsync(
                    run.Archive, inputs.RuntimeExecutable, inputs.StockRoot, modsRoot, token),
            launchArguments: new[] { "--entry", "iron_march~iron_march", "--entry-play" });
        await ExpectAsync<BridgeException>(
            () => refusedService.InstallAsync(exportRun),
            "Failed campaign check did not refuse installation.");

        // 3. Default constructor behaviour still calls check-pack and passes ["--open-ia"].
        var defaultEvents = new List<string>();
        var defaultBridge = new BridgeClient("bridge.py", (arguments, _, _) =>
        {
            defaultEvents.Add(arguments[3]);
            return Task.FromResult(new JsonObject
            {
                ["ok"] = true, ["pack"] = archive, ["message"] = "ok"
            });
        });
        var defaultProcess = new StudioProcess();
        var defaultService = new InstallAndTest(
            layout, data, defaultBridge,
            loadInputs: () => new LauncherInputs(settings, stock, runtime),
            runningGames: () => Array.Empty<int>(),
            createInstaller: (_, _) => new StudioInstaller
            {
                InstallAction = (_, _) => Task.FromResult(installedPack)
            },
            launch: (_, _, _, arguments) =>
            {
                defaultEvents.Add("launch");
                Require(arguments.SequenceEqual(new[] { "--open-ia" }),
                    "Default InstallAndTest did not pass --open-ia.");
                return new StudioLaunch(defaultProcess, Task.FromResult(0));
            });

        var defaultResult = await defaultService.InstallAsync(exportRun);
        await defaultResult.SessionObservation!;
        Require(defaultResult.Launched && defaultProcess.DisposeCount == 1
            && defaultEvents.SequenceEqual(new[] { "check-pack", "launch" }),
            "Default InstallAndTest changed check-pack or launch behaviour.");
    }

    private static CampaignMap MakeMap(
        string id, string name, string version, string fingerprint,
        params (string World, int Number)[] entries)
    {
        var missions = new List<CampaignMapMission>(entries.Length);
        var map = new CampaignMap(
            id, name, version, fingerprint, Usable: true, Problem: null, missions.AsReadOnly());
        foreach (var (world, number) in entries)
            missions.Add(new CampaignMapMission(map, world, number));
        return map;
    }

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static string? ArgValue(IReadOnlyList<string> arguments, string flag)
    {
        for (int index = 0; index < arguments.Count - 1; index++)
        {
            if (arguments[index] == flag)
                return arguments[index + 1];
        }
        return null;
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new Exception(message);
    }

    private static void Expect<T>(Action action, string message) where T : Exception
    {
        try { action(); }
        catch (T) { return; }
        throw new Exception(message);
    }

    private static async Task ExpectAsync<T>(Func<Task> action, string message) where T : Exception
    {
        try { await action(); }
        catch (T) { return; }
        throw new Exception(message);
    }
}
