using System.IO;
using System.Security.Cryptography;

namespace CoreCriticalModStudio.Core;

public sealed record ExportRun(string Directory, string Archive, string Sha256,
    bool LocalModStudioDevelopment = false);

/// <summary>
/// Builds and checks a fresh complete source snapshot. Pack runs, including failed or cancelled
/// runs, are retained for diagnosis and may be removed manually when no longer needed.
/// Checked success belongs only to this instance; reopening requires another export.
/// </summary>
public sealed class PackExports
{
    private readonly ExportSource source;
    private readonly BridgeClient bridge;
    private readonly Func<LauncherInputs> resolveInputs;

    public ExportRun? CheckedExport { get; private set; }

    public PackExports(ExportSource source, BridgeClient bridge, ModStudioLayout layout,
        string dataRoot, Func<LauncherInputs>? resolveInputs = null)
    {
        this.source = source;
        this.bridge = bridge;
        this.resolveInputs = resolveInputs ?? (() => LauncherSettingsSnapshot.Resolve(layout, dataRoot));
    }

    public async Task<ExportRun> ExportAsync(CancellationToken cancellation = default,
        Action<string>? status = null, bool localModStudioDevelopment = false)
    {
        CheckedExport = null;
        cancellation.ThrowIfCancellationRequested();
        if (localModStudioDevelopment)
        {
            // A local development export is a donor-import workflow: it exists only when this
            // Studio process was started with the donor import feature enabled.
            DonorImportFeature.RequireEnabled();
        }
        // Resolve both inputs before Stage can create a pack run.
        var inputs = resolveInputs();
        cancellation.ThrowIfCancellationRequested();
        status?.Invoke("Preparing");
        var staged = source.Stage(inputs.StockRoot);
        cancellation.ThrowIfCancellationRequested();
        status?.Invoke("Building");
        var archive = await bridge.BuildPackAsync(staged.Source, staged.Output,
            inputs.RuntimeExecutable, inputs.StockRoot, cancellation, localModStudioDevelopment);
        cancellation.ThrowIfCancellationRequested();
        var before = HashArchive(archive);
        status?.Invoke("Checking");
        await bridge.CheckPackAsync(archive, inputs.RuntimeExecutable, inputs.StockRoot, cancellation,
            localModStudioDevelopment);
        cancellation.ThrowIfCancellationRequested();
        if (HashArchive(archive) != before)
            throw new InvalidDataException("The exported archive changed during checking.");
        CheckedExport = new ExportRun(staged.Directory, archive, before, localModStudioDevelopment);
        return CheckedExport;
    }

    public static string HashArchive(string archive)
    {
        if (!Path.IsPathFullyQualified(archive)
            || !Path.GetExtension(archive).Equals(".mw3pack", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The checked pack must be an absolute .mw3pack path.");
        ExportSource.RequireUnlinkedPath(archive);
        using var file = File.OpenRead(archive);
        return Convert.ToHexString(SHA256.HashData(file)).ToLowerInvariant();
    }
}
