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

    public static JsonDocumentStore Open(string path) => OpenInternal(path, hooks: null);

    internal static JsonDocumentStore OpenInternal(
        string path, ProjectFileAccess.FileAccessHooks? hooks)
    {
        PackLibrary.RequireOrdinaryPath(path);
        var fullPath = Path.GetFullPath(path);
        PackLibrary.RequireOrdinaryPath(fullPath);

        var name = Path.GetFileName(fullPath);
        byte[] bytes = ProjectFileAccess.ReadAllBytesUnlinked(fullPath, fullPath, hooks);
        JsonFieldWriter snapshot;
        try
        {
            snapshot = JsonFieldWriter.Parse(bytes, name);
        }
        catch (JsonException error)
        {
            throw new InvalidDataException($"Malformed {name}: {error.Message}", error);
        }

        return new JsonDocumentStore(fullPath, name, snapshot);
    }

    public void Save() => SaveInternal(hooks: null);

    internal void SaveInternal(ProjectFileAccess.FileAccessHooks? hooks)
    {
        RequireUnchangedOnDisk(FilePath, savedSnapshot, hooks);
        if (!IsDirty)
            return;

        var candidate = JsonFieldWriter.CreateNew(Root, documentName);
        WriteAtomically(FilePath, candidate, savedSnapshot, hooks);
        savedSnapshot = candidate;
    }

    internal static void RequireUnchangedOnDisk(
        string path,
        JsonFieldWriter? savedSnapshot,
        ProjectFileAccess.FileAccessHooks? hooks = null)
    {
        var diskBytes = ProjectFileAccess.TryReadAllBytesUnlinked(
            path, path, allowMissingParent: savedSnapshot is null, hooks);
        bool unchanged = savedSnapshot is null
            ? diskBytes is null
            : diskBytes is not null && savedSnapshot.Matches(diskBytes);
        if (!unchanged)
            throw new IOException($"{path} changed on disk. Reopen the project before saving.");
    }

    internal static void WriteAtomically(
        string path,
        JsonFieldWriter candidate,
        JsonFieldWriter? expectedSnapshot,
        ProjectFileAccess.FileAccessHooks? hooks = null)
    {
        ProjectFileAccess.WriteAtomically(
            path,
            candidate.Bytes,
            expectedSnapshot is null ? null : bytes => expectedSnapshot.Matches(bytes),
            expectExisting: expectedSnapshot is not null,
            hooks);
    }

    internal static void WriteAtomicallyInPinnedDirectory(
        ProjectFileAccess.PinnedDirectory pinnedDirectory,
        string leafName,
        JsonFieldWriter candidate,
        JsonFieldWriter? expectedSnapshot,
        ProjectFileAccess.FileAccessHooks? hooks = null)
    {
        ProjectFileAccess.WriteAtomicallyInPinnedDirectory(
            pinnedDirectory,
            leafName,
            candidate.Bytes,
            expectedSnapshot is null ? null : bytes => expectedSnapshot.Matches(bytes),
            expectExisting: expectedSnapshot is not null,
            hooks);
    }
}
