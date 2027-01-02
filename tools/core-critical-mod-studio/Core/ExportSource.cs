using System.IO;
using System.Security.Cryptography;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

public sealed record StagedExportSource(
    string Directory,
    string Source,
    string Output,
    ConversionRun Conversion);

/// <summary>
/// Copies the entire authored source into a new pack run, then overlays only converted
/// mesh/texture roles. Failed runs stay available for diagnosis; authored files are never saved.
/// </summary>
public sealed class ExportSource
{
    private readonly MechProject project;
    private readonly ConversionRuns conversions;
    private readonly Func<DateTimeOffset> utcNow;
    private readonly Action<string, string> copyFile;
    internal bool IsDonor => project.Fit is not null;
    internal MechProject Project => project;
    internal ConversionRuns Conversions => conversions;

    public ExportSource(
        MechProject project,
        ConversionRuns conversions,
        Func<DateTimeOffset>? utcNow = null,
        Action<string, string>? copyFile = null)
    {
        this.project = project ?? throw new ArgumentNullException(nameof(project));
        this.conversions = conversions ?? throw new ArgumentNullException(nameof(conversions));
        this.utcNow = utcNow ?? (() => DateTimeOffset.UtcNow);
        this.copyFile = copyFile ?? ((source, destination) => File.Copy(source, destination));
    }

    internal sealed record PreparedStage(string Directory, string Source, string Output);

    internal static PreparedStage StagePreparedDevelopment(DevelopmentPreparation preparation, LauncherInputs inputs,
        CancellationToken cancellation = default, ProjectFileAccess.FileAccessHooks? hooks = null)
    {
        preparation.RequireCurrent(inputs);
        var run = Path.Combine(preparation.ProjectDirectory, "build", "pack-" + Guid.NewGuid().ToString("N"));
        RequireUnlinkedPath(run, allowMissing: true);
        if (Path.Exists(run)) throw new IOException("Pack output already exists.");
        if (PackLibrary.IsAtOrInside(run, inputs.StockRoot) || PackLibrary.IsAtOrInside(inputs.StockRoot, run))
            throw new IOException("The prepared build directory overlaps the stock installation.");
        var source = Path.Combine(run, "source");
        System.IO.Directory.CreateDirectory(source);
        using var pinnedStage = ProjectFileAccess.PinDirectory(source);
        foreach (var (relative, entry) in preparation.SourceInventory.OrderBy(item => item.Key, StringComparer.Ordinal))
        {
            cancellation.ThrowIfCancellationRequested();
            var original = Path.Combine(preparation.SourceDirectory, relative);
            var destination = Path.Combine(source, relative);
            RequireUnlinkedPath(original);
            RequireUnlinkedPath(destination, allowMissing: true);
            if (entry.IsDirectory) System.IO.Directory.CreateDirectory(destination);
            else
            {
                System.IO.Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
                if (preparation.IsDonor)
                {
                    if (entry.Bytes > 512L * 1024 * 1024)
                        throw new InvalidDataException("A donor artifact exceeds its per-file limit.");
                    using var pinnedInput = ProjectFileAccess.PinDirectory(Path.GetDirectoryName(original)!);
                    using var input = ProjectFileAccess.TryOpenRegularFileForRead(pinnedInput,
                        Path.GetFileName(original), relative, hooks)
                        ?? throw new IOException("The prepared input disappeared.");
                    var bytes = new byte[checked((int)entry.Bytes)];
                    using (var stream = new FileStream(input, FileAccess.Read))
                    {
                        stream.ReadExactly(bytes);
                        if (stream.ReadByte() != -1)
                            throw new InvalidDataException("The prepared artifact grew while copying.");
                    }
                    if (bytes.LongLength != entry.Bytes || Convert.ToHexString(SHA256.HashData(bytes)) != entry.Sha256)
                        throw new InvalidDataException("The prepared artifact changed while copying.");
                    using var pinnedOutput = ProjectFileAccess.PinDirectory(Path.GetDirectoryName(destination)!);
                    ProjectFileAccess.WriteAtomicallyInPinnedDirectory(pinnedOutput, Path.GetFileName(destination),
                        bytes, expectedContentMatcher: null, expectExisting: false, hooks);
                }
                else File.Copy(original, destination);
                RequireUnlinkedPath(destination);
            }
        }
        preparation.RequireCurrent(inputs);
        cancellation.ThrowIfCancellationRequested();
        RequireSameInventory(preparation.SourceInventory, Inventory(source, 10000, PackStorage.MaxExpandedBytes), "The prepared source copy changed during staging.");
        return new(run, source, Path.Combine(run, "output"));
    }

    public StagedExportSource Stage(string stockInstallRoot)
    {
        // A mech without a confirmed fit gets that message first, because it says what to do.
        project.RequireActive();
        if (IsDonor)
            throw new InvalidDataException("Donor export requires verified preparation before staging.");
        PackLibrary.RequireOrdinaryPath(stockInstallRoot);
        if (!Path.IsPathFullyQualified(stockInstallRoot))
            throw new ArgumentException("The validated stock installation must be an absolute path.");
        var stock = Path.TrimEndingDirectorySeparator(Path.GetFullPath(stockInstallRoot));
        PackLibrary.RequireOrdinaryPath(stock);
        RequireUnlinkedPath(stock);
        if (!System.IO.Directory.Exists(stock))
            throw new DirectoryNotFoundException("The stock installation directory is unavailable.");
        var build = Path.Combine(project.Folder, "build");
        RequireUnlinkedPath(build);
        if (AtOrInside(build, stock) || AtOrInside(stock, build))
            throw new IOException("The writable build root and stock installation overlap.");

        var selected = conversions.RevalidateNewestSuccessful();
        var source = Path.Combine(project.Folder, "source");
        var before = Inventory(source);
        var timestamp = ConversionRuns.FormatTimestamp(utcNow());
        var run = Path.Combine(build, "pack-" + timestamp);
        RequireUnlinkedPath(run, allowMissing: true);
        if (Path.Exists(run))
            throw new IOException("Pack output already exists; refusing to reuse a pack run.");
        RequireUnlinkedPath(build);
        System.IO.Directory.CreateDirectory(run);
        RequireUnlinkedPath(run);
        var stagedSource = Path.Combine(run, "source");
        System.IO.Directory.CreateDirectory(stagedSource);

        foreach (var entry in before.OrderBy(entry => entry.Key, StringComparer.Ordinal))
        {
            var original = Path.Combine(source, entry.Key);
            var copied = Path.Combine(stagedSource, entry.Key);
            RequireUnlinkedPath(original);
            RequireUnlinkedPath(copied, allowMissing: true);
            if (entry.Value.IsDirectory)
                System.IO.Directory.CreateDirectory(copied);
            else
            {
                RequireUnlinkedPath(Path.GetDirectoryName(copied)!);
                copyFile(original, copied);
                RequireUnlinkedPath(original);
                RequireUnlinkedPath(copied);
            }
        }
        RequireSameInventory(before, Inventory(source), "The authored source changed while copying.");
        RequireSameInventory(before, Inventory(stagedSource), "The source copy did not match its inputs.");

        var payload = Path.Combine(stagedSource, "payload");
        var manifestPath = Path.Combine(payload, "pack.json");
        RequireUnlinkedPath(manifestPath);
        var manifest = JsonFieldWriter.Parse(File.ReadAllBytes(manifestPath), "payload/pack.json").Model;
        var overlays = MapOverlays(manifest, selected, payload);
        foreach (var overlay in overlays)
        {
            conversions.RevalidateSelected(selected);
            var original = Path.Combine(selected.Directory, overlay.Artifact.Path);
            var destination = Path.Combine(payload, overlay.Destination);
            RequireUnlinkedPath(original);
            RequireUnlinkedPath(destination, allowMissing: true, exactCaseRoot: payload);
            var parent = Path.GetDirectoryName(destination)!;
            RequireUnlinkedPath(parent, allowMissing: true, exactCaseRoot: payload);
            System.IO.Directory.CreateDirectory(parent);
            RequireUnlinkedPath(parent);
            // Read verified bytes once, rather than allowing a second file read to choose
            // a different version between checking the report and writing the overlay.
            var bytes = File.ReadAllBytes(original);
            if (bytes.LongLength != overlay.Artifact.Bytes
                || !Hash(bytes).Equals(overlay.Artifact.Sha256, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("The converted artifact changed before overlay.");
            RequireUnlinkedPath(destination, allowMissing: true, exactCaseRoot: payload);
            if (File.Exists(destination))
                File.SetAttributes(destination,
                    File.GetAttributes(destination) & ~FileAttributes.ReadOnly);
            File.WriteAllBytes(destination, bytes);
            RequireUnlinkedPath(destination);
            if (HashFile(destination) != Hash(bytes))
                throw new IOException("The converted overlay did not match the conversion report.");
        }
        RequireSameInventory(before, Inventory(source), "The authored source changed during export staging.");
        conversions.RevalidateSelected(selected);
        return new StagedExportSource(run, stagedSource, Path.Combine(run, "output"), selected);
    }

    private static IReadOnlyList<Overlay> MapOverlays(
        JsonObject manifest, ConversionRun conversion, string payload)
    {
        if (manifest["visuals"] is not JsonArray visuals)
            throw new InvalidDataException("payload/pack.json must contain model visuals for both LODs.");
        var bindings = new JsonObject?[2];
        foreach (var node in visuals)
        {
            if (node is not JsonObject binding
                || Text(binding["target"]) != "mech-model:" + conversion.Model
                || Text(binding["kind"]) != "model")
                continue;
            if (binding["lod"] is not JsonValue lodValue || !lodValue.TryGetValue<int>(out var lod)
                || lod is < 0 or > 1 || bindings[lod] is not null)
                throw new InvalidDataException("Ambiguous model visual LOD bindings in payload/pack.json.");
            bindings[lod] = binding;
        }
        var overlays = new List<Overlay>();
        foreach (var lod in conversion.Report.Lods)
        {
            if (bindings[lod.Lod]?["files"] is not JsonObject files)
                throw new InvalidDataException($"Missing model visual files for LOD {lod.Lod}.");
            overlays.Add(new Overlay(BindingPath(files["mesh"]), lod.BwMesh, bindings[lod.Lod]!, "mesh"));
            overlays.Add(new Overlay(BindingPath(files["textures"]), lod.BwTex, bindings[lod.Lod]!, "textures"));
        }

        string? gameplayRoot = null;
        if (manifest["gameplay"] is JsonObject gameplay)
            gameplayRoot = BindingPath(gameplay["root"]);
        var destinations = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var overlay in overlays)
        {
            var destination = overlay.Destination;
            if (!destinations.Add(destination)
                || Overlap(destination, "pack.json")
                || (gameplayRoot is not null && Overlap(destination, gameplayRoot)))
                throw new InvalidDataException($"Unsafe or aliased overlay destination '{destination}'.");
            foreach (var other in overlays)
            {
                if (!ReferenceEquals(overlay, other) && Overlap(destination, other.Destination))
                    throw new InvalidDataException("Converted destinations collide or overlap.");
            }

            // Every other role retains its authored bytes, even when it belongs to the
            // same binding. Future payload roles therefore cannot alias converted files.
            foreach (var node in visuals.OfType<JsonObject>())
            {
                if (node["files"] is not JsonObject files) continue;
                foreach (var role in files)
                {
                    bool isThisRole = ReferenceEquals(node, overlay.Binding) && role.Key == overlay.Role;
                    if (isThisRole) continue;
                    var rolePath = BindingPath(role.Value);
                    if (Overlap(destination, rolePath))
                        throw new InvalidDataException($"Overlay '{destination}' aliases another visual role.");
                }
            }
            ValidateDestination(payload, destination);
        }
        return overlays;
    }

    private static void ValidateDestination(string payload, string relative)
    {
        var path = Path.Combine(payload, relative);
        if (!AtOrInside(path, payload))
            throw new InvalidDataException("An overlay destination leaves the payload.");
        RequireUnlinkedPath(path, allowMissing: true, exactCaseRoot: payload);
        if (System.IO.Directory.Exists(path))
            throw new InvalidDataException($"Overlay '{relative}' is an existing directory.");
        var parent = Path.GetDirectoryName(path)!;
        while (AtOrInside(parent, payload))
        {
            if (File.Exists(parent))
                throw new InvalidDataException($"Overlay '{relative}' crosses an existing file.");
            if (parent.Equals(payload, StringComparison.OrdinalIgnoreCase)) break;
            parent = Path.GetDirectoryName(parent)!;
        }
    }

    private static string BindingPath(JsonNode? value)
    {
        var path = Text(value);
        if (path is null || !PackCheck.PathIsSafe(path))
            throw new InvalidDataException("A visual destination or gameplay root is not a safe pack path.");
        return path;
    }

    private static string? Text(JsonNode? value) =>
        value is JsonValue scalar && scalar.TryGetValue<string>(out var text) ? text : null;

    private static bool Overlap(string first, string second) =>
        first.Equals(second, StringComparison.OrdinalIgnoreCase)
        || first.StartsWith(second + "/", StringComparison.OrdinalIgnoreCase)
        || second.StartsWith(first + "/", StringComparison.OrdinalIgnoreCase);

    private static bool AtOrInside(string path, string root)
    {
        var normalizedPath = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
        var normalizedRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(root));
        var rootPrefix = Path.EndsInDirectorySeparator(normalizedRoot)
            ? normalizedRoot : normalizedRoot + Path.DirectorySeparatorChar;
        return normalizedPath.Equals(normalizedRoot, StringComparison.OrdinalIgnoreCase)
            || normalizedPath.StartsWith(rootPrefix,
                StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>
    /// Refuses a reparse point at the path or any ancestor. With <paramref name="exactCaseRoot"/>,
    /// every name below that root must also match the disk's spelling exactly; the root and its
    /// ancestors are not compared, since the project folder may be spelled with any case or as an
    /// 8.3 short name and listing every ancestor can be denied.
    /// </summary>
    internal static void RequireUnlinkedPath(
        string path, bool allowMissing = false, string? exactCaseRoot = null)
    {
        var fullPath = Path.GetFullPath(path);
        var current = Path.GetPathRoot(fullPath)!;
        var parts = fullPath.Substring(current.Length)
            .Split(Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries);
        for (int index = 0; index <= parts.Length; index++)
        {
            FileAttributes attributes;
            try { attributes = File.GetAttributes(current); }
            catch (FileNotFoundException) when (allowMissing) { return; }
            catch (DirectoryNotFoundException) when (allowMissing) { return; }
            if (attributes.HasFlag(FileAttributes.ReparsePoint))
                throw new IOException($"Refused linked path '{current}'.");
            if (index == parts.Length) return;
            if (!attributes.HasFlag(FileAttributes.Directory))
                throw new InvalidDataException($"Expected a directory at '{current}'.");
            if (exactCaseRoot is not null && AtOrInside(current, exactCaseRoot))
            {
                var requestedName = parts[index];
                var matches = System.IO.Directory.EnumerateFileSystemEntries(
                    current, "*", SearchOption.TopDirectoryOnly)
                    .Select(Path.GetFileName)
                    .Where(name => name!.Equals(requestedName, StringComparison.OrdinalIgnoreCase))
                    .ToArray();
                if (matches.Length > 1 || (matches.Length == 1 && matches[0] != requestedName))
                    throw new InvalidDataException($"Case-mismatched overlay path '{fullPath}'.");
            }
            current = Path.Combine(current, parts[index]);
        }
    }

    internal static Dictionary<string, SourceEntry> Inventory(string source,
        int maxEntries = int.MaxValue, long maxBytes = long.MaxValue)
    {
        RequireUnlinkedPath(source);
        if (!System.IO.Directory.Exists(source))
            throw new DirectoryNotFoundException("The complete source directory is missing.");
        var inventory = new Dictionary<string, SourceEntry>(StringComparer.Ordinal);
        var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        long totalBytes = 0;
        var pending = new Stack<string>();
        pending.Push(source);
        while (pending.Count > 0)
        {
            var directory = pending.Pop();
            RequireUnlinkedPath(directory);
            foreach (var entry in System.IO.Directory.EnumerateFileSystemEntries(
                         directory, "*", SearchOption.TopDirectoryOnly))
            {
                RequireUnlinkedPath(entry);
                var relative = Path.GetRelativePath(source, entry);
                if (inventory.Count >= maxEntries)
                    throw new InvalidDataException("The prepared source contains too many entries.");
                if (!names.Add(relative))
                    throw new InvalidDataException($"Case-colliding source path '{relative}'.");
                var attributes = File.GetAttributes(entry);
                if (attributes.HasFlag(FileAttributes.Directory))
                {
                    inventory.Add(relative, new SourceEntry(true, 0, ""));
                    pending.Push(entry);
                }
                else
                {
                    RequireUnlinkedPath(entry);
                    using var stream = File.OpenRead(entry);
                    if (stream.Length > maxBytes - totalBytes)
                        throw new InvalidDataException("The prepared source exceeds its size limit.");
                    totalBytes += stream.Length;
                    inventory.Add(relative, new SourceEntry(false, stream.Length,
                        Convert.ToHexString(SHA256.HashData(stream))));
                }
            }
        }
        return inventory;
    }

    internal static void RequireSameInventory(
        Dictionary<string, SourceEntry> expected, Dictionary<string, SourceEntry> actual,
        string message)
    {
        if (expected.Count != actual.Count
            || expected.Any(entry => !actual.TryGetValue(entry.Key, out var value) || value != entry.Value))
            throw new IOException(message);
    }

    private static string HashFile(string path)
    {
        RequireUnlinkedPath(path);
        using var stream = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(stream));
    }

    private static string Hash(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes));
    internal sealed record SourceEntry(bool IsDirectory, long Bytes, string Sha256);
    private sealed record Overlay(
        string Destination, ConversionArtifact Artifact, JsonObject Binding, string Role);
}
