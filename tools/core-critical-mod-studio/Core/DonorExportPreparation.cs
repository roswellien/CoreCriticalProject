using System.IO;
using System.Security.Cryptography;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>The owner-reviewed rights UI supplies this boundary. There is no default grant.</summary>
public interface IDonorExportAcknowledgement
{
    Task<bool> AcknowledgeAsync(DonorExportPreparation preparation, CancellationToken cancellation);
}

/// <summary>
/// Verifies the bridge's complete prepared source before passing it to the existing
/// process-owned development export. Reports cannot select executable or input paths.
/// </summary>
public sealed class DonorExportPreparation
{
    private readonly MechProject project;
    private readonly ConversionRuns conversions;
    private readonly ConversionRun conversion;
    private readonly LauncherInputs inputs;
    private readonly string toolsFolder;
    private readonly Dictionary<string, ExportSource.SourceEntry> originalInputs;
    private readonly string artifactReport;
    private readonly string artifactHash;
    private readonly string inventoryReport;
    private readonly string inventoryHash;
    public DevelopmentPreparation Development { get; }
    public string SourceDirectory => Development.SourceDirectory;
    public string ReportPath => artifactReport;

    private DonorExportPreparation(MechProject project, ConversionRuns conversions,
        ConversionRun conversion, LauncherInputs inputs, string toolsFolder,
        Dictionary<string, ExportSource.SourceEntry> originalInputs,
        string artifactReport, string artifactHash, string inventoryReport, string inventoryHash,
        DevelopmentPreparation development)
    {
        this.project = project;
        this.conversions = conversions;
        this.conversion = conversion;
        this.inputs = inputs;
        this.toolsFolder = toolsFolder;
        this.originalInputs = originalInputs;
        this.artifactReport = artifactReport;
        this.artifactHash = artifactHash;
        this.inventoryReport = inventoryReport;
        this.inventoryHash = inventoryHash;
        Development = development;
    }

    internal static async Task<DonorExportPreparation> PrepareAsync(MechProject project,
        ConversionRuns conversions, BridgeClient bridge, LauncherInputs inputs,
        CancellationToken cancellation)
    {
        DonorImportFeature.RequireEnabled();
        project.RequireActive();
        if (project.IsDirty) throw new InvalidDataException("Save the project before preparing donor export.");
        if (project.Fit?["accepted"] is not JsonObject accepted)
            throw new InvalidDataException("Confirm the fitted donor before export.");
        var machine = bridge.ResolveDonorInputs();
        RequireSameInputs(inputs, machine);
        var selected = conversions.RevalidateNewestSuccessful();
        var fit = project.Fit!;
        var summary = Resolve(project.Folder, Text(fit["stock_summary"]?["path"]));
        var summaryDocument = Read(summary);
        var definition = Resolve(Path.GetDirectoryName(summary)!, Text(summaryDocument["definition"]?["path"]));
        var run = Path.Combine(project.Folder, "build", "prepare-" + Guid.NewGuid().ToString("N"));
        ExportSource.RequireUnlinkedPath(run, allowMissing: true);
        if (Path.Exists(run)) throw new IOException("Preparation output already exists.");
        var requestPath = Path.Combine(project.Folder, "build", "prepare-request-" + Guid.NewGuid().ToString("N") + ".json");
        var request = new JsonObject
        {
            ["version"] = 1, ["project"] = Path.Combine(project.Folder, "project.json"),
            ["source"] = Directory.Exists(Path.Combine(project.Folder, "source")) ? Path.Combine(project.Folder, "source") : null,
            ["summary"] = summary, ["definition"] = definition,
            ["loadout"] = Path.Combine(project.Folder, "loadout.json"),
            ["settings"] = Path.Combine(project.Folder, "fit.json"),
            ["conversion"] = Path.Combine(selected.Directory, "report.json"),
            ["normal_recipe"] = Optional(project.Folder, "normal-maps.json"),
            ["markers"] = Optional(project.Folder, "markers.json"),
            ["engine_mode"] = "development", ["output"] = run
        };
        var independent = CollectInputs(project, selected, bridge.ToolsFolder, inputs);
        cancellation.ThrowIfCancellationRequested();
        Directory.CreateDirectory(Path.GetDirectoryName(requestPath)!);
        ExportSource.RequireUnlinkedPath(requestPath, allowMissing: true);
        ProjectFileAccess.WriteAtomically(requestPath,
            System.Text.Encoding.UTF8.GetBytes(request.ToJsonString()), null, expectExisting: false);
        var requestHash = DevelopmentPreparation.HashFile(requestPath);
        var result = await bridge.PrepareExportAsync(requestPath, cancellation: cancellation);
        cancellation.ThrowIfCancellationRequested();
        conversions.RevalidateSelected(selected);
        if (DevelopmentPreparation.HashFile(requestPath) != requestHash)
            throw new InvalidDataException("The preparation request changed while the bridge was running.");
        RequireSnapshot(independent);
        RequireFields(result, "ok", "prepared_source", "report", "inventory", "provenance");
        foreach (var (key, relative) in new[] { ("prepared_source", "source"),
                     ("report", "prepare-export-report.json"), ("inventory", "stock-inventory.json"),
                     ("provenance", "source/donor-provenance.json") })
            if (!SamePath(Text(result[key]), Path.Combine(run, relative)))
                throw new InvalidDataException("The bridge returned an unexpected preparation " + key + ".");
        var reportPath = Path.Combine(run, "prepare-export-report.json");
        var developmentPath = Path.Combine(run, "development-preparation.json");
        var development = DevelopmentPreparation.ReadVerified(project, developmentPath,
            DevelopmentPreparation.HashFile(developmentPath), inputs, independent.Keys.ToArray());
        var prepared = new DonorExportPreparation(project, conversions, selected, inputs, bridge.ToolsFolder, independent,
            reportPath, DevelopmentPreparation.HashFile(reportPath), Path.Combine(run, "stock-inventory.json"),
            DevelopmentPreparation.HashFile(Path.Combine(run, "stock-inventory.json")), development);
        prepared.RequireCurrent(inputs);
        development.Donor = prepared;
        return prepared;
    }

    internal void RequireCurrent(LauncherInputs current)
    {
        DonorImportFeature.RequireEnabled();
        project.RequireActive();
        if (project.IsDirty) throw new InvalidDataException("Save and prepare again after project edits.");
        RequireSameInputs(inputs, current);
        conversions.RevalidateSelected(conversion);
        ExportSource.RequireSameInventory(originalInputs,
            CollectInputs(project, conversion, toolsFolder, current),
            "The donor preparation input inventory changed. Prepare again.");
        if (DevelopmentPreparation.HashFile(artifactReport) != artifactHash
            || DevelopmentPreparation.HashFile(inventoryReport) != inventoryHash)
            throw new InvalidDataException("The donor preparation reports changed. Prepare again.");
        var report = Read(artifactReport);
        VerifyArtifacts(report, SourceDirectory, Path.GetDirectoryName(artifactReport)!);
        VerifyReportInputs(report);
    }

    internal static void VerifyArtifacts(JsonObject report, string source, string run)
    {
        RequireFields(report, "version", "run", "engine_mode", "prepared_source", "inventory", "provenance",
            "inputs", "runtime", "stock_inputs", "outputs", "tools", "warnings");
        if (report["version"]?.GetValue<int>() != 1 || Text(report["engine_mode"]) != "development"
            || Text(report["prepared_source"]) != "source" || Text(report["run"]) != Path.GetFileName(run)
            || report["outputs"] is not JsonObject outputs || outputs.Count is < 1 or > 4096)
            throw new InvalidDataException("Invalid donor artifact report.");
        var actual = ExportSource.Inventory(source, 10000, PackStorage.MaxExpandedBytes);
        var expected = new Dictionary<string, ExportSource.SourceEntry>(StringComparer.OrdinalIgnoreCase);
        foreach (var (_, value) in outputs)
        {
            if (value is not JsonObject entry) throw new InvalidDataException("Invalid prepared artifact record.");
            RequireFields(entry, "path", "role", "bytes", "sha256");
            string path = Text(entry["path"]);
            if (!path.StartsWith("source/", StringComparison.Ordinal))
                throw new InvalidDataException("Prepared artifact escapes source/.");
            string relative = path[7..];
            string expectedRole = ArtifactRole(relative);
            if (Text(entry["role"]) != expectedRole)
                throw new InvalidDataException("Invalid prepared role: " + relative);
            var full = Resolve(source, relative);
            long bytes = entry["bytes"]?.GetValue<long>() ?? -1;
            string hash = Text(entry["sha256"]);
            if (bytes < 0 || bytes > PackStorage.MaxExpandedBytes || hash.Length != 64
                || hash.Any(character => !Uri.IsHexDigit(character)) || !expected.TryAdd(relative.Replace('/', Path.DirectorySeparatorChar),
                    new ExportSource.SourceEntry(false, bytes, hash.ToUpperInvariant())))
                throw new InvalidDataException("Aliased or malformed donor artifact: " + relative);
        }
        var files = actual.Where(item => !item.Value.IsDirectory).ToArray();
        if (files.Length != expected.Count || files.Any(item => !expected.TryGetValue(item.Key, out var value) || value != item.Value))
            throw new InvalidDataException("Prepared roles, bytes or hashes do not match the complete source.");
        foreach (string required in new[] { "mech-source.json", "donor-provenance.json", "payload/pack.json", "payload/LICENSE.txt" })
            if (!expected.ContainsKey(required.Replace('/', Path.DirectorySeparatorChar)))
                throw new InvalidDataException("Missing prepared artifact " + required);
        VerifyRecord(run, report["inventory"], "stock-inventory.json");
        VerifyRecord(run, report["provenance"], "source/donor-provenance.json");
        var provenance = Read(Path.Combine(source, "donor-provenance.json"));
        RequireFields(provenance, "version", "identity", "inputs", "containers", "indices", "members",
            "outputs", "tools", "transformations", "licences", "omissions");
        if (provenance["version"]?.GetValue<int>() != 1 || provenance["outputs"] is not JsonObject provenanceOutputs
            || provenanceOutputs.Count != expected.Count - 1)
            throw new InvalidDataException("Provenance does not cover the prepared source.");
        var provenanceNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var (_, value) in provenanceOutputs)
        {
            if (value is not JsonObject entry) throw new InvalidDataException("Invalid provenance output.");
            RequireFields(entry, "path", "role", "bytes", "sha256");
            string relative = Text(entry["path"]);
            if (relative == "donor-provenance.json" || !provenanceNames.Add(relative)
                || Text(entry["role"]) != ArtifactRole(relative)
                || !expected.TryGetValue(relative.Replace('/', Path.DirectorySeparatorChar), out var recorded)
                || entry["bytes"]?.GetValue<long>() != recorded.Bytes
                || !Text(entry["sha256"]).Equals(recorded.Sha256, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Provenance output does not match its prepared artifact.");
        }
    }

    private void VerifyReportInputs(JsonObject report)
    {
        void VerifyKnown(JsonNode? node, string root, string? known = null)
        {
            if (node is not JsonObject item) throw new InvalidDataException("Missing donor input digest.");
            RequireFields(item, "path", "bytes", "sha256");
            string path = known ?? Resolve(root, Text(item["path"]));
            if (!originalInputs.TryGetValue(path, out var expected)
                || item["bytes"]?.GetValue<long>() != expected.Bytes
                || !Text(item["sha256"]).Equals(expected.Sha256, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Donor report input does not match the independently selected bytes.");
        }
        VerifyKnown(report["runtime"], "", inputs.RuntimeExecutable);
        if (report["inputs"] is not JsonObject projectInputs || report["stock_inputs"] is not JsonObject stockInputs)
            throw new InvalidDataException("Missing donor input inventories.");
        foreach (var table in new[] { projectInputs, stockInputs })
            if (table.Count > 4096 || table.Any(item => !DonorLoadout.IsStableId(JsonValue.Create(item.Key))))
                throw new InvalidDataException("Malformed donor input inventory identities.");
        var projectPaths = originalInputs.Keys.Where(path => PackLibrary.IsAtOrInside(path, project.Folder)).ToHashSet(StringComparer.OrdinalIgnoreCase);
        var recordedPaths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var (_, item) in projectInputs)
        {
            VerifyKnown(item, project.Folder);
            if (!recordedPaths.Add(Resolve(project.Folder, Text(item?["path"]))))
                throw new InvalidDataException("Aliased donor input inventory.");
        }
        if (!projectPaths.SetEquals(recordedPaths)) throw new InvalidDataException("Donor report omits project inputs.");
        recordedPaths.Clear();
        foreach (var (_, item) in stockInputs)
        {
            VerifyKnown(item, inputs.StockRoot);
            if (!recordedPaths.Add(Resolve(inputs.StockRoot, Text(item?["path"]))))
                throw new InvalidDataException("Aliased donor stock inventory.");
        }
        if (!recordedPaths.SetEquals(StockCandidates(inputs.StockRoot)))
            throw new InvalidDataException("Donor report omits stock candidates.");
    }

    internal static string ArtifactRole(string path)
    {
        PackStorage.ValidatePath(path);
        if (path == "mech-source.json") return "recipe";
        if (path == "donor-provenance.json") return "provenance";
        if (!path.StartsWith("payload/", StringComparison.Ordinal)) throw new InvalidDataException("Unexpected build-only metadata.");
        string name = Path.GetFileName(path);
        if (name.EndsWith("-report.json", StringComparison.Ordinal) || name is "cockpit-visual.json" or "stock-inventory.json")
            throw new InvalidDataException("Build-only metadata is forbidden in payload.");
        if (name == "pack.json") return "manifest";
        if (name == "LICENSE.txt") return "licence";
        if (path.StartsWith("payload/visuals/", StringComparison.Ordinal)) return Path.GetExtension(path) switch
        {
            ".bwmesh" => "hd-mesh", ".bwtex" => "hd-textures", ".bwnrm" => "hd-normals", ".json" => "hd-marks",
            _ => throw new InvalidDataException("Unknown prepared visual role.")
        };
        if (name == "materials.json") return "native-materials";
        if (path.Contains("/mechlib/", StringComparison.Ordinal) && name.EndsWith(".flt.json", StringComparison.Ordinal)) return "native-base";
        if (path.Contains("/motion/", StringComparison.Ordinal)) return "native-motion";
        if (path.Contains("/reader/dfn_", StringComparison.Ordinal) || path.Contains("/zbd/dfn_", StringComparison.Ordinal)) return "definition";
        if (name == "mod.txt") return "roster";
        if (name == "mech-stock-shares.json") return "stock-shares";
        if (path.Contains("/anim/", StringComparison.Ordinal)) return "own-effect";
        if (name == "named-overlays.json" || path.Contains("/images/", StringComparison.Ordinal) || path.Contains("/sounds/", StringComparison.Ordinal)) return "own-media";
        throw new InvalidDataException("Unknown prepared destination: " + path);
    }

    private static Dictionary<string, ExportSource.SourceEntry> CollectInputs(MechProject project,
        ConversionRun selected, string tools, LauncherInputs inputs)
    {
        var paths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        void Add(string path) { ExportSource.RequireUnlinkedPath(path); paths.Add(Path.GetFullPath(path)); }
        void Tree(string folder, Func<string, bool>? predicate = null)
        {
            foreach (var (name, entry) in ExportSource.Inventory(folder, 10000, PackStorage.MaxExpandedBytes))
                if (!entry.IsDirectory && (predicate is null || predicate(name))) Add(Path.Combine(folder, name));
        }
        foreach (string name in new[] { "project.json", "studio.json", "fit.json", "loadout.json", "normal-maps.json", "markers.json" })
            if (File.Exists(Path.Combine(project.Folder, name))) Add(Path.Combine(project.Folder, name));
        var fit = project.Fit!;
        string run = Resolve(project.Folder, Text(fit["accepted"]?["run"]));
        string imported = Resolve(project.Folder, Text(fit["donor_import"]?["path"]));
        string summary = Resolve(project.Folder, Text(fit["stock_summary"]?["path"]));
        foreach (var folder in new[] { run, Path.GetDirectoryName(imported)!, Path.GetDirectoryName(summary)! }) Tree(folder);
        if (Directory.Exists(Path.Combine(project.Folder, "source"))) Tree(Path.Combine(project.Folder, "source"));
        Add(Path.Combine(selected.Directory, "report.json"));
        foreach (var lod in selected.Report.Lods)
        {
            Add(Resolve(selected.Directory, lod.BwMesh.Path));
            Add(Resolve(selected.Directory, lod.BwTex.Path));
        }
        foreach (var (_, material) in project.Project["materials"]!.AsObject())
            if (material?["image"] is { } image) Add(Resolve(project.Folder, Text(image)));
        if (project.NormalMaps is { } normal)
            foreach (var (_, value) in normal)
                if (value is JsonObject entry && entry["file"] is { } file) Add(Resolve(project.Folder, Text(file)));
        var repository = Path.GetFullPath(Path.Combine(tools, "..", "..", ".."));
        Tree(tools, name => name.EndsWith(".py", StringComparison.Ordinal));
        Tree(Path.Combine(tools, "donor_data"), name => name.EndsWith(".json", StringComparison.Ordinal));
        Tree(Path.Combine(repository, "docs", "packs", "schemas"), name => name.EndsWith(".json", StringComparison.Ordinal));
        Tree(Path.Combine(repository, "tools", "packs"), name => name.EndsWith(".py", StringComparison.Ordinal));
        Add(Path.Combine(repository, "tools", "release", "donor-import-engine-gates.json"));
        Add(Path.Combine(repository, "LICENSE"));
        string normalHelper = Path.Combine(repository, "tools", "remaster-launcher", "normal_materials.py");
        if (File.Exists(normalHelper)) Add(normalHelper);
        Add(inputs.RuntimeExecutable);
        Add(GameValidator.FindExecutableInDirectory(inputs.StockRoot) ?? throw new InvalidDataException("Stock executable missing."));
        // This enumerates paths only. It mirrors the native collector's candidate
        // inventory; the report cannot choose a smaller set of stock inputs.
        foreach (var path in StockCandidates(inputs.StockRoot)) Add(path);
        return paths.ToDictionary(path => path, path =>
            new ExportSource.SourceEntry(false, new FileInfo(path).Length, DevelopmentPreparation.HashFile(path)), StringComparer.OrdinalIgnoreCase);
    }

    private static IEnumerable<string> StockCandidates(string stock)
    {
        string zbd = Directory.GetDirectories(stock).Single(path => Path.GetFileName(path).Equals("zbd", StringComparison.OrdinalIgnoreCase));
        string[] banks = ["reader.zbd", "motion.zbd", "mechlib.zbd", "rimage.zbd", "image.zbd", "sounds.zrd", "weapons.zrd", "soundsh.zbd", "soundsm.zbd", "soundsl.zbd"];
        foreach (var path in Directory.GetFiles(zbd))
            if (banks.Contains(Path.GetFileName(path).ToLowerInvariant())) yield return path;
        foreach (var folder in Directory.GetDirectories(zbd))
        {
            ExportSource.RequireUnlinkedPath(folder);
            var files = Directory.GetFiles(folder);
            var anim = files.SingleOrDefault(path => Path.GetFileName(path).Equals("anim.zbd", StringComparison.OrdinalIgnoreCase));
            if (anim is null) continue;
            yield return anim;
            yield return files.Single(path => Path.GetFileName(path).Equals("gamez.zbd", StringComparison.OrdinalIgnoreCase));
        }
        int count = 0;
        var remaining = new Stack<string>();
        remaining.Push(stock);
        while (remaining.TryPop(out var folder))
        {
            ExportSource.RequireUnlinkedPath(folder);
            foreach (var path in Directory.GetFileSystemEntries(folder))
            {
                if (++count > 65536) throw new InvalidDataException("Stock traversal entry limit exceeded.");
                ExportSource.RequireUnlinkedPath(path);
                if (Directory.Exists(path)) remaining.Push(path);
                else if (Path.GetExtension(path).Equals(".wav", StringComparison.OrdinalIgnoreCase)) yield return path;
            }
        }
    }

    private static void RequireSnapshot(Dictionary<string, ExportSource.SourceEntry> expected)
    {
        foreach (var (path, entry) in expected)
            if (new FileInfo(path).Length != entry.Bytes || DevelopmentPreparation.HashFile(path) != entry.Sha256)
                throw new InvalidDataException("A donor preparation input changed: " + Path.GetFileName(path));
    }

    private static void VerifyRecord(string root, JsonNode? value, string expectedPath)
    {
        if (value is not JsonObject entry) throw new InvalidDataException("Missing prepared report record.");
        RequireFields(entry, "path", "bytes", "sha256");
        string path = Resolve(root, Text(entry["path"]));
        if (Text(entry["path"]) != expectedPath || entry["bytes"]?.GetValue<long>() != new FileInfo(path).Length
            || !DevelopmentPreparation.HashFile(path).Equals(Text(entry["sha256"]), StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("Prepared metadata digest changed.");
    }

    internal static JsonObject Read(string path)
    {
        ExportSource.RequireUnlinkedPath(path);
        if (new FileInfo(path).Length > 16L * 1024 * 1024) throw new InvalidDataException("Donor report exceeds its size limit.");
        return JsonFieldWriter.Parse(File.ReadAllBytes(path), Path.GetFileName(path)).Model;
    }
    private static string? Optional(string root, string name) => File.Exists(Path.Combine(root, name)) ? Path.Combine(root, name) : null;
    private static string Resolve(string root, string relative) => DonorRunFiles.Resolve(root, relative);
    private static string Text(JsonNode? node) => node is JsonValue value && value.TryGetValue<string>(out var text)
        ? text : throw new InvalidDataException("Missing donor preparation text field.");
    private static void RequireFields(JsonObject value, params string[] fields)
    {
        if (value.Count != fields.Length || value.Any(item => !fields.Contains(item.Key)))
            throw new InvalidDataException("Donor preparation has missing or unknown fields.");
    }
    private static bool SamePath(string first, string second) => Path.GetFullPath(first).Equals(Path.GetFullPath(second), StringComparison.OrdinalIgnoreCase);
    private static void RequireSameInputs(LauncherInputs first, LauncherInputs second)
    {
        if (!SamePath(first.RuntimeExecutable, second.RuntimeExecutable) || !SamePath(first.StockRoot, second.StockRoot))
            throw new InvalidDataException("Launcher runtime or stock selection changed. Prepare again.");
    }
}
