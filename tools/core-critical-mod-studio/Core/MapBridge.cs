using System.IO;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>The folders every map command that reads the game needs.</summary>
public sealed record MapToolFolders(string GameRoot, string Mech3Ax, string Cache);

public sealed record MapPreviewFiles(
    string Base, string TerrainFile, string ObjectsFile, string SceneryFile,
    string TextureFolder, IReadOnlyList<string> MissingTextures, string ReconFolder);

/// <summary>Something that stops an export. A skippable one can be left out instead.</summary>
public sealed record MapProblem(
    string Code, string Message, string Field, string? ObjectId, bool Skippable);

/// <summary>A part of the project that is saved but that the game doesn't use yet.</summary>
public sealed record MapUnusedField(string Field, int? Issue);

public sealed record MapPackMission(string World, int Number);

public sealed record MapCheckResult(
    string PackId, string Title, string Version, IReadOnlyList<MapPackMission> Missions,
    bool HasInstantAction, IReadOnlyList<MapProblem> Problems,
    IReadOnlyList<MapUnusedField> NotInGame);

public sealed record MapBuildResult(
    string Archive, string Sha256, string PackId, string Title, string Version,
    IReadOnlyList<MapPackMission> Missions, bool HasInstantAction,
    IReadOnlyList<MapProblem> LeftOut, IReadOnlyList<MapUnusedField> NotInGame);

/// <summary>A height change the builder can't make. The keys name its points.</summary>
public sealed record MapTerrainRefusal(string Message, IReadOnlyList<string> Keys);

/// <summary>
/// The bridge's check of one drop_config: its refusals, and the mass it weighed. Tons is null
/// when no loadout could be built, MaxTons when no mech is known.
/// </summary>
public sealed record MapLoadoutCheck(IReadOnlyList<string> Problems, double? Tons, double? MaxTons);

/// <param name="UnknownKeys">Saved heights that belong to no point of this base.</param>
public sealed record MapTerrainCheck(string TerrainFile, int ChangedPoints,
    IReadOnlyList<MapTerrainRefusal> Refused, IReadOnlyList<string> UnknownKeys);

/// <summary>Runs the map bridge commands and checks every reply field.</summary>
public sealed class MapBridge
{
    // The first preparation converts the game's files. Later ones only check their hashes.
    public static readonly TimeSpan PrepareTimeout = TimeSpan.FromMinutes(20);

    private readonly string bridgePath;
    private readonly BridgeClient client;

    public MapBridge(ModStudioLayout layout)
    {
        ArgumentNullException.ThrowIfNull(layout);
        bridgePath = layout.BridgePath;
        client = new BridgeClient(layout);
    }

    // Lets checks answer commands without Python or the game.
    public MapBridge(string bridgePath,
        Func<IReadOnlyList<string>, TimeSpan, CancellationToken, Task<JsonObject>> run)
    {
        this.bridgePath = bridgePath;
        client = new BridgeClient(bridgePath, run);
    }

    /// <summary>Prepares everything the map view shows, and an export of this base reads.</summary>
    public async Task<MapPreviewFiles> PreparePreviewAsync(string baseOperation,
        MapToolFolders folders, IProgress<string>? progress = null,
        CancellationToken cancellation = default)
    {
        progress?.Report("Preparing game data. The first time takes a few minutes…");
        var prepared = await SendAsync("map-prepare", ["--base", baseOperation], folders,
            PrepareTimeout, cancellation);
        RequireBase(prepared, baseOperation);
        var recon = prepared.Object("caches").PathInside(baseOperation + "_recon", folders.Cache);

        progress?.Report(LacksOriginalParts(folders.Cache, baseOperation)
            ? "Reading the map again, because Studio now shows the game's own buildings too. "
                + "This happens once for each base and can take a few minutes…"
            : "Reading the ground, buildings, objects and textures…");
        var extracted = await SendAsync("map-extract-assets", ["--base", baseOperation], folders,
            PrepareTimeout, cancellation);
        RequireBase(extracted, baseOperation);
        return new MapPreviewFiles(baseOperation,
            extracted.PathInside("terrain", folders.Cache),
            extracted.PathInside("objects", folders.Cache),
            extracted.PathInside("scenery", folders.Cache),
            extracted.PathInside("textures", folders.Cache),
            extracted.Texts("missing_textures"), recon);
    }

    // An earlier version prepared this base without the original map's buildings. Each version of
    // the prepared files has a folder of its own, and the map tools decide which one is used.
    private static bool LacksOriginalParts(string cacheFolder, string baseOperation)
    {
        var prepared = new DirectoryInfo(Path.Combine(cacheFolder, baseOperation + "_assets"));
        if (!prepared.Exists) return false;
        var versions = prepared.GetDirectories();
        return versions.Length > 0
            && !versions.Any(version => File.Exists(Path.Combine(version.FullName, "scenery.json")));
    }

    public async Task<MapCheckResult> CheckProjectAsync(
        string project, CancellationToken cancellation = default)
    {
        var reply = await SendAsync("map-check-project",
            ["--project", Path.GetFullPath(project)], folders: null,
            BridgeClient.CheckTimeout, cancellation);
        return new MapCheckResult(reply.Text("pack_id", allowEmpty: true),
            reply.Text("title", allowEmpty: true), reply.Text("version", allowEmpty: true),
            ReadMissions(reply), reply.Flag("instant_action"), ReadProblems(reply, "problems"),
            ReadUnusedFields(reply));
    }

    /// <summary>
    /// Tries the height changes of a saved project on the prepared ground of its base, and writes
    /// the ground an export would have into an existing folder.
    /// </summary>
    public async Task<MapTerrainCheck> CheckTerrainAsync(string project, string outputFolder,
        string cacheFolder, CancellationToken cancellation = default)
    {
        var output = Path.GetFullPath(outputFolder);
        var reply = await SendAsync("map-check-terrain",
            ["--project", Path.GetFullPath(project), "--output", output,
                "--cache-dir", Path.GetFullPath(cacheFolder)],
            folders: null, BridgeClient.CheckTimeout, cancellation);
        return new MapTerrainCheck(reply.PathInside("terrain", output),
            reply.WholeNumber("changed_points"),
            reply.Items("refused").Select(refusal => new MapTerrainRefusal(
                refusal.Text("message"), refusal.Texts("keys"))).ToList(),
            reply.Texts("unmatched"));
    }

    /// <summary>
    /// The lighting fields, their limits, and the presets for a base. This doesn't read the game.
    /// </summary>
    public async Task<MapLightingChoices> DescribeLightingAsync(
        string baseOperation, CancellationToken cancellation = default) =>
        MapLightingChoices.Read(await client.SendPackAsync(
            ["-I", "-B", bridgePath, "map-describe-lighting", "--base", baseOperation],
            BridgeClient.CheckTimeout, cancellation));

    /// <summary>What a map's drop loadout may use, from the prepared global reader cache.</summary>
    public async Task<MapLoadoutChoices> LoadoutChoicesAsync(
        MapToolFolders folders, CancellationToken cancellation = default)
    {
        var reply = await SendAsync("map-loadout-options", [], folders,
            BridgeClient.CheckTimeout, cancellation);
        // The choices come from the generation the map view prepared, inside the cache folder.
        reply.PathInside("cache", folders.Cache);
        return MapLoadoutChoices.Read(reply.Object("options"));
    }

    /// <summary>Checks one drop_config document, saved as a file, against the cache.</summary>
    public async Task<MapLoadoutCheck> CheckLoadoutAsync(
        string dropConfigFile, string cacheFolder, CancellationToken cancellation = default)
    {
        var reply = await SendAsync("map-check-loadout",
            ["--drop-config", Path.GetFullPath(dropConfigFile),
                "--cache-dir", Path.GetFullPath(cacheFolder)],
            folders: null, BridgeClient.CheckTimeout, cancellation);
        return new MapLoadoutCheck(reply.Texts("problems"),
            reply.OptionalNumber("tons"), reply.OptionalNumber("max_tons"));
    }

    /// <summary>Exports a saved project as an archive inside an existing folder.</summary>
    public async Task<MapBuildResult> BuildPackAsync(string project, string outputFolder,
        MapToolFolders folders, bool skipUnsupported, CancellationToken cancellation = default)
    {
        var output = Path.GetFullPath(outputFolder);
        var arguments = new List<string>
        {
            "--project", Path.GetFullPath(project), "--output", output
        };
        if (skipUnsupported) arguments.Add("--skip-unsupported");
        var reply = await SendAsync("map-build-pack", arguments, folders,
            BridgeClient.BuildTimeout, cancellation);
        var archive = reply.PathInside("archive", output);
        if (!Path.GetExtension(archive).Equals(".mw3pack", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The map-build-pack reply names a file that is no pack.");
        return new MapBuildResult(archive, reply.Text("sha256"), reply.Text("pack_id"),
            reply.Text("title"), reply.Text("version"), ReadMissions(reply),
            reply.Flag("instant_action"), ReadProblems(reply, "left_out"),
            ReadUnusedFields(reply));
    }

    private async Task<BridgeReply> SendAsync(string command, IReadOnlyList<string> options,
        MapToolFolders? folders, TimeSpan timeout, CancellationToken cancellation)
    {
        var arguments = new List<string> { "-I", "-B", bridgePath, command };
        arguments.AddRange(options);
        if (folders is not null)
        {
            arguments.AddRange(
            [
                "--game-root", Path.GetFullPath(folders.GameRoot),
                "--mech3ax-dir", Path.GetFullPath(folders.Mech3Ax),
                "--cache-dir", Path.GetFullPath(folders.Cache)
            ]);
        }
        return new BridgeReply(
            await client.SendPackAsync(arguments, timeout, cancellation), command);
    }

    private static void RequireBase(BridgeReply reply, string expected)
    {
        if (reply.Text("base") != expected)
            throw new InvalidDataException("The bridge prepared another base operation.");
    }

    private static List<MapPackMission> ReadMissions(BridgeReply reply) =>
        reply.Items("missions").Select(mission =>
            new MapPackMission(mission.Text("world", allowEmpty: true), mission.WholeNumber("number"))).ToList();

    private static List<MapProblem> ReadProblems(BridgeReply reply, string field) =>
        reply.Items(field).Select(problem => new MapProblem(problem.Text("code"),
            problem.Text("message"), problem.Text("field"), problem.OptionalText("asset_id"),
            problem.Flag("skippable"))).ToList();

    private static List<MapUnusedField> ReadUnusedFields(BridgeReply reply) =>
        reply.Items("not_in_game").Select(entry =>
            new MapUnusedField(entry.Text("field"), entry.OptionalWholeNumber("issue"))).ToList();
}
