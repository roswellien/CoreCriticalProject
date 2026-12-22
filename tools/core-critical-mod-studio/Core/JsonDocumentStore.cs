using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Editable JSON object document store with external-edit protection, no-op byte preservation,
/// array resizing and same-directory atomic replacement.
/// </summary>
public sealed class JsonDocumentStore
{
    private readonly string documentName;
    private JsonFieldWriter savedSnapshot;

    public string FilePath { get; }
    public JsonObject Root { get; }

    public bool IsDirty => !JsonNode.DeepEquals(savedSnapshot.Model, Root);

    private JsonDocumentStore(string filePath, string documentName, JsonFieldWriter snapshot)
    {
        FilePath = filePath;
        this.documentName = documentName;
        savedSnapshot = snapshot;
        Root = snapshot.CreateEditableModel();
    }

    public static JsonDocumentStore Open(string path)
    {
        PackLibrary.RequireOrdinaryPath(path);
        var fullPath = Path.GetFullPath(path);
        PackLibrary.RequireOrdinaryPath(fullPath);
        ExportSource.RequireUnlinkedPath(fullPath, allowMissing: false);
        if (Directory.Exists(fullPath))
            throw new InvalidDataException($"Expected a JSON file at '{fullPath}', not a directory.");

        var name = Path.GetFileName(fullPath);
        JsonFieldWriter snapshot;
        try
        {
            snapshot = JsonFieldWriter.Parse(File.ReadAllBytes(fullPath), name);
        }
        catch (JsonException error)
        {
            throw new InvalidDataException($"Malformed {name}: {error.Message}", error);
        }

        return new JsonDocumentStore(fullPath, name, snapshot);
    }

    public void Save()
    {
        RequireUnchangedOnDisk(FilePath, savedSnapshot);
        if (!IsDirty)
            return;

        var candidate = JsonFieldWriter.CreateNew(Root, documentName);
        WriteAtomically(FilePath, candidate);
        savedSnapshot = candidate;
    }

    internal static void RequireUnchangedOnDisk(string path, JsonFieldWriter? savedSnapshot)
    {
        ExportSource.RequireUnlinkedPath(path, allowMissing: true);
        bool unchanged = savedSnapshot is null
            ? !File.Exists(path)
            : File.Exists(path) && savedSnapshot.Matches(File.ReadAllBytes(path));
        if (!unchanged)
            throw new IOException($"{path} changed on disk. Reopen the project before saving.");
    }

    internal static void WriteAtomically(string path, JsonFieldWriter candidate)
    {
        ExportSource.RequireUnlinkedPath(path, allowMissing: true);
        var directory = Path.GetDirectoryName(path)
            ?? throw new IOException($"Cannot determine parent directory for '{path}'.");
        ExportSource.RequireUnlinkedPath(directory);

        var temporary = Path.Combine(
            directory,
            Path.GetFileName(path) + "." + Guid.NewGuid().ToString("N") + ".tmp");
        try
        {
            candidate.WriteTo(temporary);
            ExportSource.RequireUnlinkedPath(path, allowMissing: true);
            if (File.Exists(path))
                File.Replace(temporary, path, destinationBackupFileName: null);
            else
                File.Move(temporary, path);
        }
        finally
        {
            try
            {
                if (File.Exists(temporary))
                    File.Delete(temporary);
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
    }
}
