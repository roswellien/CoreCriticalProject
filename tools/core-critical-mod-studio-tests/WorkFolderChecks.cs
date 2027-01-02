using System.IO;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

// Checks the work folder and creating a project by name: the settings that hold the work
// folder, every refusal of WorkFolder.Check, Prepare, Suggest, the requireNewFolder switch
// with the cleanup after a failed create, and CheckName against SafeName. Everything that
// reads the computer comes from a made-up WorkFolderContext, so the checks never touch the
// real drives, registry, known folders or saved settings.
internal static class WorkFolderChecks
{
    public static void Run()
    {
        // The work folder's own path limit is 100 characters, so the fixtures need a short
        // root of their own instead of the check runner's deep temp folder.
        var shortRoot = ShortRoot();
        try
        {
            var suite = Path.Combine(shortRoot, "s");
            Directory.CreateDirectory(suite);
            CheckNamesAndFolderFor(suite);
            CheckRefusals(suite);
            CheckPrepare(suite);
            CheckSuggest(suite);
            CheckCreateByName(suite);
            CheckSettings(suite);
            CheckLauncherSettings(suite);
            CheckTypedNames(suite);
        }
        finally
        {
            Directory.Delete(shortRoot, recursive: true);
        }
    }

    internal static string ShortRoot()
    {
        var folder = Path.Combine(
            Path.GetTempPath(), "wf-" + Guid.NewGuid().ToString("N")[..8]);
        var created = Directory.CreateDirectory(folder).FullName;
        // The fixture's accepted paths (a suggestion under Documents, a prepared work
        // folder) must stay under the 100-character work-folder limit, so the root itself
        // needs room for the longest suffix; a long user name in TEMP can leave too little.
        const int longestAcceptedSuffix = 46; // "\s\suggest\Documents\Core Critical Mod Studio"
        if (created.Length + longestAcceptedSuffix > PackLibrary.MaxRootLength)
            throw new IOException(
                $"The temporary folder is too long for the work-folder checks: \"{created}\" "
                + $"leaves less than {longestAcceptedSuffix} of the {PackLibrary.MaxRootLength} "
                + "characters the fixture needs. Set TEMP to a shorter folder.");
        return created;
    }

    private static void CheckNamesAndFolderFor(string suite)
    {
        Require(WorkFolder.MechsName == "Mechs" && WorkFolder.MapsName == "Maps"
            && WorkFolder.CampaignsName == "Campaigns" && WorkFolder.ContentName == "Content",
            "The four subfolder names changed.");
        Require(WorkFolder.KindFolderNames.SequenceEqual(
            [WorkFolder.MechsName, WorkFolder.MapsName, WorkFolder.CampaignsName,
                WorkFolder.ContentName]),
            "The four subfolder names are not Mechs, Maps, Campaigns and Content.");
        var work = Path.Combine(Folder(suite, "folder-for"), "work");
        Require(WorkFolder.FolderFor(work, ProjectKind.Mech) == Path.Combine(work, "Mechs")
            && WorkFolder.FolderFor(work, ProjectKind.Map) == Path.Combine(work, "Maps")
            && WorkFolder.FolderFor(work, ProjectKind.Campaign) == Path.Combine(work, "Campaigns")
            && WorkFolder.FolderFor(work, ProjectKind.Content) == Path.Combine(work, "Content"),
            "FolderFor did not return the kind's subfolder.");
    }

    private static void CheckRefusals(string suite)
    {
        var baseDir = Folder(suite, "refusals");
        var context = MakeContext(baseDir);
        var reasons = new List<string>();

        string? Reason(string? folder, WorkFolderContext? ctx = null)
        {
            var reason = WorkFolder.Check(folder, ctx ?? context);
            if (reason is not null)
                reasons.Add(reason);
            return reason;
        }

        Require(Reason(null) is not null, "A missing folder was accepted.");
        Require(Reason("   ") is not null, "A blank folder was accepted.");
        Require(Reason("relative\\folder") is not null, "A relative path was accepted.");
        if (OperatingSystem.IsWindows())
        {
            var deviceReason = Reason(@"\\?\C:\work");
            Require(deviceReason is not null
                && deviceReason.Contains("ordinary", StringComparison.Ordinal),
                "A device path was accepted, or its refusal lost its reason: " + deviceReason);
        }

        var platformRoot = Path.GetPathRoot(Path.GetFullPath(baseDir))!;
        var rootReason = Reason(platformRoot);
        Require(rootReason is not null && rootReason.Contains("whole drive",
            StringComparison.Ordinal),
            "A drive's root was accepted: " + rootReason);

        var tooLong = Path.Combine(baseDir, new string('a', 101));
        var longReason = Reason(tooLong);
        Require(longReason is not null && longReason.Contains("at most 100",
            StringComparison.Ordinal),
            "A path longer than 100 characters was accepted: " + longReason);

        var filePath = Path.Combine(baseDir, "a-file.txt");
        File.WriteAllText(filePath, "x");
        Require(Reason(filePath) is not null, "A file was accepted as the work folder.");

        // An ancestor that is a file gives a refusal in plain words, no exception.
        var underFile = Reason(Path.Combine(filePath, "child", "work"));
        Require(underFile is not null && underFile.Contains("because", StringComparison.Ordinal),
            "A folder under a file did not give a plain refusal: " + underFile);

        // A drive that isn't ready gets the "isn't ready" text, not the NTFS text.
        var notReadyReason = Reason(
            Path.Combine(baseDir, "work"), MakeContext(baseDir, format: null));
        Require(notReadyReason is not null
            && notReadyReason.Contains("isn't ready", StringComparison.Ordinal)
            && !notReadyReason.Contains("NTFS", StringComparison.Ordinal),
            "A drive that isn't ready got the NTFS text: " + notReadyReason);

        // A subst drive: the real path is on another drive letter, so refuse with that path.
        var alias = Path.Combine(baseDir, "subst");
        var substContext = MakeContext(baseDir,
            resolveRealPath: p => p.StartsWith(alias, StringComparison.OrdinalIgnoreCase)
                ? @"Q:\Real\Elsewhere" + p[alias.Length..]
                : Path.GetFullPath(p));
        var substReason = Reason(alias, substContext);
        Require(substReason is not null
            && substReason.Contains("is another name for", StringComparison.Ordinal)
            && substReason.Contains(@"Q:\Real\Elsewhere", StringComparison.Ordinal)
            && substReason.Contains("Choose that folder itself", StringComparison.Ordinal),
            "A subst alias was not refused with its real path: " + substReason);

        // A short 8.3 name hides a long real path; the limit applies to the real path.
        var shortName = Path.Combine(baseDir, "SHORT~1");
        var longReal = Path.Combine(baseDir, new string('r', 120));
        var shortContext = MakeContext(baseDir,
            resolveRealPath: p => p.StartsWith(shortName, StringComparison.OrdinalIgnoreCase)
                ? longReal + p[shortName.Length..]
                : Path.GetFullPath(p));
        var shortReason = Reason(shortName, shortContext);
        Require(shortReason is not null
            && shortReason.Contains("at most 100", StringComparison.Ordinal),
            "The 100-character limit was not applied to the real path: " + shortReason);

        // A protected folder saved as a short name is compared by its real path.
        var gameAlias = Path.Combine(baseDir, "GAMES~1");
        var aliasContext = MakeContext(baseDir,
            resolveRealPath: p => p.StartsWith(gameAlias, StringComparison.OrdinalIgnoreCase)
                ? Path.Combine(baseDir, "Games", "MW3") + p[gameAlias.Length..]
                : Path.GetFullPath(p),
            gameFolders: [gameAlias]);
        var aliasGameReason = Reason(Path.Combine(baseDir, "Games", "MW3", "work"), aliasContext);
        Require(aliasGameReason is not null
            && aliasGameReason.Contains("game folder", StringComparison.Ordinal),
            "A game folder saved as a short name was not protected by its real path: "
            + aliasGameReason);

        // The same for the Studio's own folder, also when its saved path is the short name.
        var installAlias = Path.Combine(baseDir, "INSTAL~1");
        var realInstall = Path.Combine(baseDir, "Installed Studio");
        var installAliasContext = MakeContext(baseDir, installRoot: installAlias,
            resolveRealPath: p => p.StartsWith(installAlias, StringComparison.OrdinalIgnoreCase)
                ? realInstall + p[installAlias.Length..]
                : Path.GetFullPath(p));
        Require(Reason(Path.Combine(realInstall, "Projects"), installAliasContext) is not null,
            "The Studio's folder saved as a short name was not protected by its real path.");

        // The real path lookup of this computer: an ordinary folder is itself, a missing one
        // below it too, a link is its target, and an ordinary folder can be chosen.
        var lookedUp = WorkFolderContext.ResolveRealPathOnComputer(baseDir);
        Require(Path.GetPathRoot(lookedUp) == Path.GetPathRoot(baseDir)
            && Path.GetFileName(lookedUp) == Path.GetFileName(baseDir)
            && Directory.Exists(lookedUp),
            "The real path of an ordinary folder is wrong: " + lookedUp);
        var lookupLink = Path.Combine(baseDir, "lookup-link");
        Require(NativeJunctions.TryCreateDirectoryJunction(lookupLink,
            Folder(baseDir, "lookup-target"), out var lookupWhy),
            "Junction fixture unavailable: " + lookupWhy);
        var lookupTarget = WorkFolderContext.ResolveRealPathOnComputer(
            Path.Combine(lookupLink, "not there", "work"));
        Directory.Delete(lookupLink, recursive: false);
        Require(lookupTarget == Path.Combine(lookedUp, "lookup-target", "not there", "work"),
            "The real path below a link is wrong: " + lookupTarget);
        var realLookupContext = MakeContext(baseDir,
            resolveRealPath: WorkFolderContext.ResolveRealPathOnComputer);
        var ordinaryReason = Reason(Path.Combine(baseDir, "ordinary", "work"), realLookupContext);
        Require(ordinaryReason is null,
            "An ordinary folder was refused with the real path lookup: " + ordinaryReason);

        // The real write probe: a folder it can make passes, an ancestor that is a file
        // refuses in plain words.
        var probeOk = WorkFolderContext.ProbeRealComputer(
            Path.Combine(baseDir, "probe-ok", "work"));
        Require(probeOk is null, "The real write probe refused a folder it can make: " + probeOk);
        Require(Directory.GetFileSystemEntries(baseDir, ".studio-write-*").Length == 0
            && !Directory.Exists(Path.Combine(baseDir, "probe-ok")),
            "The real write probe left something behind.");
        var probeFileReason = WorkFolderContext.ProbeRealComputer(
            Path.Combine(filePath, "under", "work"));
        Require(probeFileReason is not null
            && probeFileReason.Contains("is a file", StringComparison.Ordinal),
            "The real write probe did not refuse a folder under a file in plain words: "
            + probeFileReason);

        var realTarget = Folder(baseDir, "real-target");
        var link = Path.Combine(baseDir, "link");
        Require(NativeJunctions.TryCreateDirectoryJunction(link, realTarget, out var linkWhy),
            "Junction fixture unavailable: " + linkWhy);
        // A recursive delete stops at a junction, so each one goes as soon as it was checked.
        string? linkReason;
        try { linkReason = Reason(link); }
        finally { Directory.Delete(link, recursive: false); }
        Require(linkReason is not null, "A linked folder was accepted.");

        var exfatReason = Reason(Path.Combine(baseDir, "work"), MakeContext(baseDir,
            format: "exFAT"));
        Require(exfatReason is not null && exfatReason.Contains("NTFS", StringComparison.Ordinal),
            "A non-NTFS drive was accepted: " + exfatReason);
        var networkReason = Reason(Path.Combine(baseDir, "work"),
            MakeContext(baseDir, kind: WorkFolderDriveKind.Network));
        Require(networkReason is not null
            && networkReason.Contains("Network", StringComparison.Ordinal),
            "A network drive was accepted: " + networkReason);
        if (OperatingSystem.IsWindows())
            Require(Reason(@"Q:\wf-no-such-drive\work") is not null,
                "A drive that can't be read was accepted.");

        var unwritable = MakeContext(baseDir,
            writeProbe: _ => "The folder is read-only, because the test says so.");
        Require(Reason(Path.Combine(baseDir, "work"), unwritable) is not null,
            "An unwritable folder was accepted.");

        var installReason = Reason(Path.Combine(baseDir, "Install", "work"));
        Require(installReason is not null
            && installReason.Contains("install", StringComparison.OrdinalIgnoreCase),
            "The Studio's install folder was accepted: " + installReason);
        var aboveInstallReason = Reason(baseDir);
        Require(aboveInstallReason is not null
            && aboveInstallReason.Contains("install", StringComparison.OrdinalIgnoreCase),
            "A folder above the install folder was accepted: " + aboveInstallReason);

        var dataReason = Reason(Path.Combine(baseDir, "AppData", "MW3Remaster", "work"));
        Require(dataReason is not null && dataReason.Contains("launcher", StringComparison.Ordinal),
            "The launcher's data folder was accepted: " + dataReason);
        var aboveDataReason = Reason(Path.Combine(baseDir, "AppData"));
        Require(aboveDataReason is not null
            && aboveDataReason.Contains("launcher", StringComparison.Ordinal),
            "A folder above the data folder was accepted: " + aboveDataReason);

        var packReason = Reason(Path.Combine(baseDir, "Packs", "work"));
        Require(packReason is not null && packReason.Contains("pack library",
            StringComparison.Ordinal),
            "The pack library was accepted: " + packReason);
        var packAbove = MakeContext(baseDir) with
        {
            InstallRoot = Path.Combine(suite, "far-install"),
            LauncherDataRoot = Path.Combine(suite, "far-appdata")
        };
        var packAboveReason = Reason(baseDir, packAbove);
        Require(packAboveReason is not null
            && packAboveReason.Contains("pack library", StringComparison.Ordinal),
            "A folder above the pack library was accepted: " + packAboveReason);

        var gameReason = Reason(Path.Combine(baseDir, "Games", "MW3", "work"));
        Require(gameReason is not null && gameReason.Contains("game folder",
            StringComparison.Ordinal),
            "The game folder was accepted: " + gameReason);
        var gameAboveReason = Reason(Path.Combine(baseDir, "Games"));
        Require(gameAboveReason is not null
            && gameAboveReason.Contains("game folder", StringComparison.Ordinal),
            "A folder containing the game folder was accepted: " + gameAboveReason);

        var mech3AxReason = Reason(Path.Combine(baseDir, "Mech3AX", "work"));
        Require(mech3AxReason is not null && mech3AxReason.Contains("Mech3AX",
            StringComparison.Ordinal),
            "The Mech3AX folder was accepted: " + mech3AxReason);

        var withFile = Folder(baseDir, "with-file");
        File.WriteAllText(Path.Combine(withFile, WorkFolder.MapsName), "x");
        var fileNameReason = Reason(withFile);
        Require(fileNameReason is not null
            && fileNameReason.Contains("file named", StringComparison.Ordinal),
            "A file named like a subfolder was accepted: " + fileNameReason);

        var withLink = Folder(baseDir, "with-link");
        var linkTarget = Folder(baseDir, "link-target");
        var mechsLink = Path.Combine(withLink, WorkFolder.MechsName);
        Require(NativeJunctions.TryCreateDirectoryJunction(mechsLink, linkTarget, out var link2Why),
            "Junction fixture unavailable: " + link2Why);
        string? linkNameReason;
        try { linkNameReason = Reason(withLink); }
        finally { Directory.Delete(mechsLink, recursive: false); }
        Require(linkNameReason is not null
            && linkNameReason.Contains("is a link", StringComparison.Ordinal),
            "A linked folder named like a subfolder was accepted: " + linkNameReason);

        var project = Folder(baseDir, "a-project");
        File.WriteAllText(Path.Combine(project, "campaign.json"), "{}");
        var selfReason = Reason(project);
        Require(selfReason is not null
            && selfReason.Contains("a Studio project itself", StringComparison.Ordinal),
            "A Studio project folder was accepted: " + selfReason);
        var insideReason = Reason(Path.Combine(project, "child"));
        Require(insideReason is not null
            && insideReason.Contains("inside the Studio project", StringComparison.Ordinal),
            "A folder inside a Studio project was accepted: " + insideReason);

        // Another program's project.json further up doesn't count.
        var clean = Folder(suite, "other-program");
        var otherContext = MakeContext(clean);
        var otherProject = Folder(clean, "other");
        File.WriteAllText(Path.Combine(otherProject, "project.json"), "{}");
        var otherChild = Path.Combine(otherProject, "work");
        var otherReason = WorkFolder.Check(otherChild, otherContext);
        Require(otherReason is null,
            "Another program's project.json refused the folder: " + otherReason);

        // Every refusal says why, in plain words.
        foreach (var reason in reasons)
            Require(reason.Contains("because", StringComparison.Ordinal),
                "A refusal does not say why: " + reason);
    }

    private static void CheckPrepare(string suite)
    {
        var baseDir = Folder(suite, "prepare");
        var context = MakeContext(baseDir);
        var work = Path.Combine(baseDir, "work");
        Directory.CreateDirectory(work);
        var notes = Path.Combine(work, "notes.txt");
        File.WriteAllText(notes, "keep me");
        var maps = Path.Combine(work, WorkFolder.MapsName);
        Directory.CreateDirectory(maps);
        var keep = Path.Combine(maps, "keep.txt");
        File.WriteAllText(keep, "keep me too");
        var notesBytes = File.ReadAllBytes(notes);
        var keepBytes = File.ReadAllBytes(keep);

        var before = WorkFolder.Check(work, context);
        Require(before is null, "A good work folder was refused: " + before);
        WorkFolder.Prepare(work, context);
        Require(Directory.Exists(Path.Combine(work, WorkFolder.MechsName))
            && Directory.Exists(Path.Combine(work, WorkFolder.CampaignsName))
            && Directory.Exists(Path.Combine(work, WorkFolder.ContentName)),
            "Prepare did not create the missing subfolders.");
        Require(Directory.Exists(maps), "Prepare removed an existing subfolder.");
        Require(notesBytes.SequenceEqual(File.ReadAllBytes(notes))
            && keepBytes.SequenceEqual(File.ReadAllBytes(keep)),
            "Prepare changed existing files byte for byte.");
        Require(WorkFolder.Check(work, context) is null, "A prepared work folder was refused.");

        var refused = Path.Combine(baseDir, "Install", "work");
        Expect<IOException>(() => WorkFolder.Prepare(refused, context));
        Require(!Directory.Exists(refused), "Prepare created a refused folder.");
    }

    private static void CheckSuggest(string suite)
    {
        var baseDir = Folder(suite, "suggest");
        var documents = Path.Combine(baseDir, "Documents");
        var profile = Path.Combine(baseDir, "User");
        var context = MakeContext(baseDir, documentsFolder: documents, userProfile: profile);
        var suggested = WorkFolder.Suggest(context);
        Require(suggested == Path.Combine(documents, "Core Critical Mod Studio"),
            "The suggestion was not Documents\\Core Critical Mod Studio: " + suggested);
        Require(WorkFolder.Check(suggested, context) is null,
            "The suggestion does not pass the same checks as a chosen folder.");

        // Documents inside a OneDrive folder moves the suggestion to the profile folder.
        var oneDrive = Path.Combine(baseDir, "OneDrive");
        var oneDriveDocuments = Path.Combine(oneDrive, "Documents");
        var oneDriveContext = MakeContext(baseDir, documentsFolder: oneDriveDocuments,
            userProfile: profile, oneDrive: [oneDrive]);
        Require(WorkFolder.Suggest(oneDriveContext) == Path.Combine(profile,
            "Core Critical Mod Studio"),
            "A OneDrive Documents folder did not move the suggestion to the profile folder.");

        // A suggested drive with less than 5 GB moves the suggestion to the roomiest
        // built-in NTFS drive.
        var otherDriveRoot = WithSeparator(Path.Combine(Path.GetDirectoryName(suite)!,
            "d" + Guid.NewGuid().ToString("N")[..8]));
        var lowSpace = MakeContext(baseDir, freeSpace: 1L << 30, documentsFolder: documents,
            userProfile: profile, writeProbe: _ => null,
            extraDrives: [new WorkFolderDrive(otherDriveRoot, "NTFS", 50L << 30,
                WorkFolderDriveKind.Fixed)]);
        var fallback = WorkFolder.Suggest(lowSpace);
        Require(fallback == Path.Combine(otherDriveRoot, "Core Critical Mod Studio"),
            "A low-space suggested drive did not move the suggestion to the fallback drive: "
            + fallback);
        Require(WorkFolder.Check(fallback, lowSpace) is null,
            "The fallback suggestion does not pass the same checks.");

        // When no built-in NTFS drive has 5 GB, the first suggestion stays.
        var noneRoomy = MakeContext(baseDir, freeSpace: 1L << 30, documentsFolder: documents,
            userProfile: profile, writeProbe: _ => null,
            extraDrives: [new WorkFolderDrive(otherDriveRoot, "NTFS", 2L << 30,
                WorkFolderDriveKind.Fixed)]);
        Require(WorkFolder.Suggest(noneRoomy) == Path.Combine(documents,
            "Core Critical Mod Studio"),
            "The first suggestion did not stay when no drive has 5 GB.");

        // Free space that can't be read keeps the first suggestion and doesn't block.
        var unreadable = MakeContext(baseDir, freeSpace: null, documentsFolder: documents,
            userProfile: profile, writeProbe: _ => null);
        Require(WorkFolder.Suggest(unreadable) == Path.Combine(documents,
            "Core Critical Mod Studio"),
            "An unreadable free space changed the suggestion.");
        Require(WorkFolder.FreeSpace(Path.Combine(documents, "x"), context) == 100L << 30,
            "FreeSpace did not report the drive's free space.");
        Require(WorkFolder.FreeSpace(Path.Combine(documents, "x"), unreadable) is null,
            "FreeSpace did not report unreadable free space as null.");

        // A first suggestion that doesn't pass the checks for any reason — here a network
        // Documents folder — falls back to the profile folder, then the NTFS drives by free
        // space.
        var netRoot = Path.Combine(baseDir, "Net");
        var netDocuments = Path.Combine(netRoot, "Documents");
        var netContext = MakeContext(baseDir, documentsFolder: netDocuments, userProfile: profile,
            writeProbe: _ => null,
            extraDrives: [new WorkFolderDrive(WithSeparator(netRoot), "NTFS", 100L << 30,
                WorkFolderDriveKind.Network)]);
        var netSuggested = WorkFolder.Suggest(netContext);
        Require(netSuggested == Path.Combine(profile, "Core Critical Mod Studio"),
            "A network Documents folder did not move the suggestion to the profile folder: "
            + netSuggested);

        // A too-long first suggestion moves to the profile folder as well.
        var longDocuments = Path.Combine(baseDir, new string('d', 90), "Documents");
        var longContext = MakeContext(baseDir, documentsFolder: longDocuments,
            userProfile: profile, writeProbe: _ => null);
        Require(WorkFolder.Suggest(longContext)
            == Path.Combine(profile, "Core Critical Mod Studio"),
            "A too-long Documents suggestion did not move to the profile folder: "
            + WorkFolder.Suggest(longContext));
    }

    private static void CheckCreateByName(string suite)
    {
        var baseDir = Folder(suite, "by-name");
        var context = MakeContext(baseDir);
        var install = Path.Combine(baseDir, "Install");
        Directory.CreateDirectory(install);
        var work = Path.Combine(baseDir, "work");
        WorkFolder.Prepare(work, context);

        // By name the kind's subfolder may be missing; Create makes it again.
        Directory.Delete(Path.Combine(work, WorkFolder.MapsName));
        var mapFolder = Path.Combine(work, WorkFolder.MapsName, "Iron Ridge");
        var map = MapProject.Create(mapFolder,
            MapProject.NewDocument("iron_ridge", "Iron Ridge", "c1"), install,
                requireNewFolder: true);
        Require(map.Folder == Path.GetFullPath(mapFolder) && map.Kind == ProjectKind.Map,
            "The map was not created by name.");
        Require(Directory.Exists(Path.Combine(work, WorkFolder.MapsName)),
            "Create did not make the kind's subfolder again.");

        // A folder that appears right before Create counts as taken, even when empty.
        var taken = Path.Combine(work, WorkFolder.MapsName, "Taken");
        Directory.CreateDirectory(taken);
        Expect<IOException>(() => MapProject.Create(taken,
            MapProject.NewDocument("taken", "Taken", "c1"), install, requireNewFolder: true));
        Require(Directory.Exists(taken) && !Directory.EnumerateFileSystemEntries(taken).Any(),
            "A refused create changed the folder that appeared meanwhile.");

        // A file with that name is taken too, and stays as it is.
        var fileTaken = Path.Combine(work, WorkFolder.MapsName, "FileTaken");
        File.WriteAllText(fileTaken, "someone else");
        Expect<IOException>(() => MapProject.Create(fileTaken,
            MapProject.NewDocument("file_taken", "File Taken", "c1"), install,
                requireNewFolder: true));
        Require(File.ReadAllText(fileTaken) == "someone else",
            "A refused create removed a file somebody else put there.");

        // Without the switch an existing empty folder is still accepted (existing callers).
        var emptyExisting = Path.Combine(work, WorkFolder.MapsName, "EmptyOk");
        Directory.CreateDirectory(emptyExisting);
        var map2 = MapProject.Create(emptyExisting,
            MapProject.NewDocument("empty_ok", "Empty Ok", "c1"), install);
        Require(map2.Folder == Path.GetFullPath(emptyExisting),
            "An existing empty folder was refused without requireNewFolder.");

        // The work folder itself is never made again by a by-name create.
        var goneWork = Path.Combine(baseDir, "gone-work");
        var goneFolder = Path.Combine(goneWork, WorkFolder.MapsName, "Nope");
        Expect<IOException>(() => MapProject.Create(goneFolder,
            MapProject.NewDocument("nope", "Nope", "c1"), install, requireNewFolder: true));
        Require(!Directory.Exists(goneWork), "A by-name create re-made the missing work folder.");

        var campaignFolder = Path.Combine(work, WorkFolder.CampaignsName, "Iron March");
        var campaign = CampaignProject.Create(campaignFolder, "iron_march", "Iron March",
            install, requireNewFolder: true);
        Require(campaign.Kind == ProjectKind.Campaign && campaign.Id == "iron_march"
            && campaign.Title == "Iron March",
            "The campaign was not created by name.");
        Expect<IOException>(() => CampaignProject.Create(campaignFolder, "again", "Again",
            install, requireNewFolder: true));
        Require(Directory.Exists(campaignFolder)
            && File.Exists(Path.Combine(campaignFolder, "campaign.json")),
            "A refused campaign create changed the existing project.");

        var template = Path.Combine(baseDir, "template");
        Directory.CreateDirectory(Path.Combine(template, "source", "payload"));
        File.WriteAllText(Path.Combine(template, "project.example.json"),
            """{"version":1,"lods":[{},{}],"model":"hatamoto"}""");
        File.WriteAllText(Path.Combine(template, "source", "mech-source.json"), "{}");
        File.WriteAllText(Path.Combine(template, "source", "payload", "pack.json"), "{}");
        var mechFolder = Path.Combine(work, WorkFolder.MechsName, "New Mech");
        var mech = MechProject.Create(mechFolder, template, install, requireNewFolder: true);
        Require(mech.Kind == ProjectKind.Mech && mech.Folder == Path.GetFullPath(mechFolder),
            "The mech was not created by name.");
        Expect<IOException>(() => MechProject.Create(mechFolder, template, install,
            requireNewFolder: true));

        // A failed create removes only what it made.
        var failMap = Path.Combine(work, WorkFolder.MapsName, "FailMap");
        Expect<IOException>(() => MapProject.CreateInternal(failMap,
            MapProject.NewDocument("fail_map", "Fail Map", "c1"), install, ThrowOnStudioJson(null),
            requireNewFolder: true));
        Require(!Directory.Exists(failMap), "A failed map create left its folder behind.");

        var failMapForeign = Path.Combine(work, WorkFolder.MapsName, "FailMapForeign");
        Expect<IOException>(() => MapProject.CreateInternal(failMapForeign,
            MapProject.NewDocument("fail_map_foreign", "Fail Map Foreign", "c1"), install,
            ThrowOnStudioJson(failMapForeign), requireNewFolder: true));
        Require(OnlyForeignFileLeft(failMapForeign),
            "A failed map create left more than the foreign file behind.");

        var failCampaign = Path.Combine(work, WorkFolder.CampaignsName, "FailCampaign");
        Expect<IOException>(() => CampaignProject.CreateInternal(failCampaign, "fail_campaign",
            "Fail Campaign", install, ThrowOnStudioJson(null), requireNewFolder: true));
        Require(!Directory.Exists(failCampaign),
            "A failed campaign create left its folder behind.");

        var failCampaignForeign = Path.Combine(work, WorkFolder.CampaignsName,
            "FailCampaignForeign");
        Expect<IOException>(() => CampaignProject.CreateInternal(failCampaignForeign,
            "fail_campaign_foreign", "Fail Campaign Foreign", install,
            ThrowOnStudioJson(failCampaignForeign), requireNewFolder: true));
        Require(OnlyForeignFileLeft(failCampaignForeign),
            "A failed campaign create left more than the foreign file behind.");

        int mechCalls = 0;
        string? mechForeignFolder = null;
        var mechHooks = new ProjectFileAccess.FileAccessHooks
        {
            AfterTempWriteBeforePublish = (target, _) =>
            {
                mechCalls++;
                if (mechCalls == 2)
                {
                    if (mechForeignFolder is not null)
                        File.WriteAllText(
                            Path.Combine(mechForeignFolder, "foreign.txt"), "foreign");
                    throw new IOException("simulated failure");
                }
            }
        };
        var failMech = Path.Combine(work, WorkFolder.MechsName, "FailMech");
        Expect<IOException>(() => MechProject.CreateInternal(failMech, template, install,
            mechHooks, requireNewFolder: true));
        Require(!Directory.Exists(failMech), "A failed mech create left folders behind.");

        var failMechForeign = Path.Combine(work, WorkFolder.MechsName, "FailMechForeign");
        mechForeignFolder = failMechForeign;
        mechCalls = 0;
        Expect<IOException>(() => MechProject.CreateInternal(failMechForeign, template, install,
            mechHooks, requireNewFolder: true));
        Require(OnlyForeignFileLeft(failMechForeign),
            "A failed mech create left more than the foreign file behind.");
        mechForeignFolder = null;

        // A foreign studio.json with our exact bytes that appears before ours is published is
        // not ours: the cleanup leaves it alone.
        var twinMap = Path.Combine(work, WorkFolder.MapsName, "Twin");
        MapProject.Create(twinMap, MapProject.NewDocument("twin", "Twin", "c1"), install,
            requireNewFolder: true);
        var foreignBytes = File.ReadAllBytes(Path.Combine(twinMap, "studio.json"));
        bool foreignFileWritten = false;
        var failMapIdentical = Path.Combine(work, WorkFolder.MapsName, "FailMapIdentical");
        var identicalHooks = new ProjectFileAccess.FileAccessHooks
        {
            AfterTempWriteBeforePublish = (target, _) =>
            {
                if (Path.GetFileName(target)
                    .Equals("studio.json", StringComparison.OrdinalIgnoreCase))
                {
                    File.WriteAllBytes(target, foreignBytes);
                    foreignFileWritten = true;
                    throw new IOException("simulated failure");
                }
            }
        };
        Expect<IOException>(() => MapProject.CreateInternal(failMapIdentical,
            MapProject.NewDocument("fail_map_identical", "Fail Map Identical", "c1"), install,
            identicalHooks, requireNewFolder: true));
        Require(foreignFileWritten, "The foreign studio.json was never written.");
        Require(Directory.Exists(failMapIdentical)
            && Directory.GetFileSystemEntries(failMapIdentical).Select(Path.GetFileName)
                .SequenceEqual(["studio.json"])
            && File.ReadAllBytes(Path.Combine(failMapIdentical, "studio.json"))
                .SequenceEqual(foreignBytes),
            "A foreign byte-identical studio.json that appeared before ours was published was "
            + "deleted.");

        // The cleanup runs through the still-held pin, never follows a link and never
        // deletes a file whose bytes changed.
        var cleanupBase = Folder(baseDir, "cleanup");
        var otherProject = Folder(cleanupBase, "other-project");
        var otherStudio = Path.Combine(otherProject, "studio.json");
        File.WriteAllText(otherStudio, "shared bytes");
        var junctionLeaf = Path.Combine(cleanupBase, "link-leaf");
        Require(NativeJunctions.TryCreateDirectoryJunction(junctionLeaf, otherProject, out var jw),
            "Junction fixture unavailable: " + jw);
        var changed = Path.Combine(cleanupBase, "changed.txt");
        File.WriteAllText(changed, "changed bytes");
        var unchanged = Path.Combine(cleanupBase, "unchanged.txt");
        File.WriteAllText(unchanged, "written bytes");
        var written = System.Text.Encoding.UTF8.GetBytes("written bytes");
        using (var prefix = ProjectFileAccess.PinExistingPrefix(cleanupBase))
        {
            StudioProject.RemoveFailedCreation(prefix,
            [
                new StudioProject.CreatedFile("link-leaf",
                    System.Text.Encoding.UTF8.GetBytes("shared bytes")),
                new StudioProject.CreatedFile("changed.txt", written),
                new StudioProject.CreatedFile("unchanged.txt", written)
            ]);
        }
        Require(File.ReadAllText(otherStudio) == "shared bytes" && Directory.Exists(junctionLeaf),
            "The cleanup followed or deleted a link.");
        Require(File.ReadAllText(changed) == "changed bytes",
            "The cleanup deleted a file whose bytes changed.");
        Require(!File.Exists(unchanged), "The cleanup did not delete the file it wrote.");
        Directory.Delete(junctionLeaf, recursive: false);

        // A created folder that is replaced by a junction to another project meanwhile is
        // not followed either.
        using (var prefix = ProjectFileAccess.PinExistingPrefix(
            Path.Combine(cleanupBase, "created-sub")))
        {
            Require(NativeJunctions.TryCreateDirectoryJunction(
                Path.Combine(cleanupBase, "created-sub"), otherProject, out _),
                "Junction fixture unavailable.");
            StudioProject.RemoveFailedCreation(prefix,
            [
                new StudioProject.CreatedFile("studio.json",
                    System.Text.Encoding.UTF8.GetBytes("shared bytes"))
            ]);
        }
        Require(File.ReadAllText(otherStudio) == "shared bytes"
            && Directory.Exists(Path.Combine(cleanupBase, "created-sub")),
            "The cleanup deleted through a junction that replaced a created folder.");
        Directory.Delete(Path.Combine(cleanupBase, "created-sub"), recursive: false);

        static ProjectFileAccess.FileAccessHooks ThrowOnStudioJson(string? foreignFolder) =>
            new()
            {
                AfterTempWriteBeforePublish = (target, _) =>
                {
                    var leaf = Path.GetFileName(target);
                    if (leaf.Equals("studio.json", StringComparison.OrdinalIgnoreCase))
                    {
                        if (foreignFolder is not null)
                            File.WriteAllText(
                                Path.Combine(foreignFolder, "foreign.txt"), "foreign");
                        throw new IOException("simulated failure");
                    }
                }
            };

        static bool OnlyForeignFileLeft(string folder)
        {
            if (!Directory.Exists(folder))
                return false;
            var names = Directory.GetFileSystemEntries(folder)
                .Select(Path.GetFileName).OrderBy(name => name, StringComparer.Ordinal).ToArray();
            return names.SequenceEqual(["foreign.txt"]);
        }
    }

    private static void CheckSettings(string suite)
    {
        var folder = Folder(suite, "settings");
        var file = Path.Combine(folder, "settings.json");

        // setup_seen reads as a whole number, 0 when missing or wrong.
        File.WriteAllText(file, """{"setup_seen": 2}""");
        Require(new ModStudioSettings(file).SetupSeen == 2, "setup_seen 2 did not read as 2.");
        foreach (var wrong in new[]
        {
            """{"setup_seen": "1"}""", """{"setup_seen": 1.5}""", """{"setup_seen": -1}""",
            """{"setup_seen": true}""", """{}"""
        })
        {
            File.WriteAllText(file, wrong);
            Require(new ModStudioSettings(file).SetupSeen == 0,
                "A wrong setup_seen did not read as 0: " + wrong);
        }

        // work_folder is a full path or null, and round-trips.
        var settings = new ModStudioSettings(file);
        var work = Path.Combine(folder, "work");
        settings.WorkFolder = work;
        settings.Save();
        Require(new ModStudioSettings(file).WorkFolder == work, "work_folder did not round-trip.");
        foreach (var bad in new[] { "C:foo", @"\foo", "relative\\path", "work" })
            Expect<ArgumentException>(() => settings.WorkFolder = bad);
        Require(settings.WorkFolder == work, "A rejected path changed the setting.");
        settings.WorkFolder = null;
        settings.Save();
        Require(new ModStudioSettings(file).WorkFolder is null,
            "Clearing work_folder did not round-trip.");

        // An unreadable settings file is kept as a copy before the first write, and says so.
        var unreadableFile = Path.Combine(Folder(suite, "settings-unreadable"), "settings.json");
        const string broken = "{ not json";
        File.WriteAllText(unreadableFile, broken);
        var brokenSettings = new ModStudioSettings(unreadableFile);
        Require(brokenSettings.LoadProblem is not null, "An unreadable file reported no problem.");
        brokenSettings.SetupSeen = 1;
        brokenSettings.Save();
        var backups = Directory.GetFiles(Path.GetDirectoryName(unreadableFile)!,
            "settings.json.unreadable-*");
        Require(backups.Length == 1, "The unreadable file was not kept as exactly one copy.");
        Require(File.ReadAllText(backups[0]) == broken,
            "The copy does not hold the original bytes.");
        Require(brokenSettings.UnreadableBackupPath == backups[0]
            && brokenSettings.LoadProblem!.Contains("unreadable", StringComparison.Ordinal),
            "The backup was not reported with a message.");
        var afterSave = new ModStudioSettings(unreadableFile);
        Require(afterSave.SetupSeen == 1 && afterSave.LoadProblem is null,
            "The settings after the backup did not load cleanly.");

        // Two settings objects saving different values one after the other keep both, and the
        // unknown keys stay.
        var sharedFile = Path.Combine(Folder(suite, "settings-shared"), "settings.json");
        File.WriteAllText(sharedFile,
            """{"blender": "C:\\Tools\\blender.exe", "unknown_kept": 42}""");
        var first = new ModStudioSettings(sharedFile);
        var second = new ModStudioSettings(sharedFile);
        first.WorkFolder = work;
        first.Save();
        second.SetupSeen = 1;
        second.Save();
        var model = JsonNode.Parse(File.ReadAllText(sharedFile))!.AsObject();
        Require(model["work_folder"]!.GetValue<string>() == work
            && model["setup_seen"]!.GetValue<int>() == 1
            && model["blender"]!.GetValue<string>() == @"C:\Tools\blender.exe"
            && model["unknown_kept"]!.GetValue<int>() == 42,
            "Two settings objects lost each other's values or the unknown keys.");

        // A changed value is forgotten only after a save that succeeded: a later save of the
        // same object must not write its old value back over a newer file.
        var staleFile = Path.Combine(Folder(suite, "settings-stale"), "settings.json");
        var stale = new ModStudioSettings(staleFile);
        stale.Blender = @"C:\A\blender.exe";
        stale.Save();
        File.WriteAllText(staleFile,
            """{"blender": "C:\\B\\blender.exe", "setup_seen": 2}""");
        stale.Save();
        var kept = JsonNode.Parse(File.ReadAllText(staleFile))!.AsObject();
        Require(kept["blender"]!.GetValue<string>() == @"C:\B\blender.exe"
            && kept["setup_seen"]!.GetValue<int>() == 2,
            "A save wrote a stale value back after a successful save.");

        // A file that is only locked isn't damaged. The save fails, and its values stay.
        var lockedFile = Path.Combine(Folder(suite, "settings-locked"), "settings.json");
        const string good = """{"blender": "C:\\Tools\\blender.exe"}""";
        File.WriteAllText(lockedFile, good);
        var lockedSettings = new ModStudioSettings(lockedFile) { SetupSeen = 1 };
        using (new FileStream(lockedFile, FileMode.Open, FileAccess.Read, FileShare.Delete))
            Expect<IOException>(lockedSettings.Save);
        Require(File.ReadAllText(lockedFile) == good
            && Directory.GetFiles(Path.GetDirectoryName(lockedFile)!)
                .Count(name => !name.EndsWith(".lock", StringComparison.Ordinal)) == 1,
            "A save replaced or copied a settings file that was only locked.");

        // The whole save runs under a lock file beside settings.json: while another Studio
        // holds it, the save is tried again for at most 3 seconds and then fails in plain
        // words; afterwards it works and merges over the file the other Studio wrote.
        var sharedLockFile = Path.Combine(Folder(suite, "settings-two-studios"), "settings.json");
        File.WriteAllText(sharedLockFile, """{"blender": "C:\\Tools\\blender.exe"}""");
        var otherStudio = new ModStudioSettings(sharedLockFile);
        var waiter = new ModStudioSettings(sharedLockFile) { WorkFolder = work };
        using (var lockHandle = new FileStream(sharedLockFile + ".lock", FileMode.OpenOrCreate,
            FileAccess.ReadWrite, FileShare.None))
        {
            var started = DateTime.UtcNow;
            Expect<IOException>(waiter.Save);
            var waited = DateTime.UtcNow - started;
            Require(waited >= TimeSpan.FromSeconds(2),
                "The save did not try the lock again for seconds: " + waited);
        }
        otherStudio.SetupSeen = 2;
        otherStudio.Save();
        waiter.Save();
        var merged = JsonNode.Parse(File.ReadAllText(sharedLockFile))!.AsObject();
        Require(merged["work_folder"]!.GetValue<string>() == work
            && merged["setup_seen"]!.GetValue<int>() == 2
            && merged["blender"]!.GetValue<string>() == @"C:\Tools\blender.exe",
            "The first save while another Studio creates the file did not merge over it: "
            + File.ReadAllText(sharedLockFile));

        // Invalid UTF-8 counts as "can't be read", so the copy is kept first; a BOM is fine.
        var bomFile = Path.Combine(Folder(suite, "settings-bom"), "settings.json");
        File.WriteAllBytes(bomFile,
            new byte[] { 0xEF, 0xBB, 0xBF }.Concat(
                System.Text.Encoding.UTF8.GetBytes("""{"setup_seen": 1}""")).ToArray());
        Require(new ModStudioSettings(bomFile).SetupSeen == 1
            && new ModStudioSettings(bomFile).LoadProblem is null,
            "A BOM in the settings file was not accepted.");
        var invalidFile = Path.Combine(Folder(suite, "settings-invalid-utf8"), "settings.json");
        File.WriteAllBytes(invalidFile,
            System.Text.Encoding.UTF8.GetBytes("""{"blender": "C:\\x""")
                .Concat(new byte[] { 0xFF, 0xFE })
                .Concat(System.Text.Encoding.UTF8.GetBytes("\"}")).ToArray());
        var invalidOriginal = File.ReadAllBytes(invalidFile);
        var invalidSettings = new ModStudioSettings(invalidFile);
        Require(invalidSettings.LoadProblem is not null
            && invalidSettings.LoadProblem.Contains("could not be read", StringComparison.Ordinal),
            "Invalid UTF-8 did not count as unreadable.");
        invalidSettings.SetupSeen = 1;
        invalidSettings.Save();
        var invalidBackups = Directory.GetFiles(Path.GetDirectoryName(invalidFile)!,
            "settings.json.unreadable-*");
        Require(invalidBackups.Length == 1
            && File.ReadAllBytes(invalidBackups[0]).SequenceEqual(invalidOriginal)
            && new ModStudioSettings(invalidFile).SetupSeen == 1,
            "The invalid-UTF-8 file was not kept as a copy before the first write.");

        // setup_seen is never lowered, in memory or on disk.
        var seenFile = Path.Combine(Folder(suite, "settings-seen"), "settings.json");
        File.WriteAllText(seenFile, """{"setup_seen": 2}""");
        var seen = new ModStudioSettings(seenFile);
        seen.SetupSeen = 1;
        Require(seen.SetupSeen == 2, "setup_seen was lowered in memory.");
        seen.Save();
        Require(JsonNode.Parse(File.ReadAllText(seenFile))!["setup_seen"]!.GetValue<int>() == 2,
            "setup_seen was lowered on disk.");
        seen.SetupSeen = 3;
        seen.Save();
        Require(new ModStudioSettings(seenFile).SetupSeen == 3,
            "A higher setup_seen did not round-trip.");

        // A save that fails keeps the changed value, so the next save writes it.
        var blocked = Path.Combine(Folder(suite, "settings-blocked"), "settings.json");
        var blockedSettings = new ModStudioSettings(blocked);
        blockedSettings.SetupSeen = 1;
        Directory.CreateDirectory(blocked);
        try { blockedSettings.Save(); throw new Exception("The blocked save succeeded."); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
        Directory.Delete(blocked);
        blockedSettings.Save();
        Require(new ModStudioSettings(blocked).SetupSeen == 1,
            "A changed value was lost after a failed save.");
    }

    // The launcher's own settings.json is read with a BOM too, and a GamePath that names
    // Mech3.exe protects its folder.
    private static void CheckLauncherSettings(string suite)
    {
        var dataRoot = Folder(suite, "launcher-data");
        var gameFolder = Path.Combine(dataRoot, "Games", "MW3");
        Directory.CreateDirectory(gameFolder);
        var exe = Path.Combine(gameFolder, "Mech3.exe");
        File.WriteAllText(exe, "MZ");
        var settingsPath = Path.Combine(dataRoot, "settings.json");
        var json = $$"""{"GamePath": "{{exe.Replace("\\", "\\\\")}}"}""";
        File.WriteAllBytes(settingsPath,
            new byte[] { 0xEF, 0xBB, 0xBF }.Concat(
                System.Text.Encoding.UTF8.GetBytes(json)).ToArray());
        var (gameFolders, packLibrary) = WorkFolderContext.ReadLauncherFolders(dataRoot);
        Require(gameFolders.Count == 1 && gameFolders[0] == gameFolder
            && packLibrary is null,
            "A GamePath naming Mech3.exe did not protect its folder (read with a BOM): "
            + string.Join(";", gameFolders));

        // Without the BOM it reads the same.
        File.WriteAllText(settingsPath, json);
        var withoutBom = WorkFolderContext.ReadLauncherFolders(dataRoot);
        Require(withoutBom.GameFolders.Count == 1 && withoutBom.GameFolders[0] == gameFolder,
            "The launcher settings did not read without a BOM.");
    }

    private static void CheckTypedNames(string suite)
    {
        var parent = Folder(suite, "typed-names");
        Directory.CreateDirectory(Path.Combine(parent, "Iron Ridge Outpost"));
        File.WriteAllText(Path.Combine(parent, "Iron Ridge Outpost 2"), "file");
        Require(NewProjectFolder.NextFreeName(parent, "Iron Ridge Outpost")
            == "Iron Ridge Outpost 3",
            "The next free name was wrong.");
        Require(NewProjectFolder.NextFreeName(parent, "Fresh") == "Fresh",
            "A free name was not returned as it is.");
        var longName = new string('x', 60);
        Directory.CreateDirectory(Path.Combine(parent, longName));
        var nextLong = NewProjectFolder.NextFreeName(parent, longName);
        Require(nextLong.Length <= 60 && nextLong != longName
            && !Directory.Exists(Path.Combine(parent, nextLong))
            && !File.Exists(Path.Combine(parent, nextLong)),
            "The next free name for a 60-character name was not free or too long: " + nextLong);

        // The next free name never cuts a surrogate pair in half.
        var emojiName = new string('a', 57) + "\U0001F600";
        Directory.CreateDirectory(Path.Combine(parent, emojiName));
        var nextEmoji = NewProjectFolder.NextFreeName(parent, emojiName);
        Require(nextEmoji == new string('a', 57) + " 2"
            && nextEmoji.Length <= 60
            && !nextEmoji.Any(char.IsSurrogate),
            "The next free name cut a surrogate pair in half: " + nextEmoji);

        // CheckName accepts everything SafeName returns, over many odd names.
        var oddNames = new[]
        {
            "", " ", ".", "..", "a/b\\c:d*e?f\"g<h>i|j", "con", "CON", "con.txt", "com¹",
            "com¹.txt", "lpt³", "aux.tar.gz", "nul ", " name", "name ", "name.",
            "a" + new string('b', 59), new string('q', 61), "\t\n", "Name\x0001",
            "日本語の地図", "\U0001F680 emoji", "  spaced  out  ", "trailing...", "semi;colon",
            "percent%s", "star*", "quote\"", "less<", "greater>", "pipe|",
            "con." + new string('d', 100), "com¹." + new string('e', 100),
            // Device names hidden behind leading dots or spaces must not come back reserved.
            ".con", "..nul", ".com1.txt", " .aux", "nul. ",
            // Line separators that Windows forbids are folded to a space by SafeName.
            "a\u2028b", "a\u2029b", "\u2028", "\u00A0"
        };
        foreach (var name in oddNames)
        {
            var safe = NewProjectFolder.SafeName(name);
            var problem = NewProjectFolder.CheckName(safe);
            Require(problem is null,
                $"CheckName refused what SafeName returns for \"{name}\": \"{safe}\": {problem}");
            Require(!NewProjectFolder.IsDeviceName(safe),
                $"SafeName returned the reserved device name \"{safe}\" for \"{name}\".");
        }
        // And it refuses the bad names with a reason.
        var badNames = new[]
        {
            "", " ", "con", "CON", "con.txt", "com¹", "a/b", "a\\b", "a:b", "a*b", "a?b",
            "a\"b", "a<b", "a>b", "a|b", "\x01", " lead", "trail ", "trail.",
            new string('z', 61),
            // Only white space of any kind, and the line separator characters.
            "\u00A0", "\u2028", "\u2029", "a\u2028b", "a\u2029b", " \u00A0 "
        };
        foreach (var name in badNames)
            Require(NewProjectFolder.CheckName(name) is not null,
                $"CheckName accepted the bad name \"{name}\".");
        Require(NewProjectFolder.CheckName("Iron Ridge Outpost") is null,
            "A good name was refused.");
        Require(NewProjectFolder.IsDeviceName("com¹") && NewProjectFolder.IsDeviceName("CON.txt")
            && !NewProjectFolder.IsDeviceName("coma") && !NewProjectFolder.IsDeviceName("con x"),
            "The shared device-name test is wrong.");
    }

    private static WorkFolderContext MakeContext(
        string baseDir,
        string? format = "NTFS",
        long? freeSpace = 100L * 1024 * 1024 * 1024,
        WorkFolderDriveKind kind = WorkFolderDriveKind.Fixed,
        Func<string, string?>? writeProbe = null,
        IReadOnlyList<WorkFolderDrive>? extraDrives = null,
        string? documentsFolder = null,
        string? userProfile = null,
        IReadOnlyList<string>? oneDrive = null,
        Func<string, string>? resolveRealPath = null,
        IReadOnlyList<string>? gameFolders = null,
        string? installRoot = null)
    {
        var drives = new List<WorkFolderDrive>
        {
            new(WithSeparator(Path.GetFullPath(baseDir)), format, freeSpace, kind)
        };
        if (extraDrives is not null)
            drives.AddRange(extraDrives);
        return new WorkFolderContext
        {
            DocumentsFolder = documentsFolder ?? Path.Combine(baseDir, "Documents"),
            UserProfileFolder = userProfile ?? Path.Combine(baseDir, "User"),
            OneDriveFolders = oneDrive ?? [],
            Drives = drives,
            InstallRoot = installRoot ?? Path.Combine(baseDir, "Install"),
            LauncherDataRoot = Path.Combine(baseDir, "AppData", "MW3Remaster"),
            PackLibraryFolder = Path.Combine(baseDir, "Packs"),
            GameFolders = gameFolders ?? [Path.Combine(baseDir, "Games", "MW3")],
            Mech3AxFolder = Path.Combine(baseDir, "Mech3AX"),
            WriteProbe = writeProbe ?? WorkFolderContext.ProbeRealComputer,
            ResolveRealPath = resolveRealPath ?? (path => Path.GetFullPath(path))
        };
    }

    private static string WithSeparator(string path) =>
        path.EndsWith(Path.DirectorySeparatorChar) ? path : path + Path.DirectorySeparatorChar;

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new Exception(message);
    }

    private static void Expect<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { return; }
        throw new Exception($"Expected {typeof(T).Name}.");
    }
}
