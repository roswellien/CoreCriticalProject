using System.IO;
using System.Security.Cryptography;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

public sealed record ExportRun(string Directory, string Archive, string Sha256,
    bool LocalModStudioDevelopment = false)
{
    internal DevelopmentBuild? Development { get; init; }
    public string? PreparationReportPath => Development?.Preparation.ReportPath;
    public string? PreparationReportSha256 => Development?.Preparation.ReportSha256;

    internal DevelopmentBuild RequireDevelopment(LauncherInputs inputs)
    {
        if (!LocalModStudioDevelopment || Development is null)
            throw new InvalidDataException("The development export has no checked preparation evidence. Export again in Mod Studio.");
        Development.RequireCurrent(inputs, this);
        return Development;
    }
}

/// <summary>
/// A verified build-only preparation report. It never asserts that an archive was built:
/// only PackExports can bind the preparation to this process's subsequent build and check.
/// </summary>
public sealed class DevelopmentPreparation
{
    internal DonorExportPreparation? Donor { get; set; }
    internal bool IsDonor => project.Fit is not null;
    private readonly MechProject project;
    private readonly string runtime;
    private readonly string stock;
    private readonly string[] extraInputs;
    private readonly Dictionary<string, ExportSource.SourceEntry> inputFiles;
    internal Dictionary<string, ExportSource.SourceEntry> SourceInventory { get; }
    public string ReportPath { get; }
    public string ReportSha256 { get; }
    public string Directory => Path.GetDirectoryName(ReportPath)!;
    public string SourceDirectory => Path.Combine(Directory, "source");
    internal string ProjectDirectory => project.Folder;

    private DevelopmentPreparation(MechProject project, string reportPath, string reportSha256,
        LauncherInputs inputs, string[] extraInputs, Dictionary<string, ExportSource.SourceEntry> files,
        Dictionary<string, ExportSource.SourceEntry> sourceInventory)
    {
        this.project = project;
        ReportPath = reportPath;
        ReportSha256 = reportSha256;
        runtime = FullPath(inputs.RuntimeExecutable);
        stock = FullPath(inputs.StockRoot);
        this.extraInputs = extraInputs;
        inputFiles = files;
        SourceInventory = sourceInventory;
    }

    /// <summary>
    /// The preparation adapter supplies its independently known input list, not a list
    /// selected by the report. Runtime, stock executable and project documents are mandatory.
    /// </summary>
    public static DevelopmentPreparation ReadVerified(MechProject project, string reportPath,
        string reportSha256, LauncherInputs inputs, IReadOnlyList<string> preparationInputs)
    {
        DonorImportFeature.RequireEnabled();
        project.RequireActive();
        reportPath = FullPath(reportPath);
        if (!PackLibrary.IsAtOrInside(reportPath, Path.Combine(project.Folder, "build")))
            throw new InvalidDataException("The preparation report must belong to this project's build directory.");
        ExportSource.RequireUnlinkedPath(reportPath);
        byte[] reportBytes;
        using (var report = new FileStream(reportPath, FileMode.Open, FileAccess.Read, FileShare.Read))
        {
            if (report.Length > PackStorage.MaxJsonBytes)
                throw new InvalidDataException("The preparation report is too large.");
            reportBytes = new byte[(int)report.Length];
            report.ReadExactly(reportBytes);
        }
        if (!Convert.ToHexString(SHA256.HashData(reportBytes)).Equals(reportSha256, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The preparation report changed.");
        var root = JsonFieldWriter.Parse(reportBytes, "development preparation").Model;
        RequireFields(root, "version", "engine_mode", "project_root", "runtime_path", "stock_root", "source_files", "input_files");
        if (root["version"] is not JsonValue version || !version.TryGetValue<int>(out var number) || number != 1
            || Text(root["engine_mode"]) != "development"
            || !SamePath(Text(root["project_root"]), project.Folder)
            || !SamePath(Text(root["runtime_path"]), inputs.RuntimeExecutable)
            || !SamePath(Text(root["stock_root"]), inputs.StockRoot))
            throw new InvalidDataException("The report is not a development preparation for this project, runtime and stock.");
        var source = ReadEntries(root["source_files"], absolute: false);
        var files = ReadEntries(root["input_files"], absolute: true);
        var additional = preparationInputs.Select(FullPath).Distinct(StringComparer.OrdinalIgnoreCase).ToArray();
        var result = new DevelopmentPreparation(project, reportPath, reportSha256.ToLowerInvariant(), inputs,
            additional, files, source);
        result.RequireCurrent(inputs);
        return result;
    }

    internal void RequireCurrent(LauncherInputs inputs)
    {
        DonorImportFeature.RequireEnabled();
        project.RequireActive();
        if (project.IsDirty) throw new InvalidDataException("Save the project and prepare the export again before using a development pack.");
        if (!SamePath(runtime, inputs.RuntimeExecutable) || !SamePath(stock, inputs.StockRoot)
            || new FileInfo(ReportPath).Length > PackStorage.MaxJsonBytes
            || !HashFile(ReportPath).Equals(ReportSha256, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The development preparation report or selected inputs changed.");
        var required = RequiredInputs(project.Folder, inputs, extraInputs);
        if (required.Count != inputFiles.Count || required.Any(path => !inputFiles.ContainsKey(path)))
            throw new InvalidDataException("The preparation report does not cover the current project and preparation inputs.");
        foreach (var (path, expected) in inputFiles)
        {
            ExportSource.RequireUnlinkedPath(path);
            using var file = File.OpenRead(path);
            if (file.Length != expected.Bytes || Convert.ToHexString(SHA256.HashData(file)) != expected.Sha256)
                throw new InvalidDataException("A development preparation input changed: " + path);
        }
        ExportSource.RequireSameInventory(SourceInventory, ExportSource.Inventory(SourceDirectory, 10000, PackStorage.MaxExpandedBytes),
            "The prepared source changed. Prepare and export again.");
        Donor?.RequireCurrent(inputs);
    }

    private static HashSet<string> RequiredInputs(string projectRoot, LauncherInputs inputs, IEnumerable<string> additional)
    {
        var paths = new HashSet<string>(additional, StringComparer.OrdinalIgnoreCase)
        {
            FullPath(inputs.RuntimeExecutable),
            FullPath(GameValidator.FindExecutableInDirectory(inputs.StockRoot)
                ?? throw new InvalidDataException("The prepared stock executable is missing."))
        };
        foreach (var name in new[] { "project.json", "studio.json", "fit.json", "loadout.json", "normal-maps.json" })
        {
            var path = Path.Combine(projectRoot, name);
            if (File.Exists(path)) paths.Add(FullPath(path));
        }
        return paths;
    }

    private static Dictionary<string, ExportSource.SourceEntry> ReadEntries(JsonNode? node, bool absolute)
    {
        if (node is not JsonObject table || table.Count == 0 || table.Count > 10000)
            throw new InvalidDataException("A preparation inventory is missing or too large.");
        var result = new Dictionary<string, ExportSource.SourceEntry>(StringComparer.Ordinal);
        var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        long total = 0;
        foreach (var (name, value) in table)
        {
            var path = name;
            if (absolute) path = FullPath(path);
            else { PackStorage.ValidatePath(path); path = path.Replace('/', Path.DirectorySeparatorChar); }
            if (!names.Add(path) || value is not JsonObject entry)
                throw new InvalidDataException("A preparation inventory contains aliased or malformed paths.");
            RequireFields(entry, "directory", "bytes", "sha256");
            if (entry["directory"] is not JsonValue directoryValue || !directoryValue.TryGetValue<bool>(out var directory)
                || entry["bytes"] is not JsonValue sizeValue || !sizeValue.TryGetValue<long>(out var bytes)
                || bytes < 0 || bytes > PackStorage.MaxExpandedBytes - total)
                throw new InvalidDataException("A preparation inventory has invalid sizes or types.");
            var sha = Text(entry["sha256"]);
            if (absolute && directory || directory && (bytes != 0 || sha != "")
                || !directory && (sha is null || sha.Length != 64 || sha.Any(c => !Uri.IsHexDigit(c))))
                throw new InvalidDataException("A preparation inventory has an invalid file digest.");
            total += bytes;
            result.Add(path, new ExportSource.SourceEntry(directory, bytes, sha!.ToUpperInvariant()));
        }
        return result;
    }

    private static void RequireFields(JsonObject value, params string[] fields)
    {
        if (value.Count != fields.Length || value.Any(item => !fields.Contains(item.Key)))
            throw new InvalidDataException("The preparation report contains missing or unknown fields.");
    }

    private static string? Text(JsonNode? value) => value is JsonValue scalar
        && scalar.TryGetValue<string>(out var text) ? text : null;
    private static bool SamePath(string? first, string second) => first is not null
        && FullPath(first).Equals(FullPath(second), StringComparison.OrdinalIgnoreCase);
    private static string FullPath(string path)
    {
        PackLibrary.RequireOrdinaryPath(path);
        if (!Path.IsPathFullyQualified(path)) throw new InvalidDataException("Preparation paths must be absolute local paths.");
        return Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
    }
    internal static string HashFile(string path)
    {
        ExportSource.RequireUnlinkedPath(path);
        using var file = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(file));
    }
}

/// <summary>Process-owned proof of the archive produced by one qualified build.</summary>
internal sealed class DevelopmentBuild(PackExports owner, DevelopmentPreparation preparation,
    string directory, string source, string archive, string sha256)
{
    internal DevelopmentPreparation Preparation { get; } = preparation;
    internal string Archive => archive;
    internal void RequireCurrent(LauncherInputs inputs, ExportRun? export = null)
    {
        if (export is not null && (!ReferenceEquals(owner.CheckedExport, export)
            || export.Archive != archive || export.Directory != directory || export.Sha256 != sha256))
            throw new InvalidDataException("This is not the current export built and checked by this Studio process.");
        Preparation.RequireCurrent(inputs);
        ExportSource.RequireSameInventory(Preparation.SourceInventory, ExportSource.Inventory(source, 10000, PackStorage.MaxExpandedBytes),
            "The staged development source changed.");
        if (PackExports.HashArchive(archive) != sha256)
            throw new InvalidDataException("The checked development archive changed.");
    }
}

/// <summary>Builds and checks fresh source; checked development success belongs only to this instance.</summary>
public sealed class PackExports
{
    private readonly ExportSource source;
    private readonly BridgeClient bridge;
    private readonly Func<LauncherInputs> resolveInputs;
    private readonly IDonorExportAcknowledgement? acknowledgement;
    public ExportRun? CheckedExport { get; private set; }

    public PackExports(ExportSource source, BridgeClient bridge, ModStudioLayout layout,
        string dataRoot, Func<LauncherInputs>? resolveInputs = null,
        IDonorExportAcknowledgement? acknowledgement = null)
    {
        this.source = source;
        this.bridge = bridge;
        this.resolveInputs = resolveInputs ?? (() => LauncherSettingsSnapshot.Resolve(layout, dataRoot));
        this.acknowledgement = acknowledgement;
    }

    public async Task<ExportRun> ExportAsync(CancellationToken cancellation = default,
        Action<string>? status = null, bool localModStudioDevelopment = false,
        DevelopmentPreparation? preparation = null)
    {
        CheckedExport = null;
        cancellation.ThrowIfCancellationRequested();
        if (localModStudioDevelopment)
        {
            DonorImportFeature.RequireEnabled();
            if (preparation is null)
                throw new InvalidDataException("Development export requires a verified preparation report.");
        }
        else if (preparation is not null)
            throw new InvalidDataException("A development preparation cannot authorize an ordinary export.");
        var inputs = resolveInputs();
        cancellation.ThrowIfCancellationRequested();
        status?.Invoke("Preparing");
        if (source?.IsDonor == true && preparation is null)
        {
            var donor = await DonorExportPreparation.PrepareAsync(source.Project,
                source.Conversions, bridge, inputs, cancellation);
            preparation = donor.Development;
            localModStudioDevelopment = true;
        }
        if (preparation?.IsDonor == true)
        {
            if (preparation.Donor is not { } donor)
                throw new InvalidDataException("Donor export needs its complete verified artifact report.");
            if (acknowledgement is null)
                throw new InvalidDataException("Donor export requires the rights acknowledgement component. Install it before exporting.");
            if (!await acknowledgement.AcknowledgeAsync(donor, cancellation))
                throw new OperationCanceledException("Donor export acknowledgement cancelled.", cancellation);
            cancellation.ThrowIfCancellationRequested();
            preparation.RequireCurrent(inputs);
        }
        if (preparation is not null)
        {
            preparation.RequireCurrent(inputs);
            var staged = ExportSource.StagePreparedDevelopment(preparation, inputs, cancellation);
            cancellation.ThrowIfCancellationRequested();
            status?.Invoke("Building");
            // A fresh output directory makes a preexisting or copied archive response inadmissible.
            if (Path.Exists(staged.Output)) throw new InvalidDataException("Development build output already exists.");
            var archive = await bridge.BuildDevelopmentPackAsync(staged.Source, staged.Output, inputs, preparation, cancellation);
            var before = HashArchive(archive);
            var built = new DevelopmentBuild(this, preparation, staged.Directory, staged.Source, archive, before);
            cancellation.ThrowIfCancellationRequested();
            status?.Invoke("Checking");
            await bridge.CheckDevelopmentPackAsync(archive, inputs, built, cancellation);
            built.RequireCurrent(inputs);
            cancellation.ThrowIfCancellationRequested();
            CheckedExport = new ExportRun(staged.Directory, archive, before, true) { Development = built };
        }
        else
        {
            var authored = source ?? throw new InvalidDataException("Ordinary export requires an authored source.");
            var staged = authored.Stage(inputs.StockRoot);
            cancellation.ThrowIfCancellationRequested();
            status?.Invoke("Building");
            var archive = await bridge.BuildPackAsync(staged.Source, staged.Output,
                inputs.RuntimeExecutable, inputs.StockRoot, cancellation);
            cancellation.ThrowIfCancellationRequested();
            var before = HashArchive(archive);
            status?.Invoke("Checking");
            await bridge.CheckPackAsync(archive, inputs.RuntimeExecutable, inputs.StockRoot, cancellation);
            cancellation.ThrowIfCancellationRequested();
            if (HashArchive(archive) != before)
                throw new InvalidDataException("The exported archive changed during checking.");
            CheckedExport = new ExportRun(staged.Directory, archive, before);
        }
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
