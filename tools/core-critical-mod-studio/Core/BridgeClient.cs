using System.IO;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

public sealed record InspectedObject(string Name, string Material, int Triangles);
public sealed record SourceInspection(int Lod, IReadOnlyList<InspectedObject> Objects,
    string Geometry);
public sealed record BridgeConversion(string Output, string Report);

/// <summary>Runs one bridge command; the caller owns the geometry's temporary folder.</summary>
public sealed class BridgeClient
{
    // Blender has a 300-second deadline inside the bridge; the extra minute covers Python
    // startup and writing the normalized scene JSON.
    public static readonly TimeSpan InspectTimeout = TimeSpan.FromMinutes(6);

    // Conversion exports up to two Blender LODs sequentially, so double the inspect deadline.
    public static readonly TimeSpan ConvertTimeout = TimeSpan.FromMinutes(12);

    private readonly string bridgePath;
    private readonly Func<LauncherInputs>? resolveDonorInputs;
    private readonly Func<IReadOnlyList<string>, TimeSpan, CancellationToken, Task<JsonObject>> run;

    // Simplifying a mech can need two Blender runs of up to ten minutes each.
    public static readonly TimeSpan FitTimeout = TimeSpan.FromMinutes(30);

    public BridgeClient(ModStudioLayout layout)
    {
        bridgePath = layout.BridgePath;
        resolveDonorInputs = () => LauncherSettingsSnapshot.Resolve(layout, LauncherPaths.DataRoot);
        var client = new ContentToolClient(layout.PythonExecutable);
        run = (arguments, timeout, cancellation) =>
            client.RunAsync(arguments, cancellation, timeout, DonorImportFeature.ChildEnvironment);
    }

    // The runner seam exercises argument construction and error handling without Python or Blender.
    public BridgeClient(string bridgePath,
        Func<IReadOnlyList<string>, TimeSpan, CancellationToken, Task<JsonObject>> run,
        Func<LauncherInputs>? resolveDonorInputs = null)
    {
        this.bridgePath = bridgePath;
        this.run = run;
        this.resolveDonorInputs = resolveDonorInputs;
    }

    /// <summary>The folder with the bridge and its data, such as the fitting presets.</summary>
    public string ToolsFolder => Path.GetDirectoryName(Path.GetFullPath(bridgePath))!;

    /// <summary>The game folder and runtime chosen in the launcher's setup.</summary>
    public LauncherInputs ResolveDonorInputs()
    {
        var inputs = resolveDonorInputs?.Invoke();
        if (string.IsNullOrWhiteSpace(inputs?.RuntimeExecutable) || string.IsNullOrWhiteSpace(inputs.StockRoot))
            throw new InvalidOperationException("Open launcher setup to select the runtime and stock installation.");
        return inputs;
    }

    // Executable and stock paths come exclusively from the launcher settings resolver.
    // Request JSON can never choose either executable or enable the feature.
    public Task<JsonObject> ImportDonorAsync(string request, string? blender = null,
        CancellationToken cancellation = default, string? plainColor = null,
        string? uvGeneration = null) =>
        SendDonorAsync("donor-import", request, false, blender, cancellation, plainColor, uvGeneration);

    public Task<JsonObject> ReadControllerAsync(string request,
        CancellationToken cancellation = default) =>
        SendDonorAsync("mw3-read-controller", request, true, null, cancellation);

    public Task<JsonObject> FitDonorAsync(string request, string? blender = null,
        CancellationToken cancellation = default) =>
        SendDonorAsync("donor-fit", request, false, blender, cancellation);

    public Task<JsonObject> PrepareExportAsync(string request, string? blender = null,
        CancellationToken cancellation = default) =>
        SendDonorAsync("prepare-export", request, true, blender, cancellation);

    private Task<JsonObject> SendDonorAsync(string operation, string request,
        bool needsStock, string? blender, CancellationToken cancellation,
        string? plainColor = null, string? uvGeneration = null)
    {
        DonorImportFeature.RequireEnabled();
        RequireLocalMachinePath(request, nameof(request));
        if (!string.IsNullOrWhiteSpace(blender)) RequireLocalMachinePath(blender, nameof(blender));
        var arguments = new List<string> { "-I", "-B", bridgePath, operation,
            "--request", Path.GetFullPath(request) };
        if (needsStock)
        {
            var inputs = ResolveDonorInputs();
            RequireLocalMachinePath(inputs.RuntimeExecutable, nameof(inputs.RuntimeExecutable));
            RequireLocalMachinePath(inputs.StockRoot, nameof(inputs.StockRoot));
            arguments.AddRange(["--runtime", Path.GetFullPath(inputs.RuntimeExecutable),
                "--install", Path.GetFullPath(inputs.StockRoot)]);
        }
        if (!string.IsNullOrWhiteSpace(blender)) arguments.AddRange(["--blender", blender]);
        if (operation == "donor-import")
        {
            if (!string.IsNullOrWhiteSpace(plainColor))
                arguments.AddRange(["--plain-color", plainColor]);
            if (!string.IsNullOrWhiteSpace(uvGeneration))
                arguments.AddRange(["--uv-generation", uvGeneration]);
        }
        var timeout = operation == "donor-fit" ? FitTimeout : BuildTimeout;
        return SendPackAsync(arguments, timeout, cancellation);
    }

    private static void RequireLocalMachinePath(string path, string parameter)
    {
        PackLibrary.RequireOrdinaryPath(path);
        if (!Path.IsPathFullyQualified(path) || Path.GetPathRoot(path)!.StartsWith(@"\\", StringComparison.Ordinal))
            throw new ArgumentException("Donor machine paths require an absolute local path.", parameter);
    }

    public async Task<SourceInspection> InspectAsync(string projectPath, int lod,
        string geometryPath, string? blender, CancellationToken cancellation = default)
    {
        if (lod is < 0 or > 1) throw new ArgumentOutOfRangeException(nameof(lod));
        var arguments = new List<string>
        {
            "-I", "-B", bridgePath, "inspect-source", "--project", Path.GetFullPath(projectPath),
            "--lod", lod.ToString(System.Globalization.CultureInfo.InvariantCulture),
            "--geometry-out", Path.GetFullPath(geometryPath)
        };
        if (!string.IsNullOrWhiteSpace(blender)) arguments.AddRange(["--blender", blender]);
        JsonObject result;
        try
        {
            result = await run(arguments, InspectTimeout, cancellation);
        }
        catch (ContentToolException error)
        {
            throw BridgeException.FromResult(error.Result, error);
        }
        if (result["ok"]?.GetValue<bool>() != true) throw BridgeException.FromResult(result);
        var actualLod = result["lod"]?.GetValue<int>();
        var geometry = result["geometry"]?.GetValue<string>();
        if (actualLod != lod || result["objects"] is not JsonArray objects
            || string.IsNullOrWhiteSpace(geometry)
            || !Path.IsPathFullyQualified(geometry)
            || !Path.GetFullPath(geometry).Equals(Path.GetFullPath(geometryPath),
                StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException(
                "The bridge returned an unexpected LOD or geometry path.");
        var summaries = new List<InspectedObject>();
        foreach (var item in objects)
        {
            var name = item?["name"]?.GetValue<string>();
            var material = item?["material"]?.GetValue<string>();
            var triangles = item?["triangles"]?.GetValue<int>();
            if (string.IsNullOrWhiteSpace(name) || material is null || triangles is null or < 0)
                throw new InvalidDataException("The bridge returned an invalid object summary.");
            summaries.Add(new InspectedObject(name, material, triangles.Value));
        }
        return new SourceInspection(lod, summaries, geometry);
    }

    public async Task<BridgeConversion> ConvertAsync(string projectPath, string outputPath,
        string? blender, CancellationToken cancellation = default)
    {
        if (string.IsNullOrWhiteSpace(projectPath))
            throw new ArgumentException("Project path must not be empty.", nameof(projectPath));
        if (string.IsNullOrWhiteSpace(outputPath))
            throw new ArgumentException("Output path must not be empty.", nameof(outputPath));

        var fullProject = Path.GetFullPath(projectPath);
        var expectedOutput = Path.TrimEndingDirectorySeparator(Path.GetFullPath(outputPath));
        var expectedReport = Path.Combine(expectedOutput, "report.json");

        var arguments = new List<string>
        {
            "-I", "-B", bridgePath, "convert", "--project", fullProject, "--output", expectedOutput
        };
        if (!string.IsNullOrWhiteSpace(blender)) arguments.AddRange(["--blender", blender]);

        JsonObject result;
        try
        {
            result = await run(arguments, ConvertTimeout, cancellation);
        }
        catch (ContentToolException error)
        {
            throw BridgeException.FromResult(error.Result, error);
        }

        if (result["ok"] is not JsonValue okValue || !okValue.TryGetValue<bool>(out var ok))
            throw new InvalidDataException("The bridge returned a malformed conversion response.");
        if (!ok) throw BridgeException.FromResult(result);

        if (result["output"] is not JsonValue outputValue
            || !outputValue.TryGetValue<string>(out var output)
            || string.IsNullOrWhiteSpace(output)
            || result["report"] is not JsonValue reportValue
            || !reportValue.TryGetValue<string>(out var report)
            || string.IsNullOrWhiteSpace(report))
        {
            throw new InvalidDataException(
                "The bridge returned a malformed conversion output or report path.");
        }

        string normalizedOutput;
        string normalizedReport;
        try
        {
            if (!Path.IsPathFullyQualified(output) || !Path.IsPathFullyQualified(report))
                throw new InvalidDataException(
                    "The bridge returned a non-absolute conversion output or report path.");
            normalizedOutput = Path.TrimEndingDirectorySeparator(Path.GetFullPath(output));
            normalizedReport = Path.GetFullPath(report);
        }
        catch (Exception error) when (error is ArgumentException or NotSupportedException
            or PathTooLongException)
        {
            throw new InvalidDataException(
                "The bridge returned an invalid conversion output or report path.", error);
        }

        if (!normalizedOutput.Equals(expectedOutput, StringComparison.OrdinalIgnoreCase)
            || !normalizedReport.Equals(expectedReport, StringComparison.OrdinalIgnoreCase))
        {
            throw new InvalidDataException(
                "The bridge returned an unexpected conversion output or report path.");
        }

        return new BridgeConversion(normalizedOutput, normalizedReport);
    }

    public static readonly TimeSpan BuildTimeout = TimeSpan.FromMinutes(12);
    public static readonly TimeSpan CheckTimeout = TimeSpan.FromMinutes(6);

    public Task<string> BuildPackAsync(string source, string output, string runtime,
        string stock, CancellationToken cancellation = default, bool localModStudio = false)
    {
        if (localModStudio)
            throw new InvalidDataException("Development build requires verified Studio preparation evidence.");
        return BuildPackCoreAsync(source, output, runtime, stock, cancellation, false);
    }

    internal Task<string> BuildDevelopmentPackAsync(string source, string output, LauncherInputs inputs,
        DevelopmentPreparation preparation, CancellationToken cancellation)
    {
        preparation.RequireCurrent(inputs);
        ExportSource.RequireSameInventory(preparation.SourceInventory, ExportSource.Inventory(source, 10000, PackStorage.MaxExpandedBytes),
            "The staged development source differs from its preparation.");
        ExportSource.RequireUnlinkedPath(output, allowMissing: true);
        if (Path.Exists(output)) throw new InvalidDataException("Development build output must be fresh.");
        return BuildPackCoreAsync(source, output, inputs.RuntimeExecutable, inputs.StockRoot, cancellation, true);
    }

    private async Task<string> BuildPackCoreAsync(string source, string output, string runtime,
        string stock, CancellationToken cancellation, bool localModStudio)
    {
        var expectedOutput = Path.TrimEndingDirectorySeparator(Path.GetFullPath(output));
        var arguments = new List<string>
        {
            "-I", "-B", bridgePath, "build-pack", "--source", Path.GetFullPath(source),
            "--output", expectedOutput, "--runtime", Path.GetFullPath(runtime),
            "--install", Path.GetFullPath(stock)
        };
        // The explicit local Mod Studio development context: only this flag lets the bridge
        // build a pack carrying the reserved development min_engine_version 0.0.0.
        if (localModStudio) arguments.Add("--local-mod-studio");
        var result = await SendPackAsync(arguments, BuildTimeout, cancellation);
        var archive = ResponsePath(result, "archive");
        var prefix = Path.EndsInDirectorySeparator(expectedOutput)
            ? expectedOutput : expectedOutput + Path.DirectorySeparatorChar;
        if (!archive.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)
            || !Path.GetExtension(archive).Equals(".mw3pack", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The bridge returned an archive outside the owned output directory.");
        return archive;
    }

    public Task<string> CheckPackAsync(string pack, string runtime, string stock,
        CancellationToken cancellation = default, bool localModStudio = false)
    {
        if (localModStudio)
            throw new InvalidDataException("Development checking requires an archive built by this Studio process.");
        return CheckPackCoreAsync(pack, runtime, stock, cancellation, false);
    }

    internal Task<string> CheckDevelopmentPackAsync(string pack, LauncherInputs inputs,
        DevelopmentBuild built, CancellationToken cancellation)
    {
        built.RequireCurrent(inputs);
        if (!Path.GetFullPath(pack).Equals(built.Archive, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The development check is for a different archive.");
        return CheckPackCoreAsync(pack, inputs.RuntimeExecutable, inputs.StockRoot, cancellation, true);
    }

    private async Task<string> CheckPackCoreAsync(string pack, string runtime, string stock,
        CancellationToken cancellation, bool localModStudio)
    {
        var expectedPack = Path.GetFullPath(pack);
        var arguments = new List<string>
        {
            "-I", "-B", bridgePath, "check-pack", "--pack", expectedPack,
            "--runtime", Path.GetFullPath(runtime), "--install", Path.GetFullPath(stock)
        };
        if (localModStudio) arguments.Add("--local-mod-studio");
        var result = await SendPackAsync(arguments, CheckTimeout, cancellation);
        if (!ResponsePath(result, "pack").Equals(expectedPack, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("The bridge checked an unexpected pack path.");
        if (result["message"] is not JsonValue messageValue
            || !messageValue.TryGetValue<string>(out var message) || message is null)
            throw new InvalidDataException("The bridge returned a malformed checker message.");
        return message;
    }

    private async Task<JsonObject> SendPackAsync(IReadOnlyList<string> arguments,
        TimeSpan timeout, CancellationToken cancellation)
    {
        cancellation.ThrowIfCancellationRequested();
        JsonObject result;
        try
        {
            result = await run(arguments, timeout, cancellation);
        }
        catch (ContentToolException error)
        {
            throw BridgeException.FromResult(error.Result, error);
        }
        catch (OperationCanceledException error) when (!cancellation.IsCancellationRequested)
        {
            throw new TimeoutException($"{arguments[3]} exceeded its {timeout.TotalMinutes}-minute deadline.", error);
        }
        cancellation.ThrowIfCancellationRequested();
        if (result["ok"] is not JsonValue okValue || !okValue.TryGetValue<bool>(out var ok))
            throw new InvalidDataException("The bridge returned a malformed pack response.");
        if (!ok) throw BridgeException.FromResult(result);
        return result;
    }

    private static string ResponsePath(JsonObject result, string field)
    {
        if (result[field] is not JsonValue value || !value.TryGetValue<string>(out var path)
            || string.IsNullOrWhiteSpace(path) || !Path.IsPathFullyQualified(path))
            throw new InvalidDataException($"The bridge returned a malformed or non-absolute {field} path.");
        try { return Path.GetFullPath(path); }
        catch (Exception error) when (error is ArgumentException or NotSupportedException
            or PathTooLongException)
        {
            throw new InvalidDataException($"The bridge returned an invalid {field} path.", error);
        }
    }

}

public sealed class BridgeException : IOException
{
    public string Context { get; }
    public string Detail { get; }

    /// <summary>The joints, parts or faces a fit was refused for; empty for other commands.</summary>
    public IReadOnlyList<string> Ids { get; private init; } = [];

    public BridgeException(string context, string message, Exception? inner = null)
        : base(string.IsNullOrEmpty(context) ? message : $"{context}: {message}", inner)
    {
        Context = context;
        Detail = message;
    }

    public static BridgeException FromResult(JsonObject result, Exception? inner = null)
    {
        var context = result["context"] is JsonValue contextValue
            && contextValue.TryGetValue<string>(out var contextText)
            ? contextText
            : "bridge";
        var message = result["message"] is JsonValue messageValue
            && messageValue.TryGetValue<string>(out var messageText)
            ? messageText
            : "The bridge rejected the request.";
        var ids = (result["ids"] as JsonArray ?? [])
            .Select(id => id is JsonValue value && value.TryGetValue<string>(out var text) ? text : null)
            .OfType<string>().ToList();
        return new BridgeException(context, message, inner) { Ids = ids };
    }
}
