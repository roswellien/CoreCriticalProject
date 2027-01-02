using System.IO;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;

internal static class DonorProjectChecks
{
    public static void Storage(string root)
    {
        Directory.CreateDirectory(root);
        var folder = Path.Combine(root, "pending");
        var project = MechProject.CreatePending(folder, "newmech");
        Require(project.IsPending && StudioProject.Open(folder) is MechProject { IsPending: true },
            "Pending project did not reopen through the shared loader.");
        Require(!File.Exists(Path.Combine(folder, "project.json"))
            && !Directory.Exists(Path.Combine(folder, "source")), "Pending creation copied converter input or source.");
        Require(project.Loadout!["definition_sha256"] is null && project.Fit!["accepted"] is null,
            "A pending project invented accepted evidence.");
        var before = File.ReadAllBytes(Path.Combine(folder, "fit.json"));
        project.Save();
        Require(before.SequenceEqual(File.ReadAllBytes(Path.Combine(folder, "fit.json"))),
            "No-op pending Save changed bytes.");
        project.SetModel("changed");
        project.SetMotionDonor("orion");
        project.SetTargetHeight(12.5);
        project.Save();
        Require(MechProject.Open(folder).Fit!["model"]!.GetValue<string>() == "changed",
            "Pending settings were not saved in fit.json.");
        project.Loadout!["definition_sha256"] = new string('a', 64);
        var configurations = project.Loadout["configurations"]!.AsObject();
        configurations["_pilot"] = new JsonObject { ["label"] = "Authored configuration" };
        project.Save();
        configurations["bad:id"] = new JsonObject();
        Expect<InvalidDataException>(project.Save);
        configurations.Remove("bad:id");
        Expect<InvalidOperationException>(project.RequireActive);
        Expect<IOException>(() => MechProject.CreatePending(folder, "another"));
        Expect<ArgumentException>(() => MechProject.CreatePending(Path.Combine(root, "bad-model"), "Bad Name"));

        var savedFit = File.ReadAllBytes(Path.Combine(folder, "fit.json"));
        var external = MechProject.Open(folder);
        external.SetModel("unsaved");
        File.WriteAllText(Path.Combine(folder, "loadout.json"), "{}");
        Expect<IOException>(external.Save);
        Require(savedFit.SequenceEqual(File.ReadAllBytes(Path.Combine(folder, "fit.json")))
            && external.IsDirty, "External loadout edit partially saved fit or lost edits.");
    }

    public static void Refusals(string root)
    {
        Directory.CreateDirectory(root);
        int index = 0;
        foreach (var studio in new[]
        {
            "{\"type\":\"mech\"}",
            "{\"type\":\"mech\",\"state\":\"pending\"}",
            "{\"version\":2,\"type\":\"mech\",\"state\":\"pending\"}",
            "{\"version\":1,\"type\":\"mech\",\"state\":\"active\"}",
            "{\"version\":1,\"type\":\"mech\",\"state\":\"unknown\"}"
        })
        {
            string folder = Path.Combine(root, "invalid-" + index++);
            MechProject.CreatePending(folder, "newmech");
            File.WriteAllText(Path.Combine(folder, "studio.json"), studio);
            Expect<InvalidDataException>(() => MechProject.Open(folder));
        }
        string conflict = Path.Combine(root, "pending-conflict");
        MechProject.CreatePending(conflict, "newmech");
        File.WriteAllText(Path.Combine(conflict, "project.json"), "{}");
        Expect<InvalidDataException>(() => MechProject.Open(conflict));
        foreach (string json in new[] { "{", "{}", "{\"version\":1,\"lods\":[{},null]}" })
        {
            string folder = Path.Combine(root, "active-file-" + index++);
            MechProject.CreatePending(folder, "newmech");
            File.WriteAllText(Path.Combine(folder, "studio.json"),
                "{\"version\":1,\"type\":\"mech\",\"state\":\"active\"}");
            File.WriteAllText(Path.Combine(folder, "project.json"), json);
            Expect<InvalidDataException>(() => MechProject.Open(folder));
            Expect<InvalidDataException>(() => StudioProject.Detect(folder));
            using var pinned = ProjectFileAccess.PinDirectory(folder);
            Expect<InvalidDataException>(() => MechProject.OpenDetected(pinned));
        }
    }

    public static void Transactions(string root)
    {
        Directory.CreateDirectory(root);
        string folder = Path.Combine(root, "transaction");
        var project = MechProject.CreatePending(folder, "before");
        var original = Directory.GetFiles(folder, "*.json").ToDictionary(path => path, File.ReadAllBytes);
        project.SetModel("after");
        project.Studio["camera"]!["zoom"] = 2;
        var hooks = new ProjectFileAccess.FileAccessHooks
        {
            BeforeTransactionCommit = () => throw new IOException("Injected transaction failure")
        };
        Expect<IOException>(() => project.SaveInternal(hooks));
        Require(original.All(file => file.Value.SequenceEqual(File.ReadAllBytes(file.Key)))
            && project.IsDirty, "Failed pending transaction changed accepted bytes or lost edits.");
        using (var pinned = ProjectFileAccess.PinDirectory(folder))
        using (var writer = ProjectFileAccess.AcquireWriterLock(pinned))
            Expect<IOException>(project.Save);
        project.Save();
        Require(MechProject.Open(folder).Fit!["model"]!.GetValue<string>() == "after",
            "Save after releasing writer lock failed.");
        var stale = MechProject.Open(folder);
        stale.SetModel("stale");
        var other = MechProject.Open(folder);
        other.SetModel("other");
        other.Save();
        Expect<IOException>(stale.Save);

        string failed = Path.Combine(root, "failed-create");
        Expect<IOException>(() => MechProject.CreatePendingInternal(failed, "newmech", null, hooks));
        Require(Directory.GetFiles(failed, "*.json").Length == 0,
            "Failed creation left a partial project.");
        Require(MechProject.CreatePending(failed, "retry").IsPending,
            "Failed creation could not be retried.");
    }

    public static void Arrays(string root)
    {
        Directory.CreateDirectory(root);
        int index = 0;
        foreach (string field in new[] { "bones", "references", "controls", "emitters", "cockpit" })
        foreach (string newline in new[] { "\n", "\r\n" })
        foreach (bool bom in new[] { false, true })
        {
            var text = "{" + newline + "  \"" + field + "\": [ 1e+02 , { \"keep\": 1.50, \"nested\": [1,2] } , 3 ],"
                + newline + "  \"untouched\": -0.00" + newline + "}" + newline;
            var path = Path.Combine(root, "array-" + index++ + ".json");
            var bytes = Encoding.UTF8.GetBytes(text);
            if (bom) bytes = Encoding.UTF8.GetPreamble().Concat(bytes).ToArray();
            File.WriteAllBytes(path, bytes);
            var store = JsonDocumentStore.Open(path);
            var array = store.Root[field]!.AsArray();
            array.Insert(0, "first");
            array.Insert(2, "middle");
            array.Add("last");
            store.Save();
            string inserted = File.ReadAllText(path);
            Require(inserted.Contains("1e+02") && inserted.Contains("{ \"keep\": 1.50, \"nested\": [1,2] }")
                && inserted.Contains("\"untouched\": -0.00"), "Insertion respelled untouched values.");
            array.RemoveAt(array.Count - 1);
            array.RemoveAt(2);
            array.RemoveAt(0);
            store.Save();
            Require(bytes.SequenceEqual(File.ReadAllBytes(path)), "Insert/remove did not restore original bytes.");
            var nested = array[1]!["nested"]!.AsArray();
            nested.Insert(0, 0);
            nested.Add(3);
            nested.RemoveAt(1);
            store.Save();
            Require(JsonDocumentStore.Open(path).Root[field]![1]!["nested"]!.AsArray()
                .Select(node => node!.GetValue<int>()).SequenceEqual(new[] { 0, 2, 3 }),
                "Nested insertion/removal used the wrong byte offsets.");
            array.Clear();
            store.Save();
            array.Add(new JsonObject { ["id"] = "only" });
            store.Save();
            array.RemoveAt(0);
            store.Save();
            Require(JsonDocumentStore.Open(path).Root[field]!.AsArray().Count == 0,
                "Empty array or single-item removal produced invalid JSON.");
            Require(File.ReadAllBytes(path).AsSpan().StartsWith(Encoding.UTF8.GetPreamble()) == bom,
                "Array edits changed the BOM.");
            Require(File.ReadAllText(path).EndsWith(newline), "Array edits changed the final newline.");
        }
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static void Expect<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { return; }
        throw new Exception($"Expected {typeof(T).Name}.");
    }
}
