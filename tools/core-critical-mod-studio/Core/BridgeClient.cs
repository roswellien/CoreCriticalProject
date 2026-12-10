using System.IO;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

public sealed record InspectedObject(string Name, string Material, int Triangles);
public sealed record SourceInspection(int Lod, IReadOnlyList<InspectedObject> Objects,
    string Geometry);

/// <summary>Runs one bridge command; the caller owns the geometry's temporary folder.</summary>
public sealed class BridgeClient
{
    // Blender has a 300-second deadline inside the bridge; the extra minute covers Python
    // startup and writing the normalized scene JSON.
    public static readonly TimeSpan InspectTimeout = TimeSpan.FromMinutes(6);

    private readonly string bridgePath;
    private readonly Func<IReadOnlyList<string>, TimeSpan, CancellationToken, Task<JsonObject>> run;

    public BridgeClient(ModStudioLayout layout)
    {
        bridgePath = layout.BridgePath;
        var client = new ContentToolClient(layout.PythonExecutable);
        run = (arguments, timeout, cancellation) =>
            client.RunAsync(arguments, cancellation, timeout);
    }

    // The runner seam exercises argument construction and error handling without Python or Blender.
    public BridgeClient(string bridgePath,
        Func<IReadOnlyList<string>, TimeSpan, CancellationToken, Task<JsonObject>> run)
    {
        this.bridgePath = bridgePath;
        this.run = run;
    }

    public async Task<SourceInspection> InspectAsync(string projectPath, int lod,
        string geometryPath, string? blender, CancellationToken cancellation = default)
    {
        if (lod is < 0 or > 1) throw new ArgumentOutOfRangeException(nameof(lod));
        var arguments = new List<string>
        {
            "-I", bridgePath, "inspect-source", "--project", Path.GetFullPath(projectPath),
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
}

public sealed class BridgeException : IOException
{
    public string Context { get; }
    public string Detail { get; }

    public BridgeException(string context, string message, Exception? inner = null)
        : base(string.IsNullOrEmpty(context) ? message : $"{context}: {message}", inner)
    {
        Context = context;
        Detail = message;
    }

    public static BridgeException FromResult(JsonObject result, Exception? inner = null)
    {
        var context = result["context"]?.GetValue<string>() ?? "bridge";
        var message = result["message"]?.GetValue<string>() ?? "The bridge rejected the request.";
        return new BridgeException(context, message, inner);
    }
}
