using System.IO;
using System.Reflection;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;

internal static partial class ProjectKindChecks
{
    private const string ValidMechProjectJson =
        """{"version":1,"lods":[{"source":"a.glb","parts":{}},{}],"model":"hatamoto"}""";

    public static void Run(string root)
    {
        var suiteRoot = Path.Combine(root, "project-kind-checks-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(suiteRoot);

        CheckDetectionAndNoWrites(suiteRoot);
        CheckConflictsAndMalformedFixtures(suiteRoot);
        CheckOpenCreateAndDirtyLifecycle(suiteRoot);
        CheckHandleBasedPathRaceProtection(suiteRoot);
    }

    private static void CheckDetectionAndNoWrites(string root)
    {
        // Untyped fallback detection for mech, map and campaign must not write any files.
        var untypedMech = Folder(root, "detect-untyped-mech");
        var untypedMechPath = Path.Combine(untypedMech, "project.json");
        File.WriteAllText(untypedMechPath, ValidMechProjectJson);
        var beforeMech = File.ReadAllBytes(untypedMechPath);
        Require(StudioProject.Detect(untypedMech) == ProjectKind.Mech,
            "Untyped version 1 project with two LODs did not detect as Mech.");
        Require(beforeMech.SequenceEqual(File.ReadAllBytes(untypedMechPath))
            && Directory.GetFileSystemEntries(untypedMech).Length == 1,
            "Detecting an untyped mech project modified or created files.");

        // Legacy studio.json without a "type" key falls back to project.json and stays untouched.
        var legacyMech = Folder(root, "detect-legacy-mech");
        File.WriteAllText(Path.Combine(legacyMech, "project.json"), ValidMechProjectJson);
        var legacyStudioPath = Path.Combine(legacyMech, "studio.json");
        const string legacyStudio = "{\r\n  \"blender\": \"legacy.exe\",\r\n  \"layout\": {}\r\n}\r\n";
        File.WriteAllText(legacyStudioPath, legacyStudio);
        var beforeLegacyStudio = File.ReadAllBytes(legacyStudioPath);
        Require(StudioProject.Detect(legacyMech) == ProjectKind.Mech,
            "Legacy mech project with untyped studio.json did not detect as Mech.");
        var openedLegacy = MechProject.Open(legacyMech);
        Require(openedLegacy.Kind == ProjectKind.Mech && !openedLegacy.IsDirty,
            "Opening a legacy mech project reported wrong kind or dirty state.");
        Require(beforeLegacyStudio.SequenceEqual(File.ReadAllBytes(legacyStudioPath)),
            "Opening a legacy mech project altered studio.json.");

        var untypedMap = Folder(root, "detect-untyped-map");
        var untypedMapPath = Path.Combine(untypedMap, "project.json");
        File.WriteAllText(untypedMapPath, ValidMapProjectJson);
        Require(StudioProject.Detect(untypedMap) == ProjectKind.Map,
            "Untyped MW3_MAP_PACK_V1 project did not detect as Map.");
        Require(Directory.GetFileSystemEntries(untypedMap).Length == 1,
            "Detecting an untyped map project created files.");

        var untypedCampaign = Folder(root, "detect-untyped-campaign");
        File.WriteAllText(Path.Combine(untypedCampaign, "campaign.json"), """{"missions":[]}""");
        Require(StudioProject.Detect(untypedCampaign) == ProjectKind.Campaign,
            "Untyped campaign.json folder did not detect as Campaign.");
        Require(Directory.GetFileSystemEntries(untypedCampaign).Length == 1,
            "Detecting an untyped campaign project created files.");

        // Typed studio.json detection for all four kinds.
        var typedMech = Folder(root, "detect-typed-mech");
        File.WriteAllText(Path.Combine(typedMech, "studio.json"), """{"type":"mech"}""");
        File.WriteAllText(Path.Combine(typedMech, "project.json"), ValidMechProjectJson);
        Require(StudioProject.Detect(typedMech) == ProjectKind.Mech,
            "Typed mech project did not detect as Mech.");

        var typedMap = Folder(root, "detect-typed-map");
        File.WriteAllText(Path.Combine(typedMap, "studio.json"), """{"type":"map"}""");
        File.WriteAllText(Path.Combine(typedMap, "project.json"), ValidMapProjectJson);
        Require(StudioProject.Detect(typedMap) == ProjectKind.Map,
            "Typed map project did not detect as Map.");

        var typedCampaign = Folder(root, "detect-typed-campaign");
        File.WriteAllText(Path.Combine(typedCampaign, "studio.json"), """{"type":"campaign"}""");
        File.WriteAllText(Path.Combine(typedCampaign, "campaign.json"), "{}");
        Require(StudioProject.Detect(typedCampaign) == ProjectKind.Campaign,
            "Typed campaign project did not detect as Campaign.");

        var typedContent = Folder(root, "detect-typed-content");
        File.WriteAllText(Path.Combine(typedContent, "studio.json"), """{"type":"content"}""");
        Require(StudioProject.Detect(typedContent) == ProjectKind.Content,
            "Typed content project did not detect as Content.");
        Require(Directory.GetFileSystemEntries(typedContent).Length == 1,
            "Detecting a typed content project created files.");

        // Read-only files must remain readable during Detect and Open.
        var readOnlyMech = Folder(root, "detect-readonly-mech");
        var readOnlyProject = Path.Combine(readOnlyMech, "project.json");
        var readOnlyStudio = Path.Combine(readOnlyMech, "studio.json");
        File.WriteAllText(readOnlyProject, ValidMechProjectJson);
        File.WriteAllText(readOnlyStudio, """{"type":"mech"}""");
        File.SetAttributes(readOnlyProject, FileAttributes.ReadOnly);
        File.SetAttributes(readOnlyStudio, FileAttributes.ReadOnly);
        try
        {
            Require(StudioProject.Detect(readOnlyMech) == ProjectKind.Mech,
                "Read-only mech project failed detection.");
            var opened = MechProject.Open(readOnlyMech);
            Require(opened.Kind == ProjectKind.Mech && !opened.IsDirty,
                "Read-only mech project failed to open cleanly.");
        }
        finally
        {
            ClearReadOnly(readOnlyProject);
            ClearReadOnly(readOnlyStudio);
        }
    }

    private static void CheckConflictsAndMalformedFixtures(string root)
    {
        // Unknown or invalid studio.json types.
        foreach (var badStudio in new[]
        {
            """{"type":"unknown"}""",
            """{"type":"MECH"}""",
            """{"type":""}""",
            """{"type":42}""",
            """{"type":null}""",
            "{ malformed",
            "[]",
            """{"type":"content","type":"content"}"""
        })
        {
            var folder = Folder(root, "bad-studio-" + Guid.NewGuid().ToString("N"));
            File.WriteAllText(Path.Combine(folder, "studio.json"), badStudio);
            Expect<InvalidDataException>(() => StudioProject.Detect(folder),
                $"Invalid studio.json was accepted: {badStudio}");
        }

        // Incompatible typed data.
        var mechWithMap = Folder(root, "conflict-mech-map");
        File.WriteAllText(Path.Combine(mechWithMap, "studio.json"), """{"type":"mech"}""");
        File.WriteAllText(Path.Combine(mechWithMap, "project.json"), ValidMapProjectJson);
        Expect<InvalidDataException>(() => StudioProject.Detect(mechWithMap),
            "Typed mech project accepted map project.json.");

        var mechMissingProject = Folder(root, "conflict-mech-missing");
        File.WriteAllText(Path.Combine(mechMissingProject, "studio.json"), """{"type":"mech"}""");
        Expect<InvalidDataException>(() => StudioProject.Detect(mechMissingProject),
            "Typed mech project without project.json was accepted.");

        var mechWithCampaign = Folder(root, "conflict-mech-campaign");
        File.WriteAllText(Path.Combine(mechWithCampaign, "studio.json"), """{"type":"mech"}""");
        File.WriteAllText(Path.Combine(mechWithCampaign, "project.json"), ValidMechProjectJson);
        File.WriteAllText(Path.Combine(mechWithCampaign, "campaign.json"), "{}");
        Expect<InvalidDataException>(() => StudioProject.Detect(mechWithCampaign),
            "Typed mech project with campaign.json was accepted.");

        var mapWithMech = Folder(root, "conflict-map-mech");
        File.WriteAllText(Path.Combine(mapWithMech, "studio.json"), """{"type":"map"}""");
        File.WriteAllText(Path.Combine(mapWithMech, "project.json"), ValidMechProjectJson);
        Expect<InvalidDataException>(() => StudioProject.Detect(mapWithMech),
            "Typed map project accepted mech project.json.");

        var mapMissingProject = Folder(root, "conflict-map-missing");
        File.WriteAllText(Path.Combine(mapMissingProject, "studio.json"), """{"type":"map"}""");
        Expect<InvalidDataException>(() => StudioProject.Detect(mapMissingProject),
            "Typed map project without project.json was accepted.");

        var campaignMissing = Folder(root, "conflict-campaign-missing");
        File.WriteAllText(Path.Combine(campaignMissing, "studio.json"), """{"type":"campaign"}""");
        Expect<InvalidDataException>(() => StudioProject.Detect(campaignMissing),
            "Typed campaign project without campaign.json was accepted.");

        var campaignWithProject = Folder(root, "conflict-campaign-project");
        File.WriteAllText(Path.Combine(campaignWithProject, "studio.json"), """{"type":"campaign"}""");
        File.WriteAllText(Path.Combine(campaignWithProject, "campaign.json"), "{}");
        File.WriteAllText(Path.Combine(campaignWithProject, "project.json"), ValidMapProjectJson);
        Expect<InvalidDataException>(() => StudioProject.Detect(campaignWithProject),
            "Typed campaign project with project.json was accepted.");

        var contentWithProject = Folder(root, "conflict-content-project");
        File.WriteAllText(Path.Combine(contentWithProject, "studio.json"), """{"type":"content"}""");
        File.WriteAllText(Path.Combine(contentWithProject, "project.json"), ValidMechProjectJson);
        Expect<InvalidDataException>(() => StudioProject.Detect(contentWithProject),
            "Typed content project with project.json was accepted.");

        // Ambiguous untyped roots and malformed manifests.
        var ambiguousRoot = Folder(root, "ambiguous-root");
        File.WriteAllText(Path.Combine(ambiguousRoot, "project.json"), ValidMechProjectJson);
        File.WriteAllText(Path.Combine(ambiguousRoot, "campaign.json"), "{}");
        Expect<InvalidDataException>(() => StudioProject.Detect(ambiguousRoot),
            "Ambiguous untyped root with both project.json and campaign.json was accepted.");

        var dualProject = Folder(root, "ambiguous-project-json");
        File.WriteAllText(Path.Combine(dualProject, "project.json"),
            """{"format":"MW3_MAP_PACK_V1","version":1,"lods":[{},{}]}""");
        Expect<InvalidDataException>(() => StudioProject.Detect(dualProject),
            "project.json matching both map and mech was accepted.");

        foreach (var badProject in new[]
        {
            "{ not json",
            "[]",
            """{"version":2,"lods":[{},{}]}""",
            """{"version":1,"lods":[{}]}""",
            """{"version":"1","lods":[{},{}]}"""
        })
        {
            var folder = Folder(root, "bad-project-" + Guid.NewGuid().ToString("N"));
            File.WriteAllText(Path.Combine(folder, "project.json"), badProject);
            Expect<InvalidDataException>(() => StudioProject.Detect(folder),
                $"Malformed project.json was accepted: {badProject}");
        }

        var badCampaign = Folder(root, "bad-campaign");
        File.WriteAllText(Path.Combine(badCampaign, "campaign.json"), "[]");
        Expect<InvalidDataException>(() => StudioProject.Detect(badCampaign),
            "Non-object campaign.json was accepted.");

        var emptyFolder = Folder(root, "empty-folder");
        Expect<InvalidDataException>(() => StudioProject.Detect(emptyFolder),
            "Empty folder was accepted as a project.");

        var missingFolder = Path.Combine(root, "does-not-exist");
        Expect<DirectoryNotFoundException>(() => StudioProject.Detect(missingFolder),
            "Missing folder did not throw DirectoryNotFoundException.");

        // Install-root and linked-path guards must refuse before reading.
        var install = Folder(root, "install-guard");
        var insideInstall = Folder(install, "project");
        File.WriteAllText(Path.Combine(insideInstall, "studio.json"), """{"type":"content"}""");
        Expect<IOException>(() => StudioProject.Detect(insideInstall, install),
            "Detect accepted a project inside the install root.");

        var linkedTarget = Folder(root, "linked-target");
        File.WriteAllText(Path.Combine(linkedTarget, "studio.json"), """{"type":"content"}""");
        var linkedAlias = Path.Combine(root, "linked-alias");
        Require(NativeJunctions.TryCreateDirectoryJunction(linkedAlias, linkedTarget, out var reason),
            "Junction fixture unavailable: " + reason);
        try
        {
            Expect<IOException>(() => StudioProject.Detect(linkedAlias),
                "Detect accepted a linked project folder.");
        }
        finally
        {
            Directory.Delete(linkedAlias, recursive: false);
        }
    }

    private static void CheckOpenCreateAndDirtyLifecycle(string root)
    {
        var mechFolder = Folder(root, "open-mech");
        File.WriteAllText(Path.Combine(mechFolder, "project.json"), ValidMechProjectJson);
        StudioProject openedStudio = StudioProject.Open(mechFolder);
        Require(openedStudio is MechProject && openedStudio.Kind == ProjectKind.Mech
            && !openedStudio.IsDirty,
            "StudioProject.Open did not return a clean MechProject.");

        var mapFolder = Folder(root, "open-map");
        File.WriteAllText(Path.Combine(mapFolder, "project.json"), ValidMapProjectJson);
        StudioProject openedMap = StudioProject.Open(mapFolder);
        Require(openedMap is MapProject && openedMap.Kind == ProjectKind.Map && !openedMap.IsDirty,
            "StudioProject.Open did not return a clean MapProject.");
        Expect<InvalidDataException>(() => MechProject.Open(mapFolder),
            "MechProject.Open accepted a map project.");

        var campaignFolder = Folder(root, "open-campaign");
        File.WriteAllText(Path.Combine(campaignFolder, "campaign.json"),
            """{"format":"MW3_CAMPAIGN_V1","missions":[]}""");
        StudioProject openedCampaign = StudioProject.Open(campaignFolder);
        Require(openedCampaign is CampaignProject && openedCampaign.Kind == ProjectKind.Campaign
            && !openedCampaign.IsDirty,
            "StudioProject.Open did not return a clean CampaignProject.");
        Expect<InvalidDataException>(() => MechProject.Open(campaignFolder),
            "MechProject.Open accepted a campaign project.");

        var contentFolder = Folder(root, "open-content");
        File.WriteAllText(Path.Combine(contentFolder, "studio.json"), """{"type":"content"}""");
        Expect<NotSupportedException>(() => StudioProject.Open(contentFolder),
            "StudioProject.Open unexpectedly opened an unsupported content project.");
        Expect<InvalidDataException>(() => MechProject.Open(contentFolder),
            "MechProject.Open accepted a content project.");

        // MechProject.Create must record "type": "mech" in studio.json.
        var template = Folder(root, "create-template");
        File.WriteAllText(Path.Combine(template, "project.example.json"), ValidMechProjectJson);
        var createdFolder = Path.Combine(root, "created-mech");
        var templateStudio = Path.Combine(template, "studio.json");
        var invalidStudioTypes = new[] { """{"type":"map"}""", """{"type":123}""", "{" };

        foreach (var invalidType in invalidStudioTypes)
        {
            File.WriteAllText(templateStudio, invalidType);
            Expect<InvalidDataException>(() => MechProject.Create(createdFolder, template),
                $"MechProject.Create accepted a studio.json with invalid type: {invalidType}");
            Require(!Directory.Exists(createdFolder), $"Created folder should not exist for invalid type: {invalidType}");
        }

        File.Delete(templateStudio);
        Directory.CreateDirectory(createdFolder);
        File.WriteAllText(Path.Combine(template, "project.example.json"), "{}");

        Expect<InvalidDataException>(() => MechProject.Create(createdFolder, template),
            "MechProject.Create accepted a project.example.json with invalid content.");
        Require(!Directory.EnumerateFileSystemEntries(createdFolder).Any(), "Failed creation left files behind.");

        File.WriteAllText(Path.Combine(template, "project.example.json"), ValidMechProjectJson);
        File.WriteAllBytes(Path.Combine(template, "model.glb"), [0, 255]);
        var created = MechProject.Create(createdFolder, template);
        var createdStudioPath = Path.Combine(createdFolder, "studio.json");
        Require(File.Exists(createdStudioPath), "MechProject.Create did not create studio.json.");
        var studioNode = JsonNode.Parse(File.ReadAllText(createdStudioPath))!.AsObject();
        Require(studioNode["type"]?.GetValue<string>() == "mech",
            "MechProject.Create did not record type \"mech\" in studio.json.");
        Require(StudioProject.Detect(createdFolder) == ProjectKind.Mech && !created.IsDirty,
            "Created mech project did not detect cleanly or started dirty.");

        // IsDirty tracks pending UI changes and model edits; SaveStudio never clears it.
        created.IsDirty = true;
        Require(created.IsDirty, "Setting IsDirty did not stick.");
        created.Studio["layout"] = new JsonObject { ["lod"] = 1 };
        created.SaveStudio();
        Require(created.IsDirty, "SaveStudio cleared IsDirty.");

        created.IsDirty = false;
        Require(!created.IsDirty, "Expected a clean project before editing project.json.");
        created.Project["model"] = "madcat";
        Require(created.IsDirty, "Editing project.json did not mark MechProject dirty.");
        var projectPath = Path.Combine(createdFolder, "project.json");
        var savedBeforeConflict = File.ReadAllText(projectPath);
        File.WriteAllText(projectPath, savedBeforeConflict + " ");
        Expect<IOException>(created.Save, "Save did not refuse an externally modified project.json.");
        Require(created.IsDirty, "Failed Save cleared IsDirty.");

        File.WriteAllText(projectPath, savedBeforeConflict);
        created.Save();
        Require(!created.IsDirty, "Successful Save did not clear IsDirty.");
    }

    private static void CheckHandleBasedPathRaceProtection(string root)
    {
        CheckParentPinningAndConcurrentReads(root);
        CheckReadLeafAndSubdirSubstitution(root);
        CheckSaveParentSwapAndRecovery(root);
        CheckSaveExpectedAbsentAndReadOnlyRace(root);
        CheckCreatePathRaceProtection(root);
    }

    private static void CheckParentPinningAndConcurrentReads(string root)
    {
        var projectDir = Folder(root, "race-pin-read");
        var projectPath = Path.Combine(projectDir, "project.json");
        File.WriteAllText(projectPath, ValidMechProjectJson);
        var movedAside = Path.Combine(root, "race-pin-read-moved");

        // Another normal reader holding the file open must not block Detect or Open.
        using (var concurrentReader = new FileStream(
            projectPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        {
            Require(StudioProject.Detect(projectDir) == ProjectKind.Mech,
                "Detect was blocked by a normal concurrent reader.");
            var openedConcurrent = MechProject.Open(projectDir);
            Require(openedConcurrent.Kind == ProjectKind.Mech && !openedConcurrent.IsDirty,
                "MechProject.Open was blocked by a normal concurrent reader.");
        }

        // While Detect holds pinned parent directory handles, renaming the project folder must fail.
        bool renameBlocked = false;
        var hooks = CreateHooks(onDirectoryPinned: pinned =>
        {
            if (PathsEqual(pinned, projectDir))
            {
                try
                {
                    Directory.Move(projectDir, movedAside);
                }
                catch (IOException)
                {
                    renameBlocked = true;
                }
            }
        });
        var detected = InvokeDetect(projectDir, null, hooks);
        Require(detected == ProjectKind.Mech, "Detect with pinning probe did not return Mech.");
        Require(renameBlocked, "Project folder was renamed while pinned during Detect.");

        // After Detect returns, handles must be released so normal directory rename succeeds.
        Directory.Move(projectDir, movedAside);
        Require(Directory.Exists(movedAside), "Pinned directory handle leaked after Detect.");
    }

    private static void CheckReadLeafAndSubdirSubstitution(string root)
    {
        // Leaf replaced with a directory junction right before leaf open on JsonDocumentStore.Open.
        var outsideDir = Folder(root, "race-read-outside");
        var outsideSecret = Path.Combine(outsideDir, "secret.json");
        const string secretContent = """{"secret":"never-read"}""";
        File.WriteAllText(outsideSecret, secretContent);

        var docDir = Folder(root, "race-read-leaf");
        var docPath = Path.Combine(docDir, "map.json");
        File.WriteAllText(docPath, ValidMapProjectJson);
        bool substituted = false;
        var leafHooks = CreateHooks(beforeLeafOpen: leaf =>
        {
            if (!substituted && PathsEqual(leaf, docPath))
            {
                substituted = true;
                File.Delete(docPath);
                Require(NativeJunctions.TryCreateDirectoryJunction(docPath, outsideDir, out var reason),
                    "Junction fixture unavailable: " + reason);
            }
        });
        try
        {
            Expect<IOException>(() => InvokeDocStoreOpen(docPath, leafHooks),
                "JsonDocumentStore.Open accepted a leaf substituted with a junction.");
            Require(substituted, "BeforeLeafOpen callback did not run for JsonDocumentStore.Open.");
        }
        finally
        {
            if (Directory.Exists(docPath)) Directory.Delete(docPath, recursive: false);
        }

        // Subdirectory swapped to a junction before loading optional source/mech-source.json.
        var mechDir = Folder(root, "race-open-subdir");
        File.WriteAllText(Path.Combine(mechDir, "project.json"), ValidMechProjectJson);
        var realSource = Folder(mechDir, "source");
        File.WriteAllText(Path.Combine(realSource, "mech-source.json"), """{"origin":"legit"}""");
        var outsideSource = Folder(root, "race-outside-source");
        File.WriteAllText(Path.Combine(outsideSource, "mech-source.json"), secretContent);
        var movedSource = Path.Combine(root, "race-moved-source");

        bool sourceSwapped = false;
        var openHooks = CreateHooks(beforeLeafOpen: leaf =>
        {
            if (!sourceSwapped && PathsEqual(leaf, Path.Combine(mechDir, "project.json")))
            {
                sourceSwapped = true;
                Directory.Move(realSource, movedSource);
                Require(NativeJunctions.TryCreateDirectoryJunction(realSource, outsideSource, out var reason),
                    "Junction fixture unavailable: " + reason);
            }
        });
        try
        {
            Expect<IOException>(() => InvokeMechOpen(mechDir, null, openHooks),
                "MechProject.Open followed a source/ junction substituted after project.json.");
            Require(sourceSwapped, "Subdirectory swap callback did not run during MechProject.Open.");
        }
        finally
        {
            if (Directory.Exists(realSource)) Directory.Delete(realSource, recursive: false);
        }
    }

    private static void CheckSaveParentSwapAndRecovery(string root)
    {
        var docDir = Folder(root, "race-save-parent");
        var docPath = Path.Combine(docDir, "map.json");
        File.WriteAllText(docPath, ValidMapProjectJson);
        var outsideDir = Folder(root, "race-save-outside");
        var outsidePath = Path.Combine(outsideDir, "map.json");
        const string outsideSentinel = """{"outside":"untouched"}""";
        File.WriteAllText(outsidePath, outsideSentinel);

        var store = JsonDocumentStore.Open(docPath);
        store.Root["id"] = "updated_basin";
        Require(store.IsDirty, "Editing JsonDocumentStore did not mark it dirty.");

        // 1. Parent directory swapped to a junction before Save must fail without touching outside.
        var movedDir = Path.Combine(root, "race-save-parent-moved");
        Directory.Move(docDir, movedDir);
        Require(NativeJunctions.TryCreateDirectoryJunction(docDir, outsideDir, out var reason),
            "Junction fixture unavailable: " + reason);
        try
        {
            Expect<IOException>(store.Save,
                "Save followed a parent directory replaced with a junction.");
            Require(store.IsDirty, "Failed save cleared IsDirty.");
            Require(File.ReadAllText(outsidePath) == outsideSentinel,
                "Save modified outside bytes through a parent junction.");
            Require(Directory.GetFiles(outsideDir, "*.tmp").Length == 0,
                "Save created a temp file inside the junction target.");
        }
        finally
        {
            Directory.Delete(docDir, recursive: false);
            Directory.Move(movedDir, docDir);
        }

        // 2. Retry after restoring the real folder must succeed, and parent rename must be
        //    blocked while the publish window is active.
        bool parentRenameBlocked = false;
        var saveHooks = CreateHooks(afterTempWriteBeforePublish: (target, temp) =>
        {
            try
            {
                Directory.Move(docDir, movedDir);
            }
            catch (IOException)
            {
                parentRenameBlocked = true;
            }
        });
        InvokeDocStoreSave(store, saveHooks);
        Require(parentRenameBlocked, "Parent directory was renamed during Save publish window.");
        Require(!store.IsDirty, "Retry Save did not clear IsDirty.");
        Require(Directory.GetFiles(docDir, "*.tmp").Length == 0,
            "Retry Save left a temp file behind.");
        Require(File.ReadAllText(outsidePath) == outsideSentinel,
            "Outside file changed after retry Save.");
    }

    private static void CheckSaveExpectedAbsentAndReadOnlyRace(string root)
    {
        // 1. Expected-absent creation (new studio.json) must not replace a concurrently created file.
        var mechDir = Folder(root, "race-create-absent");
        File.WriteAllText(Path.Combine(mechDir, "project.json"), ValidMechProjectJson);
        var studioPath = Path.Combine(mechDir, "studio.json");
        var mech = MechProject.Open(mechDir);
        mech.Studio["layout"] = new JsonObject { ["lod"] = 1 };
        const string concurrentStudio = """{"type":"mech","concurrent":true}""";
        var absentHooks = CreateHooks(afterTempWriteBeforePublish: (target, temp) =>
        {
            File.WriteAllText(studioPath, concurrentStudio);
        });
        Expect<IOException>(() => InvokeMechSaveStudio(mech, absentHooks),
            "SaveStudio replaced a concurrently created studio.json when expected absent.");
        Require(File.ReadAllText(studioPath) == concurrentStudio,
            "Expected-absent race overwrote concurrently created studio.json.");
        Require(Directory.GetFiles(mechDir, "*.tmp").Length == 0,
            "Expected-absent race left a temp file behind.");

        // 2. Target set read-only right before publish must fail cleanly and clean up temp.
        var roDir = Folder(root, "race-save-readonly");
        var roPath = Path.Combine(roDir, "map.json");
        File.WriteAllText(roPath, ValidMapProjectJson);
        var beforeRo = File.ReadAllBytes(roPath);
        var roStore = JsonDocumentStore.Open(roPath);
        roStore.Root["id"] = "ro_race";
        var roHooks = CreateHooks(afterTempWriteBeforePublish: (target, temp) =>
        {
            File.SetAttributes(roPath, FileAttributes.ReadOnly);
        });
        try
        {
            bool threw = false;
            try { InvokeDocStoreSave(roStore, roHooks); }
            catch (Exception ex) when (ex is UnauthorizedAccessException or IOException)
            {
                threw = true;
            }
            Require(threw, "Save succeeded after target became read-only right before publish.");
            Require(roStore.IsDirty, "Read-only race cleared IsDirty.");
            Require(beforeRo.SequenceEqual(File.ReadAllBytes(roPath)),
                "Read-only race altered target bytes.");
            Require(Directory.GetFiles(roDir, "*.tmp").Length == 0,
                "Read-only race left a temp file behind.");
        }
        finally
        {
            ClearReadOnly(roPath);
        }
    }

    private static void CheckCreatePathRaceProtection(string root)
    {
        var outsideTemplate = Folder(root, "race-create-outside-template");
        File.WriteAllText(Path.Combine(outsideTemplate, "project.example.json"), ValidMechProjectJson);
        File.WriteAllText(Path.Combine(outsideTemplate, "secret.txt"), "outside-template-secret");

        // 1. Redirected template root junction must be refused without creating destination.
        var templateJunction = Path.Combine(root, "race-create-template-junction");
        var destForTemplateJunction = Path.Combine(root, "race-create-dest-from-junction");
        Require(NativeJunctions.TryCreateDirectoryJunction(templateJunction, outsideTemplate, out var reason),
            "Junction fixture unavailable: " + reason);
        try
        {
            Expect<IOException>(() => MechProject.Create(destForTemplateJunction, templateJunction),
                "MechProject.Create accepted a junction as the template folder.");
            Require(!Directory.Exists(destForTemplateJunction),
                "Destination folder was created for a redirected template root.");
        }
        finally
        {
            Directory.Delete(templateJunction, recursive: false);
        }

        // 2. Redirected nested template subdirectory junction must be refused without reading outside.
        var templateWithLinkedSub = Folder(root, "race-create-template-sub");
        File.WriteAllText(Path.Combine(templateWithLinkedSub, "project.example.json"), ValidMechProjectJson);
        var linkedSub = Path.Combine(templateWithLinkedSub, "source");
        var destForLinkedSub = Path.Combine(root, "race-create-dest-from-sub");
        Require(NativeJunctions.TryCreateDirectoryJunction(linkedSub, outsideTemplate, out reason),
            "Junction fixture unavailable: " + reason);
        try
        {
            Expect<IOException>(() => MechProject.Create(destForLinkedSub, templateWithLinkedSub),
                "MechProject.Create accepted a junction inside the template folder.");
            Require(!Directory.Exists(destForLinkedSub),
                "Destination folder was created for a template with a linked subdirectory.");
        }
        finally
        {
            Directory.Delete(linkedSub, recursive: false);
        }

        // 3. Template file swapped to a junction right before read must be refused.
        var templateSwap = Folder(root, "race-create-template-swap");
        var swapProjectExample = Path.Combine(templateSwap, "project.example.json");
        File.WriteAllText(swapProjectExample, ValidMechProjectJson);
        var destForSwap = Path.Combine(root, "race-create-dest-swap");
        bool templateLeafSwapped = false;
        var templateSwapHooks = CreateHooks(beforeLeafOpen: leaf =>
        {
            if (!templateLeafSwapped && PathsEqual(leaf, swapProjectExample))
            {
                templateLeafSwapped = true;
                File.Delete(swapProjectExample);
                Require(NativeJunctions.TryCreateDirectoryJunction(swapProjectExample, outsideTemplate, out var r),
                    "Junction fixture unavailable: " + r);
            }
        });
        try
        {
            Expect<IOException>(() => InvokeMechCreate(destForSwap, templateSwap, null, templateSwapHooks),
                "MechProject.Create followed a template file swapped to a junction.");
            Require(templateLeafSwapped, "Template leaf swap callback did not run.");
            Require(!Directory.Exists(destForSwap),
                "Destination folder was created after template leaf swap.");
        }
        finally
        {
            if (Directory.Exists(swapProjectExample)) Directory.Delete(swapProjectExample, recursive: false);
        }

        // 4. Absent destination ancestor pinned; planting a junction at missing child before creation fails
        //    without writing any outside bytes.
        var outsideDest = Folder(root, "race-create-outside-dest");
        var outsideSentinel = Path.Combine(outsideDest, "sentinel.txt");
        File.WriteAllText(outsideSentinel, "outside-dest-intact");

        var validTemplate = Folder(root, "race-create-valid-template");
        File.WriteAllText(Path.Combine(validTemplate, "project.example.json"), ValidMechProjectJson);
        File.WriteAllText(Path.Combine(validTemplate, "studio.json"), "{\r\n  \"layout\": {}\r\n}\r\n");
        File.WriteAllText(Path.Combine(validTemplate, "README.md"), "skip me");
        File.WriteAllText(Path.Combine(validTemplate, "other.example.json"), "{}");
        var tmplSource = Folder(validTemplate, "source");
        File.WriteAllText(Path.Combine(tmplSource, "mech-source.json"), """{"origin":"tmpl"}""");
        var tmplPayload = Folder(tmplSource, "payload");
        File.WriteAllText(Path.Combine(tmplPayload, "pack.json"), """{"id":"hatamoto"}""");
        var tmplAssets = Folder(validTemplate, "assets");
        byte[] binaryPayload = [0, 1, 255, 128];
        File.WriteAllBytes(Path.Combine(tmplAssets, "model.glb"), binaryPayload);

        var existingParent = Folder(root, "race-create-existing-parent");
        var absentChild = Path.Combine(existingParent, "absent-child");
        var destUnderAbsent = Path.Combine(absentChild, "new-mech");
        var movedTemplate = Path.Combine(root, "race-create-moved-template");
        var movedParent = Path.Combine(root, "race-create-moved-parent");
        bool templateRenameBlocked = false;
        bool parentRenameBlocked = false;
        bool absentChildPlanted = false;
        var absentChildHooks = CreateHooks(onDirectoryPinned: pinned =>
        {
            if (PathsEqual(pinned, validTemplate))
            {
                try { Directory.Move(validTemplate, movedTemplate); }
                catch (IOException) { templateRenameBlocked = true; }
            }
            if (PathsEqual(pinned, existingParent))
            {
                try { Directory.Move(existingParent, movedParent); }
                catch (IOException) { parentRenameBlocked = true; }
                if (!absentChildPlanted)
                {
                    absentChildPlanted = true;
                    Require(NativeJunctions.TryCreateDirectoryJunction(absentChild, outsideDest, out var r),
                        "Junction fixture unavailable: " + r);
                }
            }
        });
        try
        {
            Expect<IOException>(() => InvokeMechCreate(destUnderAbsent, validTemplate, null, absentChildHooks),
                "MechProject.Create followed a junction planted at an absent destination ancestor.");
            Require(templateRenameBlocked, "Template folder was not pinned during Create.");
            Require(parentRenameBlocked, "Existing destination ancestor was not pinned during Create.");
            Require(absentChildPlanted, "Absent-child junction hook did not run.");
            Require(File.ReadAllText(outsideSentinel) == "outside-dest-intact"
                && Directory.GetFileSystemEntries(outsideDest).Length == 1,
                "Create wrote outside bytes through an absent destination junction.");
        }
        finally
        {
            if (Directory.Exists(absentChild)) Directory.Delete(absentChild, recursive: false);
        }

        // 5. Destination nested subdirectory planted as a junction right before creation must fail
        //    without writing outside bytes.
        var destNestedRace = Path.Combine(root, "race-create-dest-nested");
        var movedDest = Path.Combine(root, "race-create-dest-nested-moved");
        var plantedSource = Path.Combine(destNestedRace, "source");
        bool destRenameBlocked = false;
        bool nestedPlanted = false;
        var nestedSubHooks = CreateHooks(onDirectoryPinned: pinned =>
        {
            if (PathsEqual(pinned, destNestedRace))
            {
                try { Directory.Move(destNestedRace, movedDest); }
                catch (IOException) { destRenameBlocked = true; }
                if (!nestedPlanted)
                {
                    nestedPlanted = true;
                    Require(NativeJunctions.TryCreateDirectoryJunction(plantedSource, outsideDest, out var r),
                        "Junction fixture unavailable: " + r);
                }
            }
        });
        try
        {
            Expect<IOException>(() => InvokeMechCreate(destNestedRace, validTemplate, null, nestedSubHooks),
                "MechProject.Create followed a junction planted at destination source/.");
            Require(destRenameBlocked, "Destination folder was not pinned during Create.");
            Require(nestedPlanted, "Nested destination junction hook did not run.");
            Require(File.ReadAllText(outsideSentinel) == "outside-dest-intact"
                && Directory.GetFileSystemEntries(outsideDest).Length == 1,
                "Create wrote outside bytes through a destination subdirectory junction.");
        }
        finally
        {
            if (Directory.Exists(plantedSource)) Directory.Delete(plantedSource, recursive: false);
        }

        // 6. Concurrent target file created before publish must not be overwritten.
        var destNoOverwrite = Path.Combine(root, "race-create-no-overwrite");
        var competingProject = Path.Combine(destNoOverwrite, "project.json");
        const string competingContent = """{"competing":true}""";
        var noOverwriteHooks = CreateHooks(afterTempWriteBeforePublish: (target, temp) =>
        {
            if (PathsEqual(target, competingProject) && !File.Exists(competingProject))
                File.WriteAllText(competingProject, competingContent);
        });
        Expect<IOException>(() => InvokeMechCreate(destNoOverwrite, validTemplate, null, noOverwriteHooks),
            "MechProject.Create overwrote a concurrently created project.json.");
        Require(File.ReadAllText(competingProject) == competingContent,
            "No-overwrite race altered concurrently created project.json.");
        Require(Directory.GetFiles(destNoOverwrite, "*.tmp").Length == 0,
            "No-overwrite race left a temporary file behind.");

        // 7. Tampering with template after validation does not affect copied bytes; nested absent
        //    destination, binary assets, skipped files and studio.json typing all work cleanly.
        var destClean = Path.Combine(root, "race-create-deep", "absent", "new-mech");
        var templateProjectPath = Path.Combine(validTemplate, "project.example.json");
        bool tamperedTemplate = false;
        var tamperHooks = CreateHooks(onDirectoryPinned: pinned =>
        {
            if (!tamperedTemplate && PathsEqual(pinned, destClean))
            {
                tamperedTemplate = true;
                File.WriteAllText(templateProjectPath, """{"tampered":true}""");
            }
        });
        var created = InvokeMechCreate(destClean, validTemplate, null, tamperHooks);
        Require(tamperedTemplate, "Post-validation template tamper callback did not run.");
        Require(created.Kind == ProjectKind.Mech && !created.IsDirty
            && created.MechSource is not null && created.Pack is not null,
            "Created nested project did not open cleanly with MechSource and Pack.");
        Require(File.ReadAllText(Path.Combine(destClean, "project.json")) == ValidMechProjectJson,
            "Create re-opened template file instead of writing the exact validated bytes.");
        Require(File.ReadAllBytes(Path.Combine(destClean, "assets", "model.glb")).SequenceEqual(binaryPayload),
            "Create did not preserve binary template bytes.");
        Require(!File.Exists(Path.Combine(destClean, "README.md"))
            && !File.Exists(Path.Combine(destClean, "other.example.json")),
            "Create did not skip README.md or non-project example JSON.");
        var createdStudio = JsonNode.Parse(File.ReadAllText(Path.Combine(destClean, "studio.json")))!.AsObject();
        Require(createdStudio["type"]?.GetValue<string>() == "mech",
            "Create did not inject type \"mech\" into untyped template studio.json.");
    }

    private static ProjectKind InvokeDetect(string folder, string? installRoot, object hooks) =>
        (ProjectKind)InvokeInternal(typeof(StudioProject), "DetectInternal", null,
            [folder, installRoot, hooks])!;

    private static MechProject InvokeMechOpen(string folder, string? installRoot, object hooks) =>
        (MechProject)InvokeInternal(typeof(MechProject), "OpenInternal", null,
            [folder, installRoot, hooks])!;

    private static MechProject InvokeMechCreate(
        string folder, string templateFolder, string? installRoot, object hooks) =>
        (MechProject)InvokeInternal(typeof(MechProject), "CreateInternal", null,
            [folder, templateFolder, installRoot, hooks, false])!;

    private static void InvokeMechSaveStudio(MechProject project, object hooks) =>
        InvokeInternal(typeof(MechProject), "SaveStudioInternal", project, [hooks]);

}
