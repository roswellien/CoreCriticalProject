using System.IO;
using System.Reflection;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;

internal static class ProjectKindChecks
{
    private const string ValidMechProjectJson =
        """{"version":1,"lods":[{"source":"a.glb","parts":{}},{}],"model":"hatamoto"}""";
    private const string ValidMapProjectJson =
        """{"format":"MW3_MAP_PACK_V1","id":"arid_basin","spawns":[{"x":1}]}""";

    public static void Run(string root)
    {
        var suiteRoot = Path.Combine(root, "project-kind-checks-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(suiteRoot);

        CheckDetectionAndNoWrites(suiteRoot);
        CheckConflictsAndMalformedFixtures(suiteRoot);
        CheckOpenCreateAndDirtyLifecycle(suiteRoot);
        CheckJsonDocumentStore(suiteRoot);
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
        Expect<NotSupportedException>(() => StudioProject.Open(mapFolder),
            "StudioProject.Open unexpectedly opened an unsupported map project.");
        Expect<InvalidDataException>(() => MechProject.Open(mapFolder),
            "MechProject.Open accepted a map project.");

        var campaignFolder = Folder(root, "open-campaign");
        File.WriteAllText(Path.Combine(campaignFolder, "campaign.json"), "{}");
        Expect<NotSupportedException>(() => StudioProject.Open(campaignFolder),
            "StudioProject.Open unexpectedly opened an unsupported campaign project.");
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

    private static void CheckJsonDocumentStore(string root)
    {
        var docFolder = Folder(root, "doc-store");
        var docPath = Path.Combine(docFolder, "map.json");
        const string formatted =
            "{\r\n  \"format\": \"MW3_MAP_PACK_V1\",\r\n  \"scale\": 1e+02,\r\n"
            + "  \"spawns\": [{\"id\": 1}, {\"id\": 2}],\r\n"
            + "  \"unknown_nested\": {\"keep\": [true, \"+X\"], \"extra\": 7}\r\n}\r\n";
        var originalBytes = Encoding.UTF8.GetPreamble()
            .Concat(Encoding.UTF8.GetBytes(formatted)).ToArray();
        File.WriteAllBytes(docPath, originalBytes);

        var store = JsonDocumentStore.Open(docPath);
        Require(!store.IsDirty, "Freshly opened JsonDocumentStore started dirty.");

        // No-op Save must preserve exact bytes (BOM, CRLF, whitespace, number spelling).
        store.Save();
        Require(originalBytes.SequenceEqual(File.ReadAllBytes(docPath)),
            "No-op JsonDocumentStore.Save modified untouched bytes.");

        // Grow array, save, and re-read; nested unknowns must survive.
        store.Root["spawns"]!.AsArray().Add(new JsonObject { ["id"] = 3 });
        Require(store.IsDirty, "Growing an array did not mark JsonDocumentStore dirty.");
        store.Save();
        Require(!store.IsDirty, "Successful JsonDocumentStore.Save did not clear IsDirty.");
        Require(Directory.GetFiles(docFolder, "*.tmp").Length == 0,
            "JsonDocumentStore.Save left a temporary file behind.");

        var afterGrow = JsonDocumentStore.Open(docPath);
        Require(afterGrow.Root["spawns"]!.AsArray().Count == 3
            && afterGrow.Root["spawns"]![2]!["id"]!.GetValue<int>() == 3
            && afterGrow.Root["unknown_nested"]!["keep"]![1]!.GetValue<string>() == "+X"
            && afterGrow.Root["unknown_nested"]!["extra"]!.GetValue<int>() == 7,
            "Grown array or nested unknown fields did not survive save and re-read.");

        // Shrink array, save, and re-read.
        afterGrow.Root["spawns"]!.AsArray().RemoveAt(1);
        afterGrow.Root["spawns"]!.AsArray().RemoveAt(1);
        Require(afterGrow.IsDirty, "Shrinking an array did not mark JsonDocumentStore dirty.");
        afterGrow.Save();
        Require(!afterGrow.IsDirty, "Save after shrink did not clear IsDirty.");

        var afterShrink = JsonDocumentStore.Open(docPath);
        Require(afterShrink.Root["spawns"]!.AsArray().Count == 1
            && afterShrink.Root["spawns"]![0]!["id"]!.GetValue<int>() == 1
            && afterShrink.Root["unknown_nested"]!["extra"]!.GetValue<int>() == 7,
            "Shrunk array or nested unknown fields did not survive save and re-read.");

        // External conflict must throw IOException, preserve dirty state and leave disk intact.
        afterShrink.Root["spawns"]!.AsArray().Add(new JsonObject { ["id"] = 9 });
        Require(afterShrink.IsDirty, "Edit before conflict check did not mark dirty.");
        const string externalContent = """{"format":"MW3_MAP_PACK_V1","spawns":[{"id":99}]}""";
        File.WriteAllText(docPath, externalContent);
        Expect<IOException>(afterShrink.Save,
            "JsonDocumentStore.Save did not refuse an externally modified file.");
        Require(afterShrink.IsDirty, "External conflict cleared IsDirty.");
        Require(File.ReadAllText(docPath) == externalContent,
            "External conflict overwrote the externally modified file.");
        Require(Directory.GetFiles(docFolder, "*.tmp").Length == 0,
            "External conflict left a temporary file behind.");

        // Write failure (read-only target) must clean up temp files and keep IsDirty true.
        var failFolder = Folder(root, "doc-write-fail");
        var failPath = Path.Combine(failFolder, "readonly.json");
        File.WriteAllText(failPath, """{"items":[1]}""");
        var failStore = JsonDocumentStore.Open(failPath);
        failStore.Root["items"]!.AsArray().Add(2);
        var beforeFail = File.ReadAllBytes(failPath);
        File.SetAttributes(failPath, FileAttributes.ReadOnly);
        try
        {
            bool threwWriteError = false;
            try { failStore.Save(); }
            catch (Exception error) when (error is UnauthorizedAccessException or IOException)
            {
                threwWriteError = true;
            }
            Require(threwWriteError,
                "Save unexpectedly succeeded on a read-only target file.");
            Require(failStore.IsDirty, "Write failure cleared IsDirty.");
            Require(beforeFail.SequenceEqual(File.ReadAllBytes(failPath)),
                "Write failure altered the read-only target file.");
            Require(Directory.GetFiles(failFolder, "*.tmp").Length == 0,
                "Write failure left a temporary file behind.");
        }
        finally
        {
            ClearReadOnly(failPath);
        }

        // Malformed JSON documents must be refused on Open.
        foreach (var badJson in new[] { "{ bad", "[]", """{"a":1,"a":2}""" })
        {
            var badPath = Path.Combine(docFolder, "bad-" + Guid.NewGuid().ToString("N") + ".json");
            File.WriteAllText(badPath, badJson);
            Expect<InvalidDataException>(() => JsonDocumentStore.Open(badPath),
                $"JsonDocumentStore.Open accepted malformed JSON: {badJson}");
        }

        // Linked paths must be refused before reading or writing.
        var linkedDir = Path.Combine(root, "doc-linked-alias");
        Require(NativeJunctions.TryCreateDirectoryJunction(linkedDir, docFolder, out var reason),
            "Junction fixture unavailable: " + reason);
        try
        {
            var linkedDoc = Path.Combine(linkedDir, "map.json");
            Expect<IOException>(() => JsonDocumentStore.Open(linkedDoc),
                "JsonDocumentStore.Open accepted a linked path.");
        }
        finally
        {
            Directory.Delete(linkedDir, recursive: false);
        }
    }

    private static void CheckHandleBasedPathRaceProtection(string root)
    {
        CheckParentPinningAndConcurrentReads(root);
        CheckReadLeafAndSubdirSubstitution(root);
        CheckSaveParentSwapAndRecovery(root);
        CheckSaveLeafJunctionExternalEditAndTempProtection(root);
        CheckSaveExpectedAbsentAndReadOnlyRace(root);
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

    private static void CheckSaveLeafJunctionExternalEditAndTempProtection(string root)
    {
        var docDir = Folder(root, "race-save-leaf");
        var docPath = Path.Combine(docDir, "map.json");
        File.WriteAllText(docPath, ValidMapProjectJson);
        var originalBytes = File.ReadAllBytes(docPath);
        var outsideDir = Folder(root, "race-save-leaf-outside");
        var outsideSentinelPath = Path.Combine(outsideDir, "sentinel.txt");
        File.WriteAllText(outsideSentinelPath, "outside-intact");

        // 1. Leaf substituted with a junction right before publish; temp must be protected from
        //    external delete/swap and cleaned up by handle on failure.
        var store = JsonDocumentStore.Open(docPath);
        store.Root["id"] = "leaf_race";
        bool tempDeleteBlocked = false;
        var leafJunctionHooks = CreateHooks(afterTempWriteBeforePublish: (target, temp) =>
        {
            Require(File.Exists(temp), "Expected temp file to exist before publish.");
            try
            {
                File.Delete(temp);
            }
            catch (IOException)
            {
                tempDeleteBlocked = true;
            }
            File.Delete(docPath);
            Require(NativeJunctions.TryCreateDirectoryJunction(docPath, outsideDir, out var reason),
                "Junction fixture unavailable: " + reason);
        });
        try
        {
            Expect<IOException>(() => InvokeDocStoreSave(store, leafJunctionHooks),
                "Save succeeded after leaf was replaced with a junction before publish.");
            Require(tempDeleteBlocked, "Temp file was not protected from external delete/swap.");
            Require(store.IsDirty, "Failed save after leaf junction cleared IsDirty.");
            Require(File.ReadAllText(outsideSentinelPath) == "outside-intact"
                && Directory.GetFileSystemEntries(outsideDir).Length == 1,
                "Save touched the outside junction target.");
            Require(Directory.GetFiles(docDir, "*.tmp").Length == 0,
                "Failed save after leaf junction left a temp file behind.");
        }
        finally
        {
            if (Directory.Exists(docPath)) Directory.Delete(docPath, recursive: false);
            File.WriteAllBytes(docPath, originalBytes);
        }

        // 2. External modification between temp write and publish must be caught without overwrite.
        const string externalContent = """{"format":"MW3_MAP_PACK_V1","id":"external_winner","spawns":[]}""";
        var externalEditHooks = CreateHooks(afterTempWriteBeforePublish: (target, temp) =>
        {
            File.WriteAllText(docPath, externalContent);
        });
        Expect<IOException>(() => InvokeDocStoreSave(store, externalEditHooks),
            "Save overwrote a file modified externally right before publish.");
        Require(store.IsDirty, "External-edit race cleared IsDirty.");
        Require(File.ReadAllText(docPath) == externalContent,
            "External-edit race overwrote the external bytes.");
        Require(Directory.GetFiles(docDir, "*.tmp").Length == 0,
            "External-edit race left a temp file behind.");

        // Restore original bytes and verify clean retry.
        File.WriteAllBytes(docPath, originalBytes);
        store.Save();
        Require(!store.IsDirty, "Retry after external-edit race did not clear IsDirty.");
        Require(Directory.GetFiles(docDir, "*.tmp").Length == 0,
            "Retry after external-edit race left a temp file behind.");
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

    private static object CreateHooks(
        Action<string>? onDirectoryPinned = null,
        Action<string>? beforeLeafOpen = null,
        Action<string, string>? afterTempWriteBeforePublish = null)
    {
        var hooksType = typeof(StudioProject).Assembly.GetType(
            "CoreCriticalModStudio.Core.ProjectFileAccess+FileAccessHooks", throwOnError: true)!;
        var hooks = Activator.CreateInstance(hooksType)!;
        if (onDirectoryPinned is not null)
            hooksType.GetProperty("OnDirectoryPinned")!.SetValue(hooks, onDirectoryPinned);
        if (beforeLeafOpen is not null)
            hooksType.GetProperty("BeforeLeafOpen")!.SetValue(hooks, beforeLeafOpen);
        if (afterTempWriteBeforePublish is not null)
            hooksType.GetProperty("AfterTempWriteBeforePublish")!
                .SetValue(hooks, afterTempWriteBeforePublish);
        return hooks;
    }

    private static ProjectKind InvokeDetect(string folder, string? installRoot, object hooks) =>
        (ProjectKind)InvokeInternal(typeof(StudioProject), "DetectInternal", null,
            [folder, installRoot, hooks])!;

    private static MechProject InvokeMechOpen(string folder, string? installRoot, object hooks) =>
        (MechProject)InvokeInternal(typeof(MechProject), "OpenInternal", null,
            [folder, installRoot, hooks])!;

    private static void InvokeMechSaveStudio(MechProject project, object hooks) =>
        InvokeInternal(typeof(MechProject), "SaveStudioInternal", project, [hooks]);

    private static JsonDocumentStore InvokeDocStoreOpen(string path, object hooks) =>
        (JsonDocumentStore)InvokeInternal(typeof(JsonDocumentStore), "OpenInternal", null,
            [path, hooks])!;

    private static void InvokeDocStoreSave(JsonDocumentStore store, object hooks) =>
        InvokeInternal(typeof(JsonDocumentStore), "SaveInternal", store, [hooks]);

    private static object? InvokeInternal(Type type, string methodName, object? instance, object?[] args)
    {
        var flags = BindingFlags.NonPublic | (instance is null ? BindingFlags.Static : BindingFlags.Instance);
        var method = type.GetMethod(methodName, flags)
            ?? throw new MissingMethodException(type.FullName, methodName);
        try
        {
            return method.Invoke(instance, args);
        }
        catch (TargetInvocationException error) when (error.InnerException is not null)
        {
            throw error.InnerException;
        }
    }

    private static bool PathsEqual(string left, string right) =>
        Path.TrimEndingDirectorySeparator(Path.GetFullPath(left))
            .Equals(Path.TrimEndingDirectorySeparator(Path.GetFullPath(right)),
                StringComparison.OrdinalIgnoreCase);

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static void ClearReadOnly(string path)
    {
        if (File.Exists(path))
            File.SetAttributes(path, File.GetAttributes(path) & ~FileAttributes.ReadOnly);
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new Exception(message);
    }

    private static void Expect<T>(Action action, string message) where T : Exception
    {
        try
        {
            action();
        }
        catch (T)
        {
            return;
        }
        throw new Exception($"{message} (expected {typeof(T).Name}).");
    }
}
