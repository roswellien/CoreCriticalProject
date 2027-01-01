using System.IO;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>A checked map pack, with what the builder said about it.</summary>
public sealed record MapExport(ExportRun Run, MapBuildResult Build);

/// <summary>
/// Builds a saved map project into a new folder under "build", then lets the installed game check
/// the pack. Runs are kept, failed ones too, so that a problem can be looked into.
/// </summary>
public sealed class MapExports
{
    private readonly MapProject project;
    private readonly MapBridge bridge;
    private readonly Func<LauncherInputs> resolveInputs;
    private readonly Func<MapToolFolders> findFolders;
    private readonly Func<string, LauncherInputs, CancellationToken, Task> checkPack;
    private readonly Func<DateTimeOffset> utcNow;

    public MapExports(MapProject project, MapBridge bridge, Func<LauncherInputs> resolveInputs,
        Func<MapToolFolders> findFolders,
        Func<string, LauncherInputs, CancellationToken, Task> checkPack,
        Func<DateTimeOffset>? utcNow = null)
    {
        this.project = project;
        this.bridge = bridge;
        this.resolveInputs = resolveInputs;
        this.findFolders = findFolders;
        this.checkPack = checkPack;
        this.utcNow = utcNow ?? (() => DateTimeOffset.UtcNow);
        project.Changed += Forget;
    }

    /// <summary>The newest checked pack of the project as it is now, or null after any edit.</summary>
    public MapExport? Newest { get; private set; }

    public void Close() => project.Changed -= Forget;

    public void Forget() => Newest = null;

    /// <summary>
    /// The default exports for a map project: the real map bridge, the launcher's inputs and
    /// tool folders, and the game's own pack check. Both sections that export a map share this
    /// factory, so checks replace it in one place.
    /// </summary>
    public static MapExports CreateDefault(MapProject project, ModStudioLayout layout, string dataRoot)
    {
        ArgumentNullException.ThrowIfNull(project);
        ArgumentNullException.ThrowIfNull(layout);
        PackLibrary.RequireOrdinaryPath(dataRoot);
        if (!Path.IsPathFullyQualified(dataRoot))
            throw new ArgumentException(
                "The launcher data root must be an absolute path.", nameof(dataRoot));
        return new MapExports(project, new MapBridge(layout),
            () => LauncherSettingsSnapshot.Resolve(layout, dataRoot),
            // Read again for each export, because Mech3AX can be chosen while the map is open.
            () => MapTools.Find(
                new ModStudioSettings(), dataRoot, MapTools.CacheFolder, layout.InstallRoot),
            (archive, inputs, cancellation) => new BridgeClient(layout).CheckPackAsync(
                archive, inputs.RuntimeExecutable, inputs.StockRoot, cancellation));
    }

    /// <summary>What stops an export of the saved project, and what the game won't use.</summary>
    public Task<MapCheckResult> CheckAsync(CancellationToken cancellation = default)
    {
        RequireSaved();
        return bridge.CheckProjectAsync(project.Folder, cancellation);
    }

    /// <param name="skipUnsupported">
    /// Leaves out the objects the game can't use, in the pack only. The project keeps them.
    /// </param>
    public async Task<MapExport> ExportAsync(bool skipUnsupported, IProgress<string>? progress = null,
        CancellationToken cancellation = default)
    {
        Forget();
        RequireSaved();
        var inputs = resolveInputs();
        var folders = findFolders();
        var output = CreateOutputFolder(inputs.StockRoot);

        // An export reads the same prepared files as the map view, which may be missing or old.
        await bridge.PreparePreviewAsync(
            project.BaseOperation, folders, progress, cancellation);
        progress?.Report("Building the map pack…");
        var built = await bridge.BuildPackAsync(
            project.Folder, output, folders, skipUnsupported, cancellation);
        var hash = PackExports.HashArchive(built.Archive);
        if (!hash.Equals(built.Sha256, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The map pack changed after it was built.");

        progress?.Report("Checking the map pack with the game…");
        await checkPack(built.Archive, inputs, cancellation);
        if (PackExports.HashArchive(built.Archive) != hash)
            throw new InvalidDataException("The map pack changed while it was checked.");
        cancellation.ThrowIfCancellationRequested();
        // The pack holds the files on disk, so an edit made meanwhile makes it out of date.
        RequireSaved();
        return Newest = new MapExport(new ExportRun(output, built.Archive, hash), built);
    }

    private void RequireSaved()
    {
        if (project.IsDirty) throw new InvalidOperationException("Save the map before exporting it.");
        project.RequireUnchangedOnDisk();
    }

    private string CreateOutputFolder(string stockRoot)
    {
        ExportSource.RequireUnlinkedPath(project.Folder);
        var build = Path.Combine(project.Folder, "build");
        ExportSource.RequireUnlinkedPath(build, allowMissing: true);
        var stock = Path.TrimEndingDirectorySeparator(Path.GetFullPath(stockRoot));
        if (PackLibrary.IsAtOrInside(build, stock) || PackLibrary.IsAtOrInside(stock, build))
            throw new IOException("A map can't be exported into the original game's folder.");
        var output = Path.Combine(build, "pack-" + ConversionRuns.FormatTimestamp(utcNow()));
        if (Path.Exists(output))
            throw new IOException("An export has just started in the same second. Try again.");
        Directory.CreateDirectory(output);
        ExportSource.RequireUnlinkedPath(output);
        return output;
    }
}
