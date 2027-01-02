using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace CoreCriticalModStudio.Core;

/// <summary>The converter's version 1 triangles, before rig mapping or conversion.</summary>
public sealed class SceneFile
{
    public const long MaximumBytes = 512L * 1024 * 1024;
    [JsonRequired] public int Version { get; init; }
    [JsonRequired] public List<SceneObject> Objects { get; init; } = [];

    public static SceneFile Read(string path)
    {
        using var stream = File.OpenRead(path);
        if (stream.Length > MaximumBytes)
            throw new InvalidDataException("The scene exceeds the converter's 512 MiB limit.");
        return ReadStream(stream);
    }

    public static SceneFile Read(byte[] bytes)
    {
        if (bytes.LongLength > MaximumBytes)
            throw new InvalidDataException("The scene exceeds the converter's 512 MiB limit.");
        using var stream = new MemoryStream(bytes, writable: false);
        return ReadStream(stream);
    }

    private static SceneFile ReadStream(Stream stream)
    {
        var scene = JsonSerializer.Deserialize<SceneFile>(stream, new JsonSerializerOptions
        {
            PropertyNameCaseInsensitive = true
        }) ?? throw new InvalidDataException("The scene must contain a JSON object.");
        if (scene.Version != 1)
            throw new InvalidDataException("Only scene version 1 is supported.");
        if (scene.Objects is null)
            throw new InvalidDataException("The scene is missing its objects.");
        foreach (var item in scene.Objects)
        {
            if (item is null || string.IsNullOrWhiteSpace(item.Name) || item.Material is null
                || item.Vertices is null || item.Vertices.Count % 3 != 0)
                throw new InvalidDataException("Scene objects must have named triangle geometry.");
            foreach (var vertex in item.Vertices)
            {
                if (vertex is null || !ValidVector(vertex.Position, 3)
                    || !ValidVector(vertex.Normal, 3) || !ValidVector(vertex.Uv, 2))
                    throw new InvalidDataException(
                        $"Object {item.Name} contains an invalid vertex.");
            }
        }
        return scene;
    }

    private static bool ValidVector(float[]? values, int length) =>
        values is not null && values.Length == length && values.All(float.IsFinite);
}

public sealed class SceneObject
{
    public required string Name { get; init; }
    public required string Material { get; init; }
    public required List<SceneVertex> Vertices { get; init; }
}

public sealed class SceneVertex
{
    public required float[] Position { get; init; }
    public required float[] Normal { get; init; }
    public required float[] Uv { get; init; }
}
