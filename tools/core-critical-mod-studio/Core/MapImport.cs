using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Reads a loose map project JSON file (as saved by the browser Studio) into a document ready
/// for <see cref="MapProject.Create"/>. The source file is never changed.
/// </summary>
public static class MapImport
{
    public sealed record ImportedMap(JsonObject Document, IReadOnlyList<string> Notes);

    public static ImportedMap Read(string path)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(path);
        ExportSource.RequireUnlinkedPath(path, allowMissing: false);
        var fullPath = Path.GetFullPath(path);
        PackLibrary.RequireOrdinaryPath(fullPath);
        var name = Path.GetFileName(fullPath);
        var parentPath = Path.GetDirectoryName(fullPath)
            ?? throw new IOException($"Cannot determine the folder of '{fullPath}'.");

        byte[] bytes;
        // Pin the parent and open the leaf through it, so a swapped leaf cannot redirect the
        // read, and refuse oversized files before reading them.
        using (var pinnedParent = ProjectFileAccess.PinDirectory(parentPath))
        using (var handle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedParent, name, name, hooks: null))
        {
            if (handle is null)
                throw new FileNotFoundException($"Could not find file '{fullPath}'.", fullPath);
            long length = RandomAccess.GetLength(handle);
            if (length > MapProject.MaxFileBytes)
                throw new InvalidDataException(
                    $"{name} is {length} bytes, over the {MapProject.MaxFileBytes}-byte (16 MiB) "
                    + "limit; refusing to read it.");
            bytes = ProjectFileAccess.ReadAllBytes(handle);
        }

        if (bytes.Length >= 2 && bytes[0] == (byte)'P' && bytes[1] == (byte)'K')
            throw new InvalidDataException(
                $"{name} starts with the 'PK' zip signature: it is a finished pack, which has no "
                + "project inside. Open the project folder instead.");

        JsonObject document;
        try
        {
            document = JsonFieldWriter.Parse(bytes, name).Model;
        }
        catch (JsonException error)
        {
            throw new InvalidDataException($"Malformed {name}: {error.Message}", error);
        }

        if (StudioProject.IsMechProjectDocument(document))
            throw new InvalidDataException(
                $"{name} is a mech project (version 1 with two LODs); open it as a mech project "
                + "instead.");

        var notes = new List<string>();
        // Every map the browser Studio saves has this list, and other JSON files don't.
        if (document["assets"] is not JsonArray)
            throw new InvalidDataException($"{name} is not a map: it has no \"assets\" list.");

        document["format"] = StudioProject.MapPackFormat;

        // Old biome names become the base operation they alias.
        var baseRaw = MapProject.ReadString(document, "base_operation");
        if (baseRaw is not null
            && MapBases.ResolveAlias(baseRaw) is { } resolvedBase
            && resolvedBase != baseRaw)
        {
            document["base_operation"] = resolvedBase;
            notes.Add($"Base operation '{baseRaw}' is an old name for '{resolvedBase}'.");
        }
        if (document["terrain"] is JsonObject terrain
            && MapProject.ReadString(terrain, "biome") is { } biomeRaw
            && MapBases.ResolveAlias(biomeRaw) is { } resolvedBiome
            && resolvedBiome != biomeRaw)
        {
            terrain["biome"] = resolvedBiome;
            // The browser writes the same name twice, and one note about it is enough.
            if (biomeRaw != baseRaw)
                notes.Add($"Biome '{biomeRaw}' is an old name for '{resolvedBiome}'.");
        }

        var id = MapProject.ReadString(document, "pack_id");
        if (id is null || MapRules.CheckId(id) is not null)
        {
            var source = !string.IsNullOrEmpty(id)
                ? id
                : MapProject.ReadString(document, "pack_title") ?? string.Empty;
            var suggested = MapRules.SuggestId(source);
            document["pack_id"] = suggested;
            notes.Add($"Pack id '{id ?? string.Empty}' is not valid; using '{suggested}' instead.");
        }

        // Refused here, before the user is asked for a folder.
        MapProject.ValidateDocument(document);
        return new ImportedMap(document, notes);
    }
}
