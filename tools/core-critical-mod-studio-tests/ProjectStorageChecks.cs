using System.IO;
using System.Reflection;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;

internal static partial class ProjectKindChecks
{
    private const string ValidMapProjectJson =
        """{"format":"MW3_MAP_PACK_V1","id":"arid_basin","spawns":[{"x":1}]}""";

    public static void RunStorage(string root)
    {
        CheckJsonDocumentStore(root);
        CheckSaveLeafJunctionExternalEditAndTempProtection(root);

        var type = typeof(JsonDocumentStore).Assembly.GetType("CoreCriticalModStudio.Core.ProjectFileAccess", true)!;

        using var prefix = (IDisposable)type.GetMethod("PinExistingPrefix")!.Invoke(null, [Path.Combine(root, "a/b"), null])!;
        var parent = prefix.GetType().GetProperty("ExistingAncestor")!.GetValue(prefix);
        var segments = prefix.GetType().GetProperty("MissingSegments")!.GetValue(prefix);
        using var child = (IDisposable)type.GetMethod("CreateAndPinRelativeDirectory")!.Invoke(null, [parent, segments, false, false, null])!;

        var empty = type.GetMethod("IsDirectoryEmpty")!;
        Require(empty.Invoke(null, [child]) is true, "Expected an empty directory.");

        File.WriteAllText(Path.Combine(root, "a/b/file.txt"), "Test content");
        Require(empty.Invoke(null, [child]) is false, "Expected a non-empty directory.");
    }

    private static void CheckJsonDocumentStore(string root)
    {
        var docFolder = Folder(root, "doc-store");
        var docPath = Path.Combine(docFolder, "map.json");
        const string formatted =
            "{\r\n  \"format\": \"MW3_MAP_PACK_V1\",\r\n  \"scale\": 1e+02,\r\n"
            + "  \"spawns\": [{\"id\": 1}, {\"id\": 2}],\r\n"
            + "  \"unknown_nested\": {\"keep\": [true, \"+X\"], \"extra\": 7}\r\n}\r\n";
        var originalBytes = Encoding.UTF8.GetPreamble()
            .Concat(Encoding.UTF8.GetBytes(formatted)).ToArray();
        File.WriteAllBytes(docPath, originalBytes);

        var store = JsonDocumentStore.Open(docPath);
        Require(!store.IsDirty, "Freshly opened JsonDocumentStore started dirty.");

        // No-op Save must preserve exact bytes (BOM, CRLF, whitespace, number spelling).
        store.Save();
        Require(originalBytes.SequenceEqual(File.ReadAllBytes(docPath)),
            "No-op JsonDocumentStore.Save modified untouched bytes.");

        // Grow array, save, and re-read; nested unknowns must survive.
        store.Root["spawns"]!.AsArray().Add(new JsonObject { ["id"] = 3 });
        Require(store.IsDirty, "Growing an array did not mark JsonDocumentStore dirty.");
        store.Save();
        Require(!store.IsDirty, "Successful JsonDocumentStore.Save did not clear IsDirty.");
        Require(Directory.GetFiles(docFolder, "*.tmp").Length == 0,
            "JsonDocumentStore.Save left a temporary file behind.");

        var afterGrow = JsonDocumentStore.Open(docPath);
        Require(afterGrow.Root["spawns"]!.AsArray().Count == 3
            && afterGrow.Root["spawns"]![2]!["id"]!.GetValue<int>() == 3
            && afterGrow.Root["unknown_nested"]!["keep"]![1]!.GetValue<string>() == "+X"
            && afterGrow.Root["unknown_nested"]!["extra"]!.GetValue<int>() == 7,
            "Grown array or nested unknown fields did not survive save and re-read.");

        // Shrink array, save, and re-read.
        afterGrow.Root["spawns"]!.AsArray().RemoveAt(1);
        afterGrow.Root["spawns"]!.AsArray().RemoveAt(1);
        Require(afterGrow.IsDirty, "Shrinking an array did not mark JsonDocumentStore dirty.");
        afterGrow.Save();
        Require(!afterGrow.IsDirty, "Save after shrink did not clear IsDirty.");

        var afterShrink = JsonDocumentStore.Open(docPath);
        Require(afterShrink.Root["spawns"]!.AsArray().Count == 1
            && afterShrink.Root["spawns"]![0]!["id"]!.GetValue<int>() == 1
            && afterShrink.Root["unknown_nested"]!["extra"]!.GetValue<int>() == 7,
            "Shrunk array or nested unknown fields did not survive save and re-read.");

        // External conflict must throw IOException, preserve dirty state and leave disk intact.
        afterShrink.Root["spawns"]!.AsArray().Add(new JsonObject { ["id"] = 9 });
        Require(afterShrink.IsDirty, "Edit before conflict check did not mark dirty.");
        const string externalContent = """{"format":"MW3_MAP_PACK_V1","spawns":[{"id":99}]}""";
        File.WriteAllText(docPath, externalContent);
        Expect<IOException>(afterShrink.Save,
            "JsonDocumentStore.Save did not refuse an externally modified file.");
        Require(afterShrink.IsDirty, "External conflict cleared IsDirty.");
        Require(File.ReadAllText(docPath) == externalContent,
            "External conflict overwrote the externally modified file.");
        Require(Directory.GetFiles(docFolder, "*.tmp").Length == 0,
            "External conflict left a temporary file behind.");

        // Write failure (read-only target) must clean up temp files and keep IsDirty true.
        var failFolder = Folder(root, "doc-write-fail");
        var failPath = Path.Combine(failFolder, "readonly.json");
        File.WriteAllText(failPath, """{"items":[1]}""");
        var failStore = JsonDocumentStore.Open(failPath);
        failStore.Root["items"]!.AsArray().Add(2);
        var beforeFail = File.ReadAllBytes(failPath);
        File.SetAttributes(failPath, FileAttributes.ReadOnly);
        try
        {
            bool threwWriteError = false;
            try { failStore.Save(); }
            catch (Exception error) when (error is UnauthorizedAccessException or IOException)
            {
                threwWriteError = true;
            }
            Require(threwWriteError,
                "Save unexpectedly succeeded on a read-only target file.");
            Require(failStore.IsDirty, "Write failure cleared IsDirty.");
            Require(beforeFail.SequenceEqual(File.ReadAllBytes(failPath)),
                "Write failure altered the read-only target file.");
            Require(Directory.GetFiles(failFolder, "*.tmp").Length == 0,
                "Write failure left a temporary file behind.");
        }
        finally
        {
            ClearReadOnly(failPath);
        }

        // Malformed JSON documents must be refused on Open.
        foreach (var badJson in new[] { "{ bad", "[]", """{"a":1,"a":2}""" })
        {
            var badPath = Path.Combine(docFolder, "bad-" + Guid.NewGuid().ToString("N") + ".json");
            File.WriteAllText(badPath, badJson);
            Expect<InvalidDataException>(() => JsonDocumentStore.Open(badPath),
                $"JsonDocumentStore.Open accepted malformed JSON: {badJson}");
        }

        // Linked paths must be refused before reading or writing.
        var linkedDir = Path.Combine(root, "doc-linked-alias");
        Require(NativeJunctions.TryCreateDirectoryJunction(linkedDir, docFolder, out var reason),
            "Junction fixture unavailable: " + reason);
        try
        {
            var linkedDoc = Path.Combine(linkedDir, "map.json");
            Expect<IOException>(() => JsonDocumentStore.Open(linkedDoc),
                "JsonDocumentStore.Open accepted a linked path.");
        }
        finally
        {
            Directory.Delete(linkedDir, recursive: false);
        }
    }

    private static void CheckSaveLeafJunctionExternalEditAndTempProtection(string root)
    {
        var docDir = Folder(root, "race-save-leaf");
        var docPath = Path.Combine(docDir, "map.json");
        File.WriteAllText(docPath, ValidMapProjectJson);
        var originalBytes = File.ReadAllBytes(docPath);
        var outsideDir = Folder(root, "race-save-leaf-outside");
        var outsideSentinelPath = Path.Combine(outsideDir, "sentinel.txt");
        File.WriteAllText(outsideSentinelPath, "outside-intact");

        // 1. Leaf substituted with a junction right before publish; temp must be protected from
        //    external delete/swap and cleaned up by handle on failure.
        var store = JsonDocumentStore.Open(docPath);
        store.Root["id"] = "leaf_race";
        bool tempDeleteBlocked = false;
        var leafJunctionHooks = CreateHooks(afterTempWriteBeforePublish: (target, temp) =>
        {
            Require(File.Exists(temp), "Expected temp file to exist before publish.");
            try
            {
                File.Delete(temp);
            }
            catch (IOException)
            {
                tempDeleteBlocked = true;
            }
            File.Delete(docPath);
            Require(NativeJunctions.TryCreateDirectoryJunction(docPath, outsideDir, out var reason),
                "Junction fixture unavailable: " + reason);
        });
        try
        {
            Expect<IOException>(() => InvokeDocStoreSave(store, leafJunctionHooks),
                "Save succeeded after leaf was replaced with a junction before publish.");
            Require(tempDeleteBlocked, "Temp file was not protected from external delete/swap.");
            Require(store.IsDirty, "Failed save after leaf junction cleared IsDirty.");
            Require(File.ReadAllText(outsideSentinelPath) == "outside-intact"
                && Directory.GetFileSystemEntries(outsideDir).Length == 1,
                "Save touched the outside junction target.");
            Require(Directory.GetFiles(docDir, "*.tmp").Length == 0,
                "Failed save after leaf junction left a temp file behind.");
        }
        finally
        {
            if (Directory.Exists(docPath)) Directory.Delete(docPath, recursive: false);
            File.WriteAllBytes(docPath, originalBytes);
        }

        // 2. External modification between temp write and publish must be caught without overwrite.
        const string externalContent = """{"format":"MW3_MAP_PACK_V1","id":"external_winner","spawns":[]}""";
        var externalEditHooks = CreateHooks(afterTempWriteBeforePublish: (target, temp) =>
        {
            File.WriteAllText(docPath, externalContent);
        });
        Expect<IOException>(() => InvokeDocStoreSave(store, externalEditHooks),
            "Save overwrote a file modified externally right before publish.");
        Require(store.IsDirty, "External-edit race cleared IsDirty.");
        Require(File.ReadAllText(docPath) == externalContent,
            "External-edit race overwrote the external bytes.");
        Require(Directory.GetFiles(docDir, "*.tmp").Length == 0,
            "External-edit race left a temp file behind.");

        // Restore original bytes and verify clean retry.
        File.WriteAllBytes(docPath, originalBytes);
        store.Save();
        Require(!store.IsDirty, "Retry after external-edit race did not clear IsDirty.");
        Require(Directory.GetFiles(docDir, "*.tmp").Length == 0,
            "Retry after external-edit race left a temp file behind.");
    }

    private static object CreateHooks(
        Action<string>? onDirectoryPinned = null,
        Action<string>? beforeLeafOpen = null,
        Action<string, string>? afterTempWriteBeforePublish = null)
    {
        var hooksType = typeof(JsonDocumentStore).Assembly.GetType(
            "CoreCriticalModStudio.Core.ProjectFileAccess+FileAccessHooks", throwOnError: true)!;
        var hooks = Activator.CreateInstance(hooksType)!;
        if (onDirectoryPinned is not null)
            hooksType.GetProperty("OnDirectoryPinned")!.SetValue(hooks, onDirectoryPinned);
        if (beforeLeafOpen is not null)
            hooksType.GetProperty("BeforeLeafOpen")!.SetValue(hooks, beforeLeafOpen);
        if (afterTempWriteBeforePublish is not null)
            hooksType.GetProperty("AfterTempWriteBeforePublish")!
                .SetValue(hooks, afterTempWriteBeforePublish);
        return hooks;
    }

    private static JsonDocumentStore InvokeDocStoreOpen(string path, object hooks) =>
        (JsonDocumentStore)InvokeInternal(typeof(JsonDocumentStore), "OpenInternal", null,
            [path, hooks])!;

    private static void InvokeDocStoreSave(JsonDocumentStore store, object hooks) =>
        InvokeInternal(typeof(JsonDocumentStore), "SaveInternal", store, [hooks]);

    private static object? InvokeInternal(Type type, string methodName, object? instance, object?[] args)
    {
        var flags = BindingFlags.NonPublic | (instance is null ? BindingFlags.Static : BindingFlags.Instance);
        var method = type.GetMethod(methodName, flags)
            ?? throw new MissingMethodException(type.FullName, methodName);
        try
        {
            return method.Invoke(instance, args);
        }
        catch (TargetInvocationException error) when (error.InnerException is not null)
        {
            throw error.InnerException;
        }
    }

    private static bool PathsEqual(string left, string right) =>
        Path.TrimEndingDirectorySeparator(Path.GetFullPath(left))
            .Equals(Path.TrimEndingDirectorySeparator(Path.GetFullPath(right)),
                StringComparison.OrdinalIgnoreCase);

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static void ClearReadOnly(string path)
    {
        if (File.Exists(path))
            File.SetAttributes(path, File.GetAttributes(path) & ~FileAttributes.ReadOnly);
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new Exception(message);
    }

    private static void Expect<T>(Action action, string message) where T : Exception
    {
        try
        {
            action();
        }
        catch (T)
        {
            return;
        }
        throw new Exception($"{message} (expected {typeof(T).Name}).");
    }
}
