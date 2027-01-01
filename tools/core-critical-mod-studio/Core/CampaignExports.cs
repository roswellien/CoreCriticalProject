using System.Globalization;
using System.IO;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

public sealed record CampaignExport(
    ExportRun Run,
    string EntryId,
    IReadOnlyList<string> Notes);

/// <summary>
/// Builds and verifies a saved campaign project into a fresh timestamped build folder without
/// saving any authored files itself.
/// </summary>
public sealed class CampaignExports
{
    private readonly CampaignProject project;
    private readonly CampaignBridge bridge;
    private readonly string dataRoot;
    private readonly Func<LauncherInputs> resolveInputs;
    private readonly Func<DateTimeOffset> utcNow;

    public CampaignExport? CheckedExport { get; private set; }

    public CampaignExports(
        CampaignProject project,
        CampaignBridge bridge,
        ModStudioLayout layout,
        string dataRoot,
        Func<LauncherInputs>? resolveInputs = null,
        Func<DateTimeOffset>? utcNow = null)
    {
        this.project = project ?? throw new ArgumentNullException(nameof(project));
        this.bridge = bridge ?? throw new ArgumentNullException(nameof(bridge));
        ArgumentNullException.ThrowIfNull(layout);
        PackLibrary.RequireOrdinaryPath(dataRoot);
        if (!Path.IsPathFullyQualified(dataRoot))
            throw new ArgumentException(
                "The launcher data root must be an absolute path.", nameof(dataRoot));
        this.dataRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(dataRoot));
        PackLibrary.RequireOrdinaryPath(this.dataRoot);
        this.resolveInputs = resolveInputs
            ?? (() => LauncherSettingsSnapshot.Resolve(layout, this.dataRoot));
        this.utcNow = utcNow ?? (() => DateTimeOffset.UtcNow);
    }

    public void ClearCheckedExport() => CheckedExport = null;

    public static (LauncherInputs Inputs, string ModsRoot) ResolveInputsAndLibrary(
        Func<LauncherInputs> resolveInputs, string dataRoot)
    {
        ArgumentNullException.ThrowIfNull(resolveInputs);
        var inputs = resolveInputs();
        var (_, modsRoot) = InstallAndTest.ResolvePackLibrary(inputs.Settings, dataRoot);
        ExportSource.RequireUnlinkedPath(modsRoot, allowMissing: true);
        return (inputs, modsRoot);
    }

    public async Task<CampaignExport> ExportAsync(
        CancellationToken cancellation = default,
        Action<string>? status = null)
    {
        CheckedExport = null;
        cancellation.ThrowIfCancellationRequested();
        if (project.IsDirty)
            throw new InvalidOperationException("Save the campaign project before exporting.");
        project.RequireUnchangedOnDisk();

        var (inputs, modsRoot) = ResolveInputsAndLibrary(resolveInputs, dataRoot);
        cancellation.ThrowIfCancellationRequested();
        var stock = ValidateStockRoot(inputs.StockRoot);

        ExportSource.RequireUnlinkedPath(project.Folder);
        ExportSource.RequireUnlinkedPath(project.CampaignFilePath);
        var buildRoot = Path.Combine(project.Folder, "build");
        ExportSource.RequireUnlinkedPath(buildRoot, allowMissing: true);
        if (PackLibrary.IsAtOrInside(buildRoot, stock)
            || PackLibrary.IsAtOrInside(stock, buildRoot))
        {
            throw new IOException("The writable build root and stock installation overlap.");
        }

        var outputDirectory = CreateOutputDirectory(buildRoot);
        cancellation.ThrowIfCancellationRequested();

        status?.Invoke("Building");
        var built = await bridge.BuildAsync(
            project.CampaignFilePath,
            outputDirectory,
            inputs.RuntimeExecutable,
            stock,
            modsRoot,
            cancellation);
        cancellation.ThrowIfCancellationRequested();

        var before = PackExports.HashArchive(built.Archive);
        status?.Invoke("Checking");
        var checkedPack = await bridge.CheckAsync(
            built.Archive,
            inputs.RuntimeExecutable,
            stock,
            modsRoot,
            cancellation);
        cancellation.ThrowIfCancellationRequested();

        if (!string.Equals(checkedPack.EntryId, built.EntryId, StringComparison.Ordinal))
        {
            throw new InvalidDataException(
                "The exported campaign entry ID changed during checking.");
        }
        if (PackExports.HashArchive(built.Archive) != before)
            throw new InvalidDataException("The exported archive changed during checking.");

        CheckedExport = new CampaignExport(
            new ExportRun(outputDirectory, built.Archive, before),
            built.EntryId,
            built.Notes);
        return CheckedExport;
    }

    private static string ValidateStockRoot(string stockInstallRoot)
    {
        PackLibrary.RequireOrdinaryPath(stockInstallRoot);
        if (!Path.IsPathFullyQualified(stockInstallRoot))
            throw new ArgumentException(
                "The validated stock installation must be an absolute path.");
        var stock = Path.TrimEndingDirectorySeparator(Path.GetFullPath(stockInstallRoot));
        PackLibrary.RequireOrdinaryPath(stock);
        ExportSource.RequireUnlinkedPath(stock);
        if (!Directory.Exists(stock))
            throw new DirectoryNotFoundException(
                "The stock installation directory is unavailable.");
        return stock;
    }

    private string CreateOutputDirectory(string buildRoot)
    {
        Directory.CreateDirectory(buildRoot);
        ExportSource.RequireUnlinkedPath(buildRoot);

        var stamp = utcNow().ToUniversalTime()
            .ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture);
        var baseName = "campaign-" + stamp;

        using var pinnedBuild = ProjectFileAccess.PinDirectory(buildRoot);
        for (int suffix = 0; suffix < 1000; suffix++)
        {
            var name = suffix == 0 ? baseName : $"{baseName}-{suffix + 1}";
            var candidate = Path.Combine(buildRoot, name);
            ExportSource.RequireUnlinkedPath(candidate, allowMissing: true);
            if (Path.Exists(candidate))
                continue;
            try
            {
                using var created = ProjectFileAccess.CreateAndPinRelativeDirectory(
                    pinnedBuild, [name],
                    allowExistingIntermediate: false, allowExistingLeaf: false);
                return created.FullPath;
            }
            catch (IOException) when (Path.Exists(candidate))
            {
                continue;
            }
        }
        throw new IOException($"Could not allocate a fresh campaign export folder for {stamp}.");
    }
}
