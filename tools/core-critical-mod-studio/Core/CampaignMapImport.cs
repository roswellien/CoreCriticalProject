using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>What the "From map project…" operation ended with.</summary>
/// <param name="AddedMission">The mission added to the campaign, or null when none was added.</param>
/// <param name="Status">The one-line result for the section's status line.</param>
/// <param name="DetailLines">Lines for the section's details box (problems, notes, log).</param>
/// <param name="TechnicalLines">
/// Lines for the section's Technical details expander (for example the install path).
/// </param>
/// <param name="RefreshedMaps">
/// The installed maps as refreshed after the install, when the flow got that far; the section
/// shows them in its pickers.
/// </param>
/// <param name="InstalledNotAdded">
/// True when the pack was installed but a cancel or an error stopped the flow before the mission
/// was added.
/// </param>
public sealed record CampaignMapImportResult(
    CampaignMissionEntry? AddedMission,
    string Status,
    IReadOnlyList<string> DetailLines,
    IReadOnlyList<string> TechnicalLines,
    CampaignMapLibrary? RefreshedMaps,
    bool InstalledNotAdded);

/// <summary>How the import reports progress; the section wires these to its own controls.</summary>
public sealed record CampaignMapImportUi(
    Action<string>? Status,
    IProgress<string>? BuildProgress,
    IProgress<PackInstallProgress>? InstallProgress,
    Action<string>? InstallLog);

/// <summary>The identity read from a .mw3pack's pack.json.</summary>
/// <param name="Fingerprint">
/// The SHA-256 of the manifest bytes, which is the fingerprint the campaign-maps reply reports
/// for the installed copy of the same pack.
/// </param>
public sealed record PackArchiveManifest(string Id, string Version, string Fingerprint);

/// <summary>
/// Adds a mission from a map project: ask for the project folder, check it with the map bridge,
/// build the pack or take an already exported one, install it into the Studio's pack library
/// without starting the game, refresh the installed maps and add a mission of the installed
/// pack. The dialogs and tools are properties, so checks run the whole flow without windows.
/// An error or a cancel at any step leaves the campaign project unchanged, and a project that
/// was closed or replaced while the operation runs is never written to.
/// </summary>
public sealed class CampaignMapImport
{
    private readonly ModStudioLayout layout;
    private readonly string dataRoot;
    private readonly Func<LauncherInputs> resolveInputs;
    // The inputs the running import already uses. The install takes them too, so a launcher
    // setting changed meanwhile can't send the pack to another library than the one listed.
    private LauncherInputs? installInputs;

    public CampaignMapImport(ModStudioLayout layout, string dataRoot, Func<LauncherInputs> resolveInputs)
    {
        this.layout = layout ?? throw new ArgumentNullException(nameof(layout));
        PackLibrary.RequireOrdinaryPath(dataRoot);
        if (!Path.IsPathFullyQualified(dataRoot))
            throw new ArgumentException(
                "The launcher data root must be an absolute path.", nameof(dataRoot));
        this.dataRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(dataRoot));
        PackLibrary.RequireOrdinaryPath(this.dataRoot);
        this.resolveInputs = resolveInputs ?? throw new ArgumentNullException(nameof(resolveInputs));

        // Dialogs. The defaults stop the flow, so a caller that forgets to wire one gets a
        // clean cancel instead of a blocked window.
        PickMapProjectFolder = _ => null;
        PickExportedPack = _ => null;
        AskChoice = (_, _, _) => -1;
        AskYesNo = (_, _) => false;

        // Tools.
        OpenMapProject = folder => MapProject.Open(folder, layout.InstallRoot);
        CreateExports = project => MapExports.CreateDefault(project, layout, this.dataRoot);
        SaveMap = project => { project.Save(); return true; };
        CheckPack = (archive, inputs, cancellation) => new BridgeClient(layout).CheckPackAsync(
            archive, inputs.RuntimeExecutable, inputs.StockRoot, cancellation);
        ResolveInputsAndLibrary = () => CampaignExports.ResolveInputsAndLibrary(
            this.resolveInputs, this.dataRoot);
        ListMaps = (inputs, modsRoot, cancellation) => new CampaignBridge(layout).ListMapsAsync(
            inputs.RuntimeExecutable, inputs.StockRoot, modsRoot, cancellation);
        InstallOnly = (run, progress, log, cancellation) =>
            new InstallAndTest(layout, this.dataRoot, new BridgeClient(layout),
                loadInputs: () => installInputs ?? this.resolveInputs())
                .InstallOnlyAsync(run, progress, log, cancellation);
    }

    // The dialogs the flow asks through. Checks replace them with answers.
    public Func<string, string?> PickMapProjectFolder { get; set; }
    public Func<string, string?> PickExportedPack { get; set; }
    public Func<string, string, IReadOnlyList<string>, int> AskChoice { get; set; }
    public Func<string, string, bool> AskYesNo { get; set; }

    // The tools the flow runs. Checks replace them with fakes.
    public Func<string, MapProject> OpenMapProject { get; set; }
    public Func<MapProject, MapExports> CreateExports { get; set; }
    public Func<MapProject, bool> SaveMap { get; set; }
    public Func<string, LauncherInputs, CancellationToken, Task> CheckPack { get; set; }
    public Func<(LauncherInputs Inputs, string ModsRoot)> ResolveInputsAndLibrary { get; set; }
    public Func<LauncherInputs, string, CancellationToken, Task<CampaignMapLibrary>> ListMaps { get; set; }
    public Func<ExportRun, IProgress<PackInstallProgress>?, Action<string>?, CancellationToken,
        Task<InstallAndTestResult>> InstallOnly { get; set; }

    /// <summary>
    /// Runs the whole flow for one campaign project. <paramref name="stillCurrent"/> says whether
    /// that project is still the open one; the mission is written only while it is.
    /// </summary>
    public async Task<CampaignMapImportResult> RunAsync(
        CampaignProject project,
        Func<bool> stillCurrent,
        CampaignMapImportUi? ui = null,
        CancellationToken cancellation = default)
    {
        ArgumentNullException.ThrowIfNull(project);
        ArgumentNullException.ThrowIfNull(stillCurrent);
        ui ??= new CampaignMapImportUi(null, null, null, null);
        var details = new List<string>();
        var technical = new List<string>();

        // Step 1: the map project folder, its check, and what the reply leaves out of the game.
        var folder = PickMapProjectFolder("Choose a map project folder to add as a mission");
        if (folder is null)
            return Stopped("Cancelled: no map project folder was chosen.", details, technical);
        cancellation.ThrowIfCancellationRequested();
        var mapProject = await Task.Run(() => OpenMapProject(folder), cancellation);
        MapExports? exports = null;
        // Assigned inside the flow; the cancel handler below needs them, so they live here.
        LauncherInputs inputs = null!;
        string modsRoot = null!;
        PackArchiveManifest manifest = null!;

        // The installation can't be undone, so it is reported even when the map list can't be read
        // any more. Null maps leave the section's own list as it is.
        async Task<CampaignMapImportResult> InstalledNotAddedAsync(
            string reason, CampaignMapLibrary? refreshed = null)
        {
            try
            {
                refreshed ??= await Task.Run(() => ListMaps(
                    inputs, modsRoot, CancellationToken.None), CancellationToken.None);
            }
            catch (Exception error)
            {
                details.Add("The list of installed maps could not be refreshed: " + error.Message);
                technical.Add(error.ToString());
            }
            return new CampaignMapImportResult(null,
                $"Pack '{manifest.Id}' installed, not added: {reason}",
                details, technical, refreshed, InstalledNotAdded: true);
        }

        try
        {
            exports = CreateExports(mapProject);
            if (!stillCurrent())
                return Stopped("The campaign project was closed or replaced; nothing was added.",
                    details, technical);
            if (mapProject.IsDirty)
            {
                // Opening repaired duplicate or empty object ids in memory; write that repair
                // to disk only after asking, with the repairs listed.
                bool save = AskYesNo("Save the map project first?",
                    "Opening the map project renamed objects with duplicate or empty ids:\n"
                    + string.Join("\n", mapProject.OpeningNotes)
                    + "\n\nSave the map project with these changes before checking it?");
                if (!save)
                    return Stopped(
                        "Stopped: the map project was not saved, so nothing was checked.",
                        details, technical);
                if (!await Task.Run(() => SaveMap(mapProject), cancellation))
                    return Stopped("The map project could not be saved, so nothing was checked.",
                        details, technical);
            }
            ui.Status?.Invoke("Checking the map project…");
            var check = await Task.Run(() => exports.CheckAsync(cancellation), cancellation);
            cancellation.ThrowIfCancellationRequested();
            if (!stillCurrent())
                return Stopped("The campaign project was closed or replaced; nothing was added.",
                    details, technical);

            foreach (var problem in check.Problems)
                details.Add(ProblemLine(problem));
            if (check.NotInGame.Count > 0)
                details.Add("Saved, but not used in the game yet: " + string.Join(", ",
                    check.NotInGame.Select(field => MapSupport.NameOf(field.Field)).Distinct()) + ".");

            var blocking = check.Problems.Where(problem => !problem.Skippable).ToList();
            if (blocking.Count > 0)
                return Stopped(
                    $"The map project has {blocking.Count} problem(s) that can't be left out; "
                    + "fix them in the map project and try again.", details, technical);

            bool skipUnsupported = false;
            if (check.Problems.Count > 0)
            {
                var listed = string.Join("\n", check.Problems.Select(ProblemLine));
                bool leaveOut = AskYesNo("Leave out what the game can't use?",
                    $"The game can't use {check.Problems.Count} thing(s) in this map yet:\n{listed}"
                    + "\n\nLeave them out of the pack? The map project keeps them.");
                if (!leaveOut)
                    return Stopped("Stopped: the unsupported objects were not left out.",
                        details, technical);
                skipUnsupported = true;
            }

            (inputs, modsRoot) = ResolveInputsAndLibrary();
            installInputs = inputs;
            cancellation.ThrowIfCancellationRequested();

            // Step 2: build the project now, or use a pack that was already exported.
            int source = AskChoice("Add a mission from a map project",
                "Build the map as it is now, or use a pack you exported earlier. "
                + "Changes made since that export are then missing.",
                ["Build the map project now", "Use a pack that was already exported"]);
            if (source < 0)
                return Stopped("Cancelled: no pack source was chosen.", details, technical);
            cancellation.ThrowIfCancellationRequested();

            ExportRun run;
            if (source == 0)
            {
                // Step 3: the build itself; MapExports builds into the map project's own
                // build folder, checks the pack with the game and hashes it.
                ui.Status?.Invoke("Building the map pack…");
                var export = await Task.Run(
                    () => exports!.ExportAsync(skipUnsupported, ui.BuildProgress, cancellation),
                    cancellation);
                cancellation.ThrowIfCancellationRequested();
                if (!string.Equals(export.Build.PackId, check.PackId, StringComparison.Ordinal))
                    throw new InvalidDataException(
                        "The built pack's id differs from the map project's pack id.");
                run = export.Run;
                // Read the manifest and hash the archive from one open file, so the archive
                // cannot be swapped between them.
                var (builtManifest, builtHash) = await Task.Run(
                    () => ReadPackManifestAndHash(run.Archive), cancellation);
                if (!string.Equals(builtHash, run.Sha256, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException("The built pack changed after it was exported.");
                if (!string.Equals(builtManifest.Id, check.PackId, StringComparison.Ordinal))
                    throw new InvalidDataException(
                        "The built pack's id differs from the map project's pack id.");
                manifest = builtManifest;
            }
            else
            {
                var file = PickExportedPack("Choose an exported .mw3pack of this map project");
                if (file is null)
                    return Stopped("Cancelled: no exported pack was chosen.", details, technical);
                if (!Path.IsPathFullyQualified(file)
                    || !Path.GetExtension(file).Equals(".mw3pack", StringComparison.OrdinalIgnoreCase))
                    return Stopped($"'{file}' is not an .mw3pack archive.", details, technical);
                cancellation.ThrowIfCancellationRequested();
                var full = Path.GetFullPath(file);
                // Manifest and hash come from one open file, so the pack cannot change between
                // them; the re-hash after the game's check catches a swap during the check.
                var (packManifest, preHash) = await Task.Run(
                    () => ReadPackManifestAndHash(full), cancellation);
                if (!string.Equals(packManifest.Id, check.PackId, StringComparison.Ordinal))
                    return Stopped(
                        $"The pack '{Path.GetFileName(file)}' holds pack id '{packManifest.Id}', which "
                        + $"is not this map project's pack id '{check.PackId}'.", details, technical);
                // The exported pack must pass the game's own check and is hashed for the install.
                ui.Status?.Invoke("Checking the pack with the game…");
                await Task.Run(() => CheckPack(full, inputs, cancellation), cancellation);
                var postHash = await Task.Run(() => PackExports.HashArchive(full), cancellation);
                if (!string.Equals(postHash, preHash, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException(
                        "The pack changed after its manifest was read; choose the pack file again.");
                run = new ExportRun(Path.GetDirectoryName(full)!, full, postHash);
                manifest = packManifest;
            }

            // Step 4: install the archive into the Studio's pack library, without the game.
            bool installed = false;
            bool installAttempted = false;
            try
            {
                ui.Status?.Invoke("Reading the installed map packs…");
                var before = await Task.Run(
                    () => ListMaps(inputs, modsRoot, cancellation), cancellation);
                var installedBefore = before.Packs.FirstOrDefault(
                    pack => string.Equals(pack.Id, manifest.Id, StringComparison.Ordinal));

                // A damaged installation does not count as "the same bytes": it must be
                // replaced, not skipped.
                bool sameBytes = installedBefore is { Usable: true }
                    && IsSamePack(installedBefore, manifest);
                if (sameBytes)
                {
                    details.Add($"Pack '{manifest.Id}' version {manifest.Version} is already "
                        + "installed with the same bytes; the install was skipped.");
                }
                else
                {
                    string question = $"Install pack '{manifest.Id}' version {manifest.Version} "
                        + "into the Studio's pack library? The game is not started.";
                    if (installedBefore is not null)
                        question += $" It replaces the installed version {installedBefore.Version}.";
                    if (!AskYesNo("Install the map pack", question))
                        return Stopped("Not installed: nothing was changed.", details, technical);
                    cancellation.ThrowIfCancellationRequested();
                    if (!stillCurrent())
                        return Stopped(
                            "The campaign project was closed or replaced; nothing was added.",
                            details, technical);

                    ui.Status?.Invoke("Installing the map pack…");
                    installAttempted = true;
                    var installResult = await Task.Run(
                        () => InstallOnly(run, ui.InstallProgress, ui.InstallLog, cancellation),
                        cancellation);
                    installed = true;
                    details.Add(installResult.Message);
                    technical.Add(InstallAndTest.InstalledDetails(installResult.InstalledPack));
                    foreach (var warning in installResult.Warnings)
                        details.Add(warning.EntryId + ": " + warning.Reason);
                    if (installResult.Cancelled)
                        return await InstalledNotAddedAsync("the operation was cancelled.");
                }

                // Step 5: refresh the installed maps and pick a mission of the installed pack.
                ui.Status?.Invoke("Refreshing the installed maps…");
                var library = await Task.Run(
                    () => ListMaps(inputs, modsRoot, cancellation), cancellation);
                cancellation.ThrowIfCancellationRequested();
                if (!stillCurrent())
                    return Stopped("The campaign project was closed or replaced; nothing was added.",
                        details, technical, library);
                var pack = library.Packs.FirstOrDefault(
                    candidate => string.Equals(candidate.Id, manifest.Id, StringComparison.Ordinal));
                if (pack is null)
                    return Stopped(
                        $"Pack '{manifest.Id}' is not listed as an installed map pack after the "
                        + "install; nothing was added.", details, technical, library);
                if (!pack.Usable)
                    return Stopped(
                        $"The installed pack '{manifest.Id}' can't be used: "
                        + (string.IsNullOrWhiteSpace(pack.Problem) ? "no reason was given." : pack.Problem),
                        details, technical, library);
                // Another program may have replaced the pack since: its missions were not approved.
                if (!IsSamePack(pack, manifest))
                    return Stopped(
                        $"The installed pack '{manifest.Id}' is not the one this import approved; "
                        + "it was replaced meanwhile. Nothing was added; try again.",
                        details, technical, library);
                if (pack.Missions.Count == 0)
                    return Stopped($"The installed pack '{manifest.Id}' lists no mission to add.",
                        details, technical, library);

                CampaignMapMission mission;
                if (pack.Missions.Count == 1)
                {
                    mission = pack.Missions[0];
                }
                else
                {
                    int choice = AskChoice($"Choose the mission of '{manifest.Id}' to add",
                        "The pack has more than one mission.",
                        pack.Missions.Select(CampaignProject.PlainMissionListText).ToList());
                    if (choice < 0 || choice >= pack.Missions.Count)
                    {
                        if (installed)
                            return await InstalledNotAddedAsync("no mission was chosen.", library);
                        return Stopped(
                            "Cancelled: no mission was chosen.", details, technical, library);
                    }
                    mission = pack.Missions[choice];
                }

                // Step 6: add the mission exactly as "Add mission" does — the installed pack's own
                // id, version and fingerprint — but only while its project is still the open one.
                if (!stillCurrent())
                    return Stopped("The campaign project was closed or replaced; nothing was added.",
                        details, technical, library);
                cancellation.ThrowIfCancellationRequested();
                var entry = project.AddMission(mission);
                return new CampaignMapImportResult(entry,
                    $"Added mission {entry.MissionId}: {entry.World} {entry.MissionNumber} "
                    + $"from pack '{mission.Map.Id}' version {mission.Map.Version}.",
                    details, technical, library, InstalledNotAdded: false);
            }
            catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
            {
                // Without an install attempt there is nothing to probe for: a plain cancel.
                if (!installed && !installAttempted) throw;
                if (manifest is null) throw;
                // The cancel may have raced the installer's transaction, which cannot be
                // undone once it is writing: ask the library before deciding it did nothing.
                if (installed)
                    return await InstalledNotAddedAsync("the operation was cancelled.");
                var probe = await Task.Run(
                    () => ListMaps(inputs, modsRoot, CancellationToken.None), CancellationToken.None);
                // Only an unusable or different pack is ever installed over, so a usable match was
                // put there by this install. A damaged match is the old one.
                bool landed = probe.Packs.Any(
                    candidate => candidate.Usable && IsSamePack(candidate, manifest));
                if (!landed) throw;
                return await InstalledNotAddedAsync("the operation was cancelled.", probe);
            }
            catch (Exception error) when (installed)
            {
                technical.Add(error.ToString());
                return await InstalledNotAddedAsync(error.Message);
            }
        }
        finally
        {
            installInputs = null;
            // MapExports subscribes to its project; let go of it on every path.
            exports?.Close();
        }
    }

    private static bool IsSamePack(CampaignMap pack, PackArchiveManifest manifest) =>
        string.Equals(pack.Id, manifest.Id, StringComparison.Ordinal)
        && string.Equals(pack.Version, manifest.Version, StringComparison.Ordinal)
        && string.Equals(
            pack.Fingerprint, manifest.Fingerprint, StringComparison.OrdinalIgnoreCase);

    private static CampaignMapImportResult Stopped(
        string status, List<string> details, List<string>? technical = null,
        CampaignMapLibrary? refreshedMaps = null) =>
        new(null, status, details.ToArray(), (technical ?? new List<string>()).ToArray(),
            refreshedMaps, InstalledNotAdded: false);

    private static string ProblemLine(MapProblem problem) =>
        problem.ObjectId is { Length: > 0 } id
            ? $"{problem.Message} (object {id})"
            : problem.Message;

    /// <summary>
    /// Reads a .mw3pack's pack.json: its id, its version, and the fingerprint the campaign-maps
    /// reply reports for the installed copy (the SHA-256 of the manifest bytes).
    /// </summary>
    public static PackArchiveManifest ReadPackManifest(string archive) =>
        ReadPackManifestAndHash(archive).Manifest;

    /// <summary>
    /// Reads a .mw3pack's pack.json and hashes the whole archive from one open file, so the
    /// archive cannot be swapped between the manifest read and the hash.
    /// </summary>
    /// <param name="betweenReads">Checks try to replace the archive here.</param>
    public static (PackArchiveManifest Manifest, string Sha256) ReadPackManifestAndHash(
        string archive, Action? betweenReads = null)
    {
        if (!Path.IsPathFullyQualified(archive)
            || !Path.GetExtension(archive).Equals(".mw3pack", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException($"'{archive}' is not an absolute .mw3pack archive path.");
        ExportSource.RequireUnlinkedPath(archive);
        using var stream = new FileStream(archive, FileMode.Open, FileAccess.Read, FileShare.Read);
        // Hash first, then rewind and read the manifest: both come from the same open file.
        var sha256 = Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
        betweenReads?.Invoke();
        stream.Position = 0;
        using var zip = new ZipArchive(stream, ZipArchiveMode.Read, leaveOpen: true);
        var bytes = ReadPackJsonBytes(zip, archive);
        var fingerprint = Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
        JsonNode? root;
        try
        {
            root = JsonNode.Parse(Encoding.UTF8.GetString(bytes).TrimStart('\uFEFF'));
        }
        catch (JsonException error)
        {
            throw new InvalidDataException(
                $"The pack.json in '{archive}' is malformed: {error.Message}", error);
        }
        var id = root?["id"] is JsonValue idValue && idValue.TryGetValue<string>(out var idText)
            ? idText
            : null;
        if (string.IsNullOrWhiteSpace(id))
            throw new InvalidDataException($"The pack.json in '{archive}' has no usable id.");
        var version = root?["version"] is JsonValue versionValue
            && versionValue.TryGetValue<string>(out var versionText)
                ? versionText
                : "";
        return (new PackArchiveManifest(id!, version ?? "", fingerprint), sha256);
    }

    private static byte[] ReadPackJsonBytes(ZipArchive zip, string archive)
    {
        var entry = zip.GetEntry("pack.json")
            ?? zip.Entries.FirstOrDefault(candidate =>
            {
                var name = candidate.FullName.Replace('\\', '/');
                return name.EndsWith("/pack.json", StringComparison.OrdinalIgnoreCase);
            });
        if (entry is null)
            throw new InvalidDataException($"'{archive}' contains no pack.json.");
        if (entry.Length > PackStorage.MaxJsonBytes)
            throw new InvalidDataException($"The pack.json in '{archive}' is too large.");
        using var entryStream = entry.Open();
        using var memory = new MemoryStream();
        var buffer = new byte[81920];
        int read;
        while ((read = entryStream.Read(buffer, 0, buffer.Length)) > 0)
        {
            if (memory.Length + read > PackStorage.MaxJsonBytes)
                throw new InvalidDataException($"The pack.json in '{archive}' is too large.");
            memory.Write(buffer, 0, read);
        }
        return memory.ToArray();
    }
}
