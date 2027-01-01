using System.IO;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;

internal static class MapProjectChecks
{
    private const string SampleProjectJson = """
        {
          "format": "MW3_MAP_PACK_V1",
          "pack_id": "test_map",
          "pack_title": "Test Map",
          "author": "Tester",
          "version": "1.0.0",
          "description": "A test map",
          "base_operation": "c1",
          "future_root": { "keep": 1 },
          "terrain": {
            "biome": "coastal",
            "width": 3000.0,
            "future_terrain": [1, 2],
            "height_modifications": {}
          },
          "lighting": { "preset": "noon" },
          "objectives": { "primary": [], "briefing_text": "" },
          "drop_config": {},
          "assets": [
            {
              "asset_id": "bunker_1",
              "asset_type": "bunker",
              "name": "North Bunker",
              "x": 10,
              "y": 0,
              "z": 20,
              "faction": "enemy",
              "future_asset": true
            },
            {
              "asset_id": "spawn_1", "asset_type": "spawn", "faction": "player",
              "x": 0, "y": 1, "z": 0
            }
          ]
        }
        """;

    public static void Run(string root)
    {
        CheckOpenSaveByteIdenticalAndStudioCreation(root);
        CheckFieldEditKeepsUnknownFields(root);
        CheckExternalEditStopsSave(root);
        CheckValidationRefusals(root);
        CheckDuplicateIdRenames(root);
        CheckDefaults(root);
        CheckEditsUndoRedo(root);
        CheckDragMergingAndStepLimit(root);
        CheckUndoToSavedIsClean(root);
        CheckFailingStepLeavesDocumentUnchanged(root);
        CheckSeededRandomSequence(root);
        CheckCreateAndNewDocument(root);
        CheckRulesAndSuggestId(root);
        CheckImport(root);
        CheckBaseAliases(root);
        CheckRenamesKeepLaterIds(root);
        CheckNullsAndJoinedEdits(root);
        CheckFailedCreateKeepsForeignFiles(root);
        CheckSharedValues(root);
    }

    private static void CheckRenamesKeepLaterIds(string root)
    {
        var folder = Folder(root, "later-ids");
        WriteMapProject(folder, """
            {"format":"MW3_MAP_PACK_V1","assets":[
              {"asset_id":"","asset_type":"bunker"},
              {"asset_id":"bunker_1","asset_type":"bunker"},
              {"asset_id":"bunker_1","asset_type":"bunker"}]}
            """);
        var ids = MapProject.Open(folder).Objects.Select(obj => obj.AssetId).ToList();
        Require(ids.SequenceEqual(["bunker_2", "bunker_1", "bunker_3"]),
            "A new id took the id of a later object: " + string.Join(",", ids));
    }

    private static void CheckNullsAndJoinedEdits(string root)
    {
        var folder = Folder(root, "nulls");
        WriteMapProject(folder, """
            {"format":"MW3_MAP_PACK_V1","pack_title":"A","drop_config":null,"assets":[]}
            """);
        var project = MapProject.Open(folder);
        project.SetDocumentField(["drop_config"], "player", "madcat", "Choose a mech");
        project.History.Undo();
        Require(project.Document.ContainsKey("drop_config")
            && project.Document["drop_config"] is null, "Undo didn't bring back a null.");

        // Numbers made in code have their own types, and all of them are numbers.
        var placed = project.Add(new JsonObject
        {
            ["asset_id"] = "crate_1", ["asset_type"] = "crate", ["x"] = 3, ["y"] = 1.5f,
            ["z"] = 2.25m, ["health"] = 80L
        });
        Require(placed is { X: 3, Y: 1.5, Z: 2.25, Health: 80 },
            "A whole number made in code isn't read as a number.");
        project.History.Undo();

        // Typing and deleting the same letter leaves nothing to undo.
        project.Title = "AB";
        project.Title = "A";
        Require(!project.History.CanUndo, "An edit that was taken back is still a step.");

        // A save ends the step, so undo returns to what was saved.
        project.Title = "AB";
        project.Save();
        project.Title = "ABC";
        project.History.Undo();
        Require(project.Title == "AB" && !project.IsDirty, "Undo went past the saved state.");

        // A view that can't be stored stops the save before project.json changes.
        var before = File.ReadAllBytes(Path.Combine(folder, "project.json"));
        project.Title = "Z";
        project.SetStudioView(new JsonObject { ["zoom"] = double.NaN });
        bool wasRefused = false;
        try { project.Save(); }
        catch (Exception error) when (error is not OutOfMemoryException) { wasRefused = true; }
        Require(wasRefused && project.IsDirty
            && before.SequenceEqual(File.ReadAllBytes(Path.Combine(folder, "project.json"))),
            "Half of the project was saved.");

        var loose = Path.Combine(root, "loose-notes.json");
        File.WriteAllText(loose, """
            {"pack_id":"notes_map","pack_title":"Notes","base_operation":"desert",
             "terrain":{"biome":"desert"},"assets":[{"asset_id":"a"},{"asset_id":"a"}]}
            """);
        var imported = MapImport.Read(loose);
        Require(imported.Document["terrain"]!["biome"]!.GetValue<string>() == "c2",
            "The old biome name stayed.");
        var created = MapProject.Create(Path.Combine(root, "notes-map"), imported.Document);
        Require(created.OpeningNotes.Count == 1 && !created.IsDirty,
            "The import didn't say that it renamed an object.");
        File.WriteAllText(loose, """{"pack_id":"bad","assets":[{"asset_id":"a","x":"bad"}]}""");
        RequireThrows<InvalidDataException>(() => MapImport.Read(loose),
            "A damaged map was only refused after choosing a folder.");
    }

    private static void CheckFailedCreateKeepsForeignFiles(string root)
    {
        var folder = Path.Combine(root, "create-race");
        var projectPath = Path.Combine(folder, "project.json");
        var hooks = new ProjectFileAccess.FileAccessHooks
        {
            // Another program writes both files between this program's two writes.
            AfterTempWriteBeforePublish = (_, _) =>
            {
                if (!File.Exists(projectPath)) return;
                File.WriteAllText(projectPath, "theirs");
                File.WriteAllText(Path.Combine(folder, "studio.json"), "theirs");
            }
        };
        bool wasRefused = false;
        try
        {
            MapProject.CreateInternal(
                folder, MapProject.NewDocument("race", "Race", "c1"), installRoot: null, hooks);
        }
        catch (IOException) { wasRefused = true; }
        Require(wasRefused && File.ReadAllText(projectPath) == "theirs",
            "A failed new project deleted another program's file.");
    }

    private static void CheckSharedValues(string root)
    {
        var folder = Folder(root, "shared-values");
        WriteMapProject(folder, """
            {"format":"MW3_MAP_PACK_V1","terrain":{"biome":"c1"},"assets":[
              {"asset_id":"a","asset_type":"bunker"},{"asset_id":"b","asset_type":"bunker"}]}
            """);
        var project = MapProject.Open(folder);
        var original = project.Document.ToJsonString();
        project.SetField(project.Objects, MapFields.Faction, "enemy", "Change side");
        Require(project.Objects.All(obj => obj.Faction == "enemy"),
            "One value could not be set on two objects.");
        // A value taken from the document must be copied, not moved out of it.
        project.SetField([project.Objects[1]], MapFields.Name,
            project.Objects[0].Node[MapFields.AssetId], "Rename");
        Require(project.Objects[0].AssetId == "a" && project.Objects[1].Name == "a",
            "Reusing a value removed it from its first place.");
        RequireThrows<ArgumentException>(
            () => project.SetField(project.Objects, MapFields.AssetId, "c", "Change ID"),
            "Two objects got the same id.");
        project.History.Undo();
        project.History.Undo();
        Require(project.Document.ToJsonString() == original,
            "Undo didn't restore the document after one value was used twice.");
    }

    private static void CheckOpenSaveByteIdenticalAndStudioCreation(string root)
    {
        var folder = Folder(root, "browser-open");
        WriteMapProject(folder, SampleProjectJson);
        var projectPath = Path.Combine(folder, "project.json");
        var projectBytes = File.ReadAllBytes(projectPath);

        var opened = StudioProject.Open(folder);
        var map = opened as MapProject
            ?? throw new Exception("StudioProject.Open did not return a MapProject.");
        Require(map.Kind == ProjectKind.Map && !map.IsDirty, "An opened map isn't clean.");
        Require(!File.Exists(Path.Combine(folder, "studio.json")),
            "Opening a browser map project created studio.json.");
        Require(map.OpeningNotes.Count == 0, "A clean project got opening notes.");

        map.Save();
        Require(File.ReadAllBytes(projectPath).SequenceEqual(projectBytes),
            "Saving an unedited browser project rewrote project.json.");
        var studioPath = Path.Combine(folder, "studio.json");
        Require(File.Exists(studioPath), "The first Save did not create studio.json.");
        var studio = JsonNode.Parse(File.ReadAllText(studioPath))!.AsObject();
        Require(studio["type"]?.GetValue<string>() == "map",
            "Created studio.json lacks type \"map\".");

        // With studio.json present, an unedited save leaves both files byte-identical.
        var studioBytes = File.ReadAllBytes(studioPath);
        var reopened = MapProject.Open(folder);
        Require(reopened.Studio is not null && !reopened.IsDirty,
            "Reopened map project has wrong Studio or dirty state.");
        reopened.Save();
        Require(File.ReadAllBytes(projectPath).SequenceEqual(projectBytes)
            && File.ReadAllBytes(studioPath).SequenceEqual(studioBytes),
            "Saving an unedited project rewrote a file.");

        // A view change alone neither dirties the project nor is lost by the next save.
        reopened.SetStudioView(new JsonObject { ["zoom"] = 2.5 });
        Require(!reopened.IsDirty, "SetStudioView made the project dirty.");
        reopened.Save();
        Require(!reopened.IsDirty, "Save after a view change stayed dirty.");
        var savedStudio = JsonNode.Parse(File.ReadAllText(studioPath))!.AsObject();
        Require(savedStudio["map_view"]?["zoom"]?.GetValue<double>() == 2.5,
            "The view was not written under map_view.");
        Require(savedStudio["type"]?.GetValue<string>() == "map",
            "Saving the view lost the studio.json type.");
        Require(File.ReadAllBytes(projectPath).SequenceEqual(projectBytes),
            "A view-only save rewrote project.json.");
    }

    private static void CheckFieldEditKeepsUnknownFields(string root)
    {
        var folder = Folder(root, "field-edit");
        WriteMapProject(folder, SampleProjectJson, """{"type":"map","extra_view":{"zoom":1.5}}""");
        var projectPath = Path.Combine(folder, "project.json");
        var studioPath = Path.Combine(folder, "studio.json");
        var studioBytes = File.ReadAllBytes(studioPath);
        var before = JsonNode.Parse(File.ReadAllText(projectPath))!.AsObject();

        var project = MapProject.Open(folder);
        int changedEvents = 0;
        project.Changed += () => changedEvents++;
        project.Title = "Renamed Map";
        Require(project.IsDirty, "Editing the title did not mark the project dirty.");
        Require(changedEvents == 1, "One edit raised the wrong number of Changed events.");
        project.Save();
        Require(!project.IsDirty && changedEvents == 1, "Save raised Changed or stayed dirty.");

        var after = JsonNode.Parse(File.ReadAllText(projectPath))!.AsObject();
        var expected = (JsonObject)before.DeepClone();
        expected["pack_title"] = "Renamed Map";
        Require(JsonNode.DeepEquals(expected, after),
            "The title edit changed more than pack_title.");
        Require(after["future_root"]?["keep"]?.GetValue<int>() == 1
            && after["terrain"]?["future_terrain"] is JsonArray { Count: 2 }
            && after["assets"]?[0]?["future_asset"]?.GetValue<bool>() == true,
            "Unknown fields at project, terrain or object level were lost.");
        Require(File.ReadAllBytes(studioPath).SequenceEqual(studioBytes),
            "Saving project.json rewrote the untouched studio.json.");
    }

    private static void CheckExternalEditStopsSave(string root)
    {
        var folder = Folder(root, "external-edit");
        var project = MapProject.Create(
            folder, MapProject.NewDocument("ext_map", "External", "c1"));
        var projectPath = Path.Combine(folder, "project.json");
        var studioPath = Path.Combine(folder, "studio.json");
        var projectBefore = File.ReadAllBytes(projectPath);
        var studioBefore = File.ReadAllBytes(studioPath);

        File.AppendAllText(projectPath, " ");
        project.Title = "Blocked";
        RequireThrows<IOException>(project.Save,
            "Save did not refuse an externally modified project.json.");
        Require(File.ReadAllBytes(studioPath).SequenceEqual(studioBefore) && project.IsDirty,
            "A refused save wrote studio.json or cleared IsDirty.");

        File.WriteAllBytes(projectPath, projectBefore);
        File.AppendAllText(studioPath, " ");
        project.Description = "Blocked too";
        RequireThrows<IOException>(project.Save,
            "Save did not refuse an externally modified studio.json.");
        Require(File.ReadAllBytes(projectPath).SequenceEqual(projectBefore) && project.IsDirty,
            "A refused save wrote project.json or cleared IsDirty.");
    }

    private static void CheckValidationRefusals(string root)
    {
        var cases = new (string Name, string Expect, string Json)[]
        {
            ("bad-format", "format", """{"format":"OTHER","assets":[]}"""),
            ("nonstring-format", "format", """{"format":1,"assets":[]}"""),
            ("bad-pack-id", "pack_id",
                """{"format":"MW3_MAP_PACK_V1","pack_id":7,"assets":[]}"""),
            ("null-title", "pack_title",
                """{"format":"MW3_MAP_PACK_V1","pack_title":null,"assets":[]}"""),
            ("bad-author", "author",
                """{"format":"MW3_MAP_PACK_V1","author":true,"assets":[]}"""),
            ("bad-version", "version",
                """{"format":"MW3_MAP_PACK_V1","version":1,"assets":[]}"""),
            ("bad-description", "description",
                """{"format":"MW3_MAP_PACK_V1","description":[],"assets":[]}"""),
            ("bad-base", "base_operation",
                """{"format":"MW3_MAP_PACK_V1","base_operation":5,"assets":[]}"""),
            ("bad-terrain", "terrain",
                """{"format":"MW3_MAP_PACK_V1","terrain":[],"assets":[]}"""),
            ("bad-lighting", "lighting",
                """{"format":"MW3_MAP_PACK_V1","lighting":1,"assets":[]}"""),
            ("bad-objectives", "objectives",
                """{"format":"MW3_MAP_PACK_V1","objectives":null,"assets":[]}"""),
            ("bad-drop", "drop_config",
                """{"format":"MW3_MAP_PACK_V1","drop_config":[1],"assets":[]}"""),
            ("bad-assets", "assets", """{"format":"MW3_MAP_PACK_V1","assets":{}}"""),
            ("bad-asset-item", "assets", """{"format":"MW3_MAP_PACK_V1","assets":[42]}"""),
            ("bad-asset-id", "asset_id",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_id":3}]}"""),
            ("bad-asset-type", "asset_type",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_type":false}]}"""),
            ("bad-x-string", "x",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_id":"a","x":"10"}]}"""),
            ("bad-x-huge", "x",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_id":"a","x":1e999}]}"""),
            ("bad-y-null", "y",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_id":"a","y":null}]}"""),
            ("bad-health-float", "health",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_id":"a","health":8.5}]}"""),
            ("bad-health-string", "health",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_id":"a","health":"8"}]}"""),
            ("bad-objective", "is_objective",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_id":"a","is_objective":1}]}"""),
            ("bad-hm", "height_modifications",
                """{"format":"MW3_MAP_PACK_V1","terrain":{"height_modifications":[1]},"""
                + """ "assets":[]}"""),
            ("bad-hm-value", "height_modifications",
                """{"format":"MW3_MAP_PACK_V1","terrain":{"height_modifications":{"a":"1"}},"""
                + """ "assets":[]}"""),
            ("nan", "project.json",
                """{"format":"MW3_MAP_PACK_V1","assets":[{"asset_id":"a","x":NaN}]}"""),
            ("duplicate-key", "duplicate",
                """{"format":"MW3_MAP_PACK_V1","assets":[],"assets":[]}"""),
        };
        foreach (var (name, expect, json) in cases)
        {
            var folder = Folder(root, "invalid-" + name);
            File.WriteAllText(Path.Combine(folder, "project.json"), json);
            try
            {
                MapProject.Open(folder);
                throw new Exception($"Invalid map project was accepted: {name}");
            }
            catch (InvalidDataException error)
            {
                Require(error.Message.Contains(expect, StringComparison.Ordinal),
                    $"Invalid {name} did not name '{expect}': {error.Message}");
            }
        }

        // A file over 16 MiB is refused before it is read.
        var bigFolder = Folder(root, "too-big");
        using (var stream = File.Create(Path.Combine(bigFolder, "project.json")))
            stream.SetLength(MapProject.MaxFileBytes + 1);
        var bigError = RequireThrows<InvalidDataException>(() => MapProject.Open(bigFolder),
            "An over-16-MiB project.json was not refused.");
        Require(bigError.Message.Contains("16 MiB", StringComparison.Ordinal),
            "The size refusal did not name the limit.");

        // 8 and 8.0 are both whole numbers, and a mech project is refused.
        var wholeFolder = Folder(root, "whole-numbers");
        WriteMapProject(wholeFolder, """
            {"format":"MW3_MAP_PACK_V1","assets":[
              {"asset_id":"a","health":8},
              {"asset_id":"b","ai_retreat_health":8.0,"is_objective":true}]}
            """);
        var whole = MapProject.Open(wholeFolder);
        Require(whole.Objects[0].Health == 8 && whole.Objects[1].AiRetreatHealth == 8
            && whole.Objects[1].IsObjective,
            "Whole numbers 8 and 8.0 were not both accepted.");

        var mechFolder = Folder(root, "invalid-mech");
        File.WriteAllText(Path.Combine(mechFolder, "project.json"),
            """{"version":1,"lods":[{},{}],"model":"hatamoto"}""");
        RequireThrows<InvalidDataException>(() => MapProject.Open(mechFolder),
            "MapProject.Open accepted a mech project.");
    }

    private static void CheckDuplicateIdRenames(string root)
    {
        var folder = Folder(root, "dup-ids");
        WriteMapProject(folder, """
            {"format":"MW3_MAP_PACK_V1","pack_id":"dup","assets":[
              {"asset_id":"bunker_1","asset_type":"bunker"},
              {"asset_id":"bunker_1","asset_type":"bunker"},
              {"asset_id":"","asset_type":"turret_srm"},
              {"asset_id":"spawn_1","asset_type":"spawn"}]}
            """);
        var project = MapProject.Open(folder);
        Require(project.IsDirty, "Duplicate asset ids did not make the project dirty.");
        Require(!project.History.CanUndo, "Opening renames must not be an undo step.");
        Require(project.OpeningNotes.Count == 2, "Expected one note per rename.");
        var ids = project.Objects.Select(obj => obj.AssetId).ToList();
        Require(ids.Count == 4 && ids.Distinct().Count() == 4 && !ids.Contains(string.Empty),
            "Duplicate or empty ids were not replaced: " + string.Join(",", ids));
        Require(ids[0] == "bunker_1", "The first asset id must be kept.");

        project.Save();
        var reopened = MapProject.Open(folder);
        Require(!reopened.IsDirty && reopened.OpeningNotes.Count == 0
            && reopened.Objects.Select(obj => obj.AssetId).SequenceEqual(ids),
            "Saved renames did not persist.");
    }

    private static void CheckDefaults(string root)
    {
        var folder = Folder(root, "defaults");
        WriteMapProject(folder, """{"format":"MW3_MAP_PACK_V1"}""");
        var project = MapProject.Open(folder);
        Require(project.Id == "custom_pack" && project.Title == "Custom Map"
            && project.Author == "Community Modder" && project.Version == "1.0.0"
            && project.Description == string.Empty && project.BaseOperation == "c1"
            && project.Objects.Count == 0,
            "Missing root fields did not read as the documented defaults.");

        var assetFolder = Folder(root, "asset-defaults");
        WriteMapProject(assetFolder, """
            {"format":"MW3_MAP_PACK_V1","assets":[
              {"asset_id":"a"},
              {"asset_id":"b","asset_type":"trig_evac"},
              {"asset_id":"c","asset_type":"spawn"},
              {"asset_id":"d","asset_type":"nav"}]}
            """);
        var assets = MapProject.Open(assetFolder);
        var a = assets.Objects[0];
        Require(a.AssetType == "prop" && a.Name == string.Empty && a.X == 0 && a.Y == 0 && a.Z == 0
            && a.YawDegrees == 0 && a.Faction == "neutral" && a.ModelName == string.Empty
            && a.Health == 100 && !a.IsObjective && a.ObjectiveText == string.Empty
            && a.TriggerRadius == 40 && a.TriggerAction == string.Empty
            && a.TriggerMessage == string.Empty && a.TriggerAudio == "betty_alarm"
            && a.HeightOffset == 0 && a.AiSkill == "regular" && a.AiStance == "guard"
            && a.AiRange == "medium" && a.AiRetreatHealth == 15
            && !a.IsTrigger && !a.IsSpawn && !a.IsNav,
            "A bare asset did not read as the from_dict defaults.");
        Require(assets.Objects[1].IsTrigger && !assets.Objects[1].IsSpawn,
            "A trig_ type was not recognised as a trigger.");
        Require(assets.Objects[2].IsSpawn && assets.Objects[3].IsNav,
            "spawn/nav types were not recognised.");
    }

    private static void CheckEditsUndoRedo(string root)
    {
        var folder = Folder(root, "edits");
        var project = MapProject.Create(
            folder, MapProject.NewDocument("edit_map", "Edit Map", "c2"));
        Require(project.BaseOperation == "c2", "NewDocument did not resolve the desert alias.");
        project.Save();
        var savedDoc = JsonNode.Parse(
            File.ReadAllText(Path.Combine(folder, "project.json")))!.AsObject();

        var bunker = project.Add(new JsonObject
        {
            ["asset_id"] = "bunker_1",
            ["asset_type"] = "bunker",
            ["name"] = "Bunker",
            ["x"] = 1,
            ["y"] = 2,
            ["z"] = 3
        }, label: "Add bunker");
        Require(project.Objects.Count == 1 && bunker.AssetId == "bunker_1"
            && project.History.CanUndo && project.History.UndoLabel == "Add bunker",
            "Add did not append one undoable step.");
        Require(project.IsDirty, "Add did not dirty the project.");

        var spawn = project.Add(new JsonObject
        {
            ["asset_id"] = "spawn_1",
            ["asset_type"] = "spawn",
            ["x"] = 0,
            ["z"] = 0
        }, label: "Add spawn");
        project.SetField([bunker, spawn], MapFields.Name, "Point", "Rename objects");
        Require(bunker.Name == "Point" && spawn.Name == "Point",
            "SetField did not set every object.");
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
        {
            [bunker] = (10, 20, 30)
        }, mergeKey: "drag");
        Require(bunker.X == 10 && bunker.Y == 20 && bunker.Z == 30,
            "Move did not set the position.");
        project.SetDocumentField(["lighting", "sun"], "azimuth", 45.0, "Set sun azimuth");
        Require(project.Document["lighting"]?["sun"]?["azimuth"]?.GetValue<double>() == 45.0,
            "SetDocumentField did not create the missing parents.");

        var duplicates = project.Duplicate([bunker], 5, 7);
        Require(duplicates.Count == 1 && project.Objects.Count == 3
            && duplicates[0].AssetId != "bunker_1"
            && duplicates[0].AssetId.StartsWith("bunker_", StringComparison.Ordinal),
            "Duplicate did not clone with a new unique id.");
        Require(duplicates[0].X == 15 && duplicates[0].Z == 37 && duplicates[0].Name == "Point",
            "Duplicate did not offset x/z and keep the other fields.");
        var cloneId = duplicates[0].AssetId;

        project.Remove([spawn]);
        Require(project.Objects.Count == 2, "Remove did not remove the object.");

        RequireThrows<ArgumentException>(
            () => project.SetField([bunker], MapFields.AssetId, "bunker_2", "Steal id"),
            "Changing asset_id to one in use did not throw.");
        RequireThrows<ArgumentException>(
            () => project.SetField([bunker], MapFields.AssetId, null, "Clear id"),
            "Changing asset_id to empty did not throw.");
        Require(bunker.AssetId == "bunker_1", "A refused asset_id change still applied.");

        var beforeDoc = project.Document.DeepClone();
        RequireThrows<ArgumentException>(
            () => project.SetField([bunker], MapFields.X,
                JsonValue.Create(double.PositiveInfinity), "Bad x"),
            "A non-finite number was accepted.");
        Require(JsonNode.DeepEquals(beforeDoc, project.Document),
            "A refused edit changed the document.");

        Require(project.NewObjectId("bunker") == "bunker_3",
            "NewObjectId did not skip the used ids.");

        while (project.History.CanUndo)
            project.History.Undo();
        Require(JsonNode.DeepEquals(savedDoc, project.Document),
            "Undoing all steps did not restore the saved document.");
        Require(!project.IsDirty, "Undoing back to the saved state left the project dirty.");
        Require(project.History.CanRedo, "Redo was not available after undoing.");
        while (project.History.CanRedo)
            project.History.Redo();
        Require(project.Objects.Count == 2 && project.Objects[0].AssetId == "bunker_1"
            && ReferenceEquals(project.Objects[0], bunker)
            && project.Objects[1].AssetId == cloneId,
            "Redo did not restore the edited document and the same MapObject instances.");
    }

    private static void CheckDragMergingAndStepLimit(string root)
    {
        var folder = Folder(root, "merge");
        var project = MapProject.Create(folder, MapProject.NewDocument("merge_map", "Merge", "c1"));
        var a = project.Add(new JsonObject
        {
            ["asset_id"] = "a", ["asset_type"] = "prop", ["x"] = 0, ["z"] = 0
        });
        project.Add(new JsonObject
        {
            ["asset_id"] = "b", ["asset_type"] = "prop", ["x"] = 0, ["z"] = 0
        });

        // A drag: several Move calls with the same merge key join into one undo step.
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
            { [a] = (1, 0, 1) }, "drag");
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
            { [a] = (2, 0, 2) }, "drag");
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
            { [a] = (3, 0, 3) }, "drag");
        Require(a.X == 3 && a.Z == 3, "The merged drag did not apply the last position.");
        Require(project.History.UndoLabel == "Move 1 object(s)",
            "The merged drag did not keep the first label.");
        project.History.Undo();
        Require(a.X == 0 && a.Z == 0, "One undo did not revert the whole merged drag.");
        project.History.Redo();
        Require(a.X == 3, "Redo did not reapply the merged drag.");

        // BreakMerge ends the joining.
        project.History.BreakMerge();
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
            { [a] = (4, 0, 4) }, "drag");
        project.History.BreakMerge();
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
            { [a] = (5, 0, 5) }, "drag");
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
            { [a] = (6, 0, 6) }, "drag");
        project.History.Undo();
        Require(a.X == 4, "Moves after BreakMerge wrongly joined or split.");
        project.History.Undo();
        Require(a.X == 3, "Undo after BreakMerge reverted the wrong step.");

        // Undo also ends the joining: a later move with the same key is a new step.
        project.History.Redo();
        project.History.Undo();
        project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
            { [a] = (7, 0, 7) }, "drag");
        project.History.Undo();
        Require(a.X == 3, "A move after Undo merged into the undone step.");

        // At most 200 steps are kept; the oldest are dropped.
        var limitFolder = Folder(root, "limit");
        var limitProject = MapProject.Create(
            limitFolder, MapProject.NewDocument("limit_map", "Limit", "c1"));
        for (int i = 0; i < 205; i++)
            limitProject.EditFields("step " + i, null,
                [(limitProject.Document, "description", (JsonNode?)("d" + i))]);
        Require(limitProject.History.UndoLabel == "step 204",
            "The newest step is not the undo label.");
        int undos = 0;
        while (limitProject.History.CanUndo)
        {
            limitProject.History.Undo();
            undos++;
        }
        Require(undos == 200, "The history kept " + undos + " steps instead of 200.");
        Require(limitProject.Document["description"]?.GetValue<string>() == "d4",
            "Dropping the oldest steps lost the wrong ones.");
        RequireThrows<InvalidOperationException>(() => limitProject.History.Undo(),
            "Undo past the kept steps did not throw.");
    }

    private static void CheckUndoToSavedIsClean(string root)
    {
        var folder = Folder(root, "undo-saved");
        var project = MapProject.Create(folder, MapProject.NewDocument("undo_map", "Undo", "c1"));
        project.Save();
        project.Title = "Changed";
        project.Save();
        Require(!project.IsDirty, "Save did not clear IsDirty.");
        project.Description = "Changed again";
        Require(project.IsDirty, "An edit after save did not dirty the project.");
        project.History.Undo();
        Require(!project.IsDirty, "Undoing back to the saved state left the project dirty.");
        project.History.Redo();
        Require(project.IsDirty, "Redoing past the save did not dirty the project again.");
    }

    private static void CheckFailingStepLeavesDocumentUnchanged(string root)
    {
        var folder = Folder(root, "failing-step");
        var project = MapProject.Create(folder, MapProject.NewDocument("fail_map", "Fail", "c1"));
        var doc = project.Document;
        var before = doc.DeepClone();
        bool couldUndoBefore = project.History.CanUndo;

        var good = new SetField(doc, "description", doc.ContainsKey("description"),
            doc["description"], true, JsonValue.Create("applied then rolled back"));
        var terrain = (JsonObject)doc["terrain"]!;
        var bad = new SetField(doc, "version", doc.ContainsKey("version"), doc["version"],
            true, terrain);
        RequireThrows<InvalidOperationException>(
            () => project.History.Apply("broken step", new MapChange[] { good, bad }),
            "A step whose change cannot apply did not throw.");
        Require(JsonNode.DeepEquals(before, doc),
            "A failing step left the document changed.");
        Require(project.History.CanUndo == couldUndoBefore, "A failing step was recorded.");
    }

    private static void CheckSeededRandomSequence(string root)
    {
        var folder = Folder(root, "random");
        var project = MapProject.Create(folder, MapProject.NewDocument("rand_map", "Random", "c3"));
        var rng = new Random(20260131);
        for (int i = 0; i < 4; i++)
        {
            project.Add(new JsonObject
            {
                ["asset_id"] = "obj_" + i,
                ["asset_type"] = "prop",
                ["name"] = "Obj " + i,
                ["x"] = i,
                ["y"] = 0,
                ["z"] = -i,
                ["health"] = 100,
                ["custom_" + i] = i
            }, label: "seed " + i);
        }
        var original = project.Document.DeepClone();

        // 300 edits joined into one step (a long drag), then undone and redone exactly.
        for (int i = 0; i < 300; i++)
        {
            var target = project.Objects[rng.Next(project.Objects.Count)];
            switch (rng.Next(4))
            {
                case 0:
                    project.SetField([target], MapFields.Name, "n" + i, "random", "random-seq");
                    break;
                case 1:
                    project.Move(new Dictionary<MapObject, (double X, double Y, double Z)>
                    {
                        [target] = (rng.Next(-100, 100), 0, rng.Next(-100, 100))
                    }, "random-seq");
                    break;
                case 2:
                    project.SetDocumentField(["terrain"], "roughness", rng.NextDouble(),
                        "random", "random-seq");
                    break;
                default:
                    project.SetField([target], "custom_field", rng.Next(1000),
                        "random", "random-seq");
                    break;
            }
        }
        var edited = project.Document.DeepClone();
        project.History.Undo();
        Require(JsonNode.DeepEquals(original, project.Document),
            "Undoing the 300 merged edits did not restore the original document.");
        project.History.Redo();
        Require(JsonNode.DeepEquals(edited, project.Document),
            "Redoing the 300 merged edits did not restore the edited document.");

        // 150 single steps (under the 200 cap): undo all, redo all.
        for (int i = 0; i < 150; i++)
        {
            var target = project.Objects[rng.Next(project.Objects.Count)];
            project.EditFields("single " + i, null,
                [(target.Node, MapFields.Name, (JsonNode?)("s" + i))]);
        }
        var edited2 = project.Document.DeepClone();
        for (int i = 0; i < 150; i++)
            project.History.Undo();
        Require(JsonNode.DeepEquals(edited, project.Document),
            "Undoing 150 single steps did not restore the state before them.");
        for (int i = 0; i < 150; i++)
            project.History.Redo();
        Require(JsonNode.DeepEquals(edited2, project.Document),
            "Redoing 150 single steps did not restore the edited state.");
    }

    private static void CheckCreateAndNewDocument(string root)
    {
        var doc = MapProject.NewDocument("iron_ridge", "Iron Ridge", "desert");
        Require(doc["format"]?.GetValue<string>() == StudioProject.MapPackFormat
            && doc["pack_id"]?.GetValue<string>() == "iron_ridge"
            && doc["pack_title"]?.GetValue<string>() == "Iron Ridge"
            && doc["author"]?.GetValue<string>() == "Community Modder"
            && doc["version"]?.GetValue<string>() == "1.0.0"
            && doc["description"]?.GetValue<string>() == string.Empty
            && doc["base_operation"]?.GetValue<string>() == "c2"
            && doc["terrain"]?["biome"]?.GetValue<string>() == "c2"
            && doc["terrain"]?["height_modifications"] is JsonObject { Count: 0 }
            && doc["objectives"]?["primary"] is JsonArray { Count: 0 }
            && doc["objectives"]?["secondary"] is JsonArray { Count: 0 }
            && doc["objectives"]?["briefing_text"]?.GetValue<string>() == string.Empty
            && doc["drop_config"] is JsonObject { Count: 0 }
            && doc["assets"] is JsonArray { Count: 0 }
            && doc["lighting"] is null,
            "NewDocument did not build the documented document.");

        var folder = Path.Combine(root, "nested", "created-map");
        var project = MapProject.Create(folder, doc);
        Require(project.Kind == ProjectKind.Map && !project.IsDirty
            && project.Id == "iron_ridge" && project.BaseOperation == "c2"
            && project.Studio is not null
            && File.Exists(Path.Combine(folder, "project.json"))
            && File.Exists(Path.Combine(folder, "studio.json")),
            "MapProject.Create did not create a clean project.");
        Require(StudioProject.Detect(folder) == ProjectKind.Map,
            "The created folder did not detect as Map.");
        var reopened = StudioProject.Open(folder);
        Require(reopened is MapProject map2 && map2.Id == "iron_ridge" && !map2.IsDirty,
            "The created project did not reopen cleanly.");

        var occupied = Folder(root, "occupied-map");
        var keep = Path.Combine(occupied, "keep.txt");
        File.WriteAllText(keep, "stay");
        RequireThrows<IOException>(
            () => MapProject.Create(occupied, MapProject.NewDocument("x_y", "X", "c1")),
            "Create accepted a non-empty folder.");
        Require(File.ReadAllText(keep) == "stay"
            && Directory.GetFileSystemEntries(occupied).Length == 1,
            "Refused Create modified the non-empty folder.");

        var invalidTarget = Path.Combine(root, "invalid-create");
        var badDoc = new JsonObject
        {
            ["format"] = StudioProject.MapPackFormat,
            ["assets"] = new JsonArray(42)
        };
        RequireThrows<InvalidDataException>(() => MapProject.Create(invalidTarget, badDoc),
            "Create accepted an invalid document.");
        Require(!Directory.Exists(invalidTarget), "Refused Create left a folder behind.");
    }

    private static void CheckRulesAndSuggestId(string root)
    {
        Require(MapRules.CheckId("iron_ridge") is null
            && MapRules.CheckId("a") is null && MapRules.CheckId("x9-_") is null,
            "Good ids were refused.");
        foreach (var bad in new[]
        {
            "", "UPPER", "-lead", "_lead", "has space", "c1", "C4B", "t1", "con", "COM1",
            "lpt9", "aux", new string('a', 33), "dot.name", "sla/sh"
        })
        {
            Require(MapRules.CheckId(bad) is not null, $"Bad id was accepted: '{bad}'");
        }

        Require(MapRules.CheckTitle("Iron Ridge") is null, "A good title was refused.");
        Require(MapRules.CheckTitle(null) is not null, "A null title was accepted.");
        foreach (var bad in new[]
        {
            "", "   ", new string('x', 81), "a/b", "a\\b", "a:b", "line\nbreak", "tab\there"
        })
        {
            Require(MapRules.CheckTitle(bad) is not null, $"Bad title was accepted: '{bad}'");
        }

        Require(MapRules.CheckAuthor("") is null && MapRules.CheckAuthor("Pilot") is null,
            "Valid authors were refused.");
        Require(MapRules.CheckAuthor(new string('x', 81)) is not null
            && MapRules.CheckAuthor("bad\nname") is not null,
            "Bad authors were accepted.");

        Require(MapRules.CheckVersion("1.0.0") is null && MapRules.CheckVersion("0.0.0") is null
            && MapRules.CheckVersion("12345.0.99999") is null, "Good versions were refused.");
        foreach (var bad in new[]
        {
            "", "1.0", "1.0.0.0", "01.0.0", "1.0.0-beta", "100000.0.0", "1.2.3\n"
        })
        {
            Require(MapRules.CheckVersion(bad) is not null, $"Bad version was accepted: '{bad}'");
        }

        Require(MapRules.CheckDescription(null) is null
            && MapRules.CheckDescription("") is null
            && MapRules.CheckDescription(new string('x', 2000)) is null,
            "Valid descriptions were refused.");
        Require(MapRules.CheckDescription(new string('x', 2001)) is not null
            && MapRules.CheckDescription("bad\ntext") is not null,
            "Bad descriptions were accepted.");

        Require(MapRules.SuggestId("Iron Ridge!") == "iron_ridge", "SuggestId simple failed.");
        Require(MapRules.SuggestId("My  Cool   Map") == "my_cool_map",
            "SuggestId did not collapse runs of other characters.");
        Require(MapRules.SuggestId("!!!") == "new_map", "SuggestId with nothing left failed.");
        Require(MapRules.SuggestId("---") == "new_map", "SuggestId with only dashes failed.");
        Require(MapRules.SuggestId("C1") == "c1_map", "SuggestId did not avoid the stock world.");
        Require(MapRules.SuggestId("con") == "con_map", "SuggestId did not avoid the device name.");
        Require(MapRules.SuggestId(new string('a', 40)) == new string('a', 32),
            "SuggestId did not cut to 32 characters.");
        Require(MapRules.SuggestId(" déjà vu ") == "d_j_vu", "SuggestId unicode failed.");
    }

    private static void CheckImport(string root)
    {
        var dir = Folder(root, "import");

        var loose = Path.Combine(dir, "loose.json");
        File.WriteAllText(loose, """
            {"pack_id":"My Pack!","pack_title":"Loose Map","base_operation":"desert",
             "terrain":{"biome":"desert"},"assets":[{"asset_id":"a","x":1}]}
            """);
        var before = File.ReadAllBytes(loose);
        var imported = MapImport.Read(loose);
        Require(imported.Document["format"]?.GetValue<string>() == StudioProject.MapPackFormat,
            "Import did not set the format.");
        Require(imported.Document["base_operation"]?.GetValue<string>() == "c2",
            "Import did not turn the old base name into its base.");
        Require(imported.Document["pack_id"]?.GetValue<string>() == "my_pack",
            "Import did not make the id valid.");
        Require(imported.Notes.Count == 2, "Import did not note the base and id repairs.");
        Require(File.ReadAllBytes(loose).SequenceEqual(before), "Import changed the source file.");

        var pack = Path.Combine(dir, "finished.mw3pack");
        File.WriteAllBytes(pack, [0x50, 0x4B, 0x03, 0x04, 1, 2, 3]);
        var packError = RequireThrows<InvalidDataException>(() => MapImport.Read(pack),
            "A PK file was not refused as a finished pack.");
        Require(packError.Message.Contains("finished pack", StringComparison.Ordinal)
            && packError.Message.Contains("project folder", StringComparison.Ordinal),
            "The PK refusal did not explain what to open instead.");

        var mech = Path.Combine(dir, "mech.json");
        File.WriteAllText(mech, """{"version":1,"lods":[{},{}],"model":"hatamoto"}""");
        RequireThrows<InvalidDataException>(() => MapImport.Read(mech),
            "A mech project was imported.");

        var badAssets = Path.Combine(dir, "bad-assets.json");
        File.WriteAllText(badAssets, """{"pack_id":"ok","assets":{"a":1}}""");
        RequireThrows<InvalidDataException>(() => MapImport.Read(badAssets),
            "Non-array assets were imported.");
        var otherJson = Path.Combine(dir, "other.json");
        File.WriteAllText(otherJson, """{"missions":[]}""");
        RequireThrows<InvalidDataException>(() => MapImport.Read(otherJson),
            "A file that is not a map was imported.");

        var malformed = Path.Combine(dir, "malformed.json");
        File.WriteAllText(malformed, "{ not json");
        RequireThrows<InvalidDataException>(() => MapImport.Read(malformed),
            "Malformed JSON was imported.");

        RequireThrows<FileNotFoundException>(
            () => MapImport.Read(Path.Combine(dir, "missing.json")),
            "A missing file was not reported.");

        var big = Path.Combine(dir, "big.json");
        using (var stream = File.Create(big))
            stream.SetLength(MapProject.MaxFileBytes + 1);
        var bigError = RequireThrows<InvalidDataException>(() => MapImport.Read(big),
            "An over-16-MiB file was not refused.");
        Require(bigError.Message.Contains("16 MiB", StringComparison.Ordinal),
            "The size refusal did not name the limit.");

        var realDir = Folder(root, "import-real");
        File.WriteAllText(Path.Combine(realDir, "real.json"),
            """{"pack_id":"linked_ok","assets":[]}""");
        var alias = Path.Combine(root, "import-alias");
        Require(NativeJunctions.TryCreateDirectoryJunction(alias, realDir, out var reason),
            "Junction fixture unavailable: " + reason);
        try
        {
            RequireThrows<IOException>(() => MapImport.Read(Path.Combine(alias, "real.json")),
                "A linked file was read.");
        }
        finally
        {
            Directory.Delete(alias, recursive: false);
        }
    }

    private static void CheckBaseAliases(string root)
    {
        var aliases = new[]
        {
            ("coastal", "c1"), ("industrial", "c1"), ("desert", "c2"),
            ("volcanic", "c3"), ("highland", "c4"), ("training", "t1")
        };
        foreach (var (alias, expected) in aliases)
        {
            Require(MapBases.ResolveAlias(alias) == expected, $"Alias {alias} resolved wrong.");
            var folder = Folder(root, "base-" + alias);
            WriteMapProject(folder,
                $$"""{"format":"MW3_MAP_PACK_V1","base_operation":"{{alias}}","assets":[]}""");
            Require(MapProject.Open(folder).BaseOperation == expected,
                $"base_operation {alias} did not read as {expected}.");
        }

        var biomeFolder = Folder(root, "base-biome");
        WriteMapProject(biomeFolder,
            """{"format":"MW3_MAP_PACK_V1","terrain":{"biome":"volcanic"},"assets":[]}""");
        Require(MapProject.Open(biomeFolder).BaseOperation == "c3",
            "terrain.biome was not used when base_operation is missing.");

        var plainFolder = Folder(root, "base-none");
        WriteMapProject(plainFolder, """{"format":"MW3_MAP_PACK_V1","assets":[]}""");
        Require(MapProject.Open(plainFolder).BaseOperation == "c1",
            "Both keys missing did not default to c1.");

        // Saving writes the resolved base when the saved one is missing or an old alias, and
        // never replaces a name it doesn't know.
        var aliasFolder = Folder(root, "base-save-alias");
        WriteMapProject(aliasFolder,
            """{"format":"MW3_MAP_PACK_V1","base_operation":"desert","assets":[]}""");
        MapProject.Open(aliasFolder).Save();
        Require(SavedBase(aliasFolder) == "c2",
            "Saving didn't write the resolved base_operation for an old alias.");
        var missingFolder = Folder(root, "base-save-missing");
        WriteMapProject(missingFolder,
            """{"format":"MW3_MAP_PACK_V1","terrain":{"biome":"volcanic"},"assets":[]}""");
        MapProject.Open(missingFolder).Save();
        Require(SavedBase(missingFolder) == "c3",
            "Saving didn't write the resolved base_operation when it was missing.");
        var unknownFolder = Folder(root, "base-save-unknown");
        WriteMapProject(unknownFolder,
            """{"format":"MW3_MAP_PACK_V1","base_operation":"nonsense","assets":[]}""");
        MapProject.Open(unknownFolder).Save();
        Require(SavedBase(unknownFolder) == "nonsense",
            "Saving replaced a base name it doesn't know.");

        static string? SavedBase(string folder) => JsonNode.Parse(
            File.ReadAllText(Path.Combine(folder, "project.json")))!["base_operation"]
            ?.GetValue<string>();

        var setFolder = Folder(root, "base-set");
        WriteMapProject(setFolder, """{"format":"MW3_MAP_PACK_V1","assets":[]}""");
        var project = MapProject.Open(setFolder);
        project.SetBaseOperation("highland");
        Require(project.BaseOperation == "c4"
            && project.Document["base_operation"]?.GetValue<string>() == "c4"
            && project.Document["terrain"]?["biome"]?.GetValue<string>() == "c4",
            "SetBaseOperation did not write base_operation and terrain.biome.");
        Require(project.History.CanUndo, "SetBaseOperation was not undoable.");
        project.History.Undo();
        Require(project.BaseOperation == "c1" && project.Document["terrain"] is null,
            "Undo did not remove the created terrain again.");
        RequireThrows<ArgumentException>(() => project.SetBaseOperation("nonsense"),
            "An unknown base operation was accepted.");

        Require(MapBases.All.Count == 7, "MapBases.All should list seven bases.");
        foreach (var available in new[] { "c1", "c2", "c3", "c4", "c4b" })
        {
            var entry = MapBases.Find(available);
            Require(entry is { Available: true, Reason: null }
                && !string.IsNullOrEmpty(entry!.Title),
                $"Base {available} should be available with a title.");
        }
        foreach (var unavailable in new[] { "t1", "flat" })
        {
            var entry = MapBases.Find(unavailable);
            Require(entry is { Available: false }
                && !string.IsNullOrEmpty(entry!.Reason)
                && !string.IsNullOrEmpty(entry.Title),
                $"Base {unavailable} should be unavailable with a reason and a title.");
        }
    }

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static void WriteMapProject(
        string folder, string projectJson, string? studioJson = null)
    {
        File.WriteAllText(Path.Combine(folder, "project.json"), projectJson);
        if (studioJson is not null)
            File.WriteAllText(Path.Combine(folder, "studio.json"), studioJson);
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new Exception(message);
    }

    private static T RequireThrows<T>(Action action, string message) where T : Exception
    {
        try
        {
            action();
        }
        catch (T error)
        {
            return error;
        }
        throw new Exception(message);
    }
}
