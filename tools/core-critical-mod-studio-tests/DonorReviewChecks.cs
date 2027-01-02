using System.IO;
using System.Reflection;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;

internal static class DonorReviewChecks
{
    public static readonly string[] Cases = ["duplicate-array", "unchanged-files", "studio-only",
        "setters", "fit-validation", "loadout-validation", "detection", "creation-cleanup",
        "noop-save", "active-hooks", "exact-identities", "immutable-environment", "array-diagnostics", "read-set-conflict"];

    public static void Run(string name, string root)
    {
        Directory.CreateDirectory(root);
        switch (name)
        {
            case "duplicate-array": DuplicateArray(root); break;
            case "unchanged-files": UnchangedFiles(root); break;
            case "studio-only": StudioOnly(root); break;
            case "setters": Setters(root); break;
            case "fit-validation": FitValidation(root); break;
            case "loadout-validation": LoadoutValidation(root); break;
            case "detection": Detection(root); break;
            case "creation-cleanup": CreationCleanup(root); break;
            case "noop-save": NoopSave(root); break;
            case "active-hooks": ActiveHooks(root); break;
            case "exact-identities": ExactIdentities(root); break;
            case "immutable-environment": ImmutableEnvironment(); break;
            case "array-diagnostics": ArrayDiagnostics(); break;
            case "read-set-conflict": ReadSetConflict(root); break;
            default: throw new ArgumentException(name);
        }
    }

    private static void DuplicateArray(string root)
    {
        foreach (string newline in new[] { "\n", "\r\n" })
        foreach (bool bom in new[] { false, true })
        {
            string text = "{\"bones\":[ 1e+02 , { \"keep\": 1.50, \"nested\": [1,2] } , 3 ]}" + newline;
            byte[] Bytes(string value) => (bom ? Encoding.UTF8.GetPreamble() : [])
                .Concat(Encoding.UTF8.GetBytes(value)).ToArray();
            string path = Path.Combine(root, "array.json");
            File.WriteAllBytes(path, Bytes(text));
            var store = JsonDocumentStore.Open(path);
            var array = store.Root["bones"]!.AsArray();
            array.Insert(0, 3);
            store.Save();
            Require(Bytes(text.Replace("[ 1e+02", "[ 3,1e+02")).SequenceEqual(File.ReadAllBytes(path)),
                "Inserting a later duplicate respelled untouched array bytes.");
            array.RemoveAt(0);
            store.Save();
            Require(Bytes(text).SequenceEqual(File.ReadAllBytes(path)), "Duplicate removal changed original bytes.");
            array[1]!["nested"]!.AsArray().Insert(0, 0);
            store.Save();
            Require(Bytes(text.Replace("[1,2]", "[0,1,2]")).SequenceEqual(File.ReadAllBytes(path)),
                "Nested edit changed unrelated bytes.");
            array.Clear();
            store.Save();
            string empty = text.Replace("1e+02", "").Replace("{ \"keep\": 1.50, \"nested\": [1,2] }", "")
                .Replace("3", "").Replace(",", "");
            Require(Bytes(empty).SequenceEqual(File.ReadAllBytes(path)), "Clear changed untouched whitespace.");
            array.Add(3);
            store.Save();
            Require(Bytes(empty.Replace("]", "3]")).SequenceEqual(File.ReadAllBytes(path)),
                "Add to empty array changed untouched whitespace.");
            array.RemoveAt(0);
            store.Save();
            Require(Bytes(empty).SequenceEqual(File.ReadAllBytes(path)), "Remove last changed whitespace.");
        }
    }

    private static void UnchangedFiles(string root)
    {
        MechProject.CreatePending(root, "before");
        Directory.CreateDirectory(Path.Combine(root, "source", "payload"));
        File.WriteAllText(Path.Combine(root, "source", "mech-source.json"), "{ \"authored\": 1.00 }");
        File.WriteAllText(Path.Combine(root, "source", "payload", "pack.json"), "{}");
        File.WriteAllText(Path.Combine(root, "normal-maps.json"), "{}");
        var paths = new[] { "loadout.json", "studio.json", "normal-maps.json", "source/mech-source.json", "source/payload/pack.json" }
            .Select(name => Path.Combine(root, name)).ToArray();
        foreach (string path in paths) File.SetLastWriteTimeUtc(path, new DateTime(2020, 1, 2, 3, 4, 5, DateTimeKind.Utc));
        var snapshots = paths.Select(path => (Path: path, Bytes: File.ReadAllBytes(path), Time: File.GetLastWriteTimeUtc(path))).ToArray();
        try
        {
            foreach (string path in paths) File.SetAttributes(path, FileAttributes.ReadOnly);
            var project = MechProject.Open(root);
            project.SetModel("after");
            project.Save();
            Require(snapshots.All(file => file.Bytes.SequenceEqual(File.ReadAllBytes(file.Path))
                && file.Time == File.GetLastWriteTimeUtc(file.Path)), "Save rewrote unchanged metadata or authored source.");
        }
        finally { foreach (string path in paths) File.SetAttributes(path, FileAttributes.Normal); }
    }

    private static void StudioOnly(string root)
    {
        var project = MechProject.CreatePending(root, "before");
        byte[] fit = File.ReadAllBytes(Path.Combine(root, "fit.json"));
        byte[] loadout = File.ReadAllBytes(Path.Combine(root, "loadout.json"));
        project.SetModel("unsaved");
        project.Loadout!["unknown"] = true;
        project.Studio["camera"]!["zoom"] = 2;
        project.SaveStudio();
        Require(project.IsDirty && fit.SequenceEqual(File.ReadAllBytes(Path.Combine(root, "fit.json")))
            && loadout.SequenceEqual(File.ReadAllBytes(Path.Combine(root, "loadout.json")))
            && MechProject.Open(root).Studio["camera"]!["zoom"]!.GetValue<int>() == 2,
            "Studio-only save committed or discarded unrelated edits.");
    }

    private static void ReadSetConflict(string root)
    {
        var project = MechProject.CreatePending(root, "before");
        project.SetModel("after");
        bool externalChanged = false;
        project.SaveInternal(new ProjectFileAccess.FileAccessHooks { BeforeTransactionCommit = () =>
        {
            try { File.WriteAllText(Path.Combine(root, "loadout.json"), "{}"); externalChanged = true; }
            catch (IOException) { }
        }});
        Require(!externalChanged, "An external edit entered the unchanged transaction read set before commit.");
        Require(MechProject.Open(root).Fit!["model"]!.GetValue<string>() == "after",
            "The protected read set blocked its own fit update.");
    }

    private static void Setters(string root)
    {
        var project = MechProject.CreatePending(root, "before");
        foreach (string name in new[] { "soil", "icon" })
        {
            Expect<ArgumentException>(() => project.SetModel(name));
            Expect<ArgumentException>(() => project.SetMotionDonor(name));
        }
        Expect<ArgumentOutOfRangeException>(() => project.SetTargetHeight(1e13));
        Expect<InvalidOperationException>(() => project.CreateInspectionSnapshot(0, Path.Combine(root, "input.glb"), true));
        Require(!project.IsDirty, "Rejected setters changed the pending project.");
    }

    private static void FitValidation(string root)
    {
        var project = MechProject.CreatePending(root, "before");
        foreach (string json in new[] { "123", "{\"bad:id\":\"hip\"}", "{\"hip\":123}" })
        {
            project.Fit!["joint_mappings"] = JsonNode.Parse(json);
            Expect<InvalidDataException>(project.Save);
        }
        project.Fit!.Remove("joint_mappings");
        foreach (string json in new[] { "\"bad\"", "{\"torso\":{\"joint\":\"hip\",\"faces\":[\"f1\",\"f1\"]}}",
            "{\"torso\":{\"joint\":\"hip\",\"faces\":[],\"unknown\":true}}" })
        {
            project.Fit["part_assignments"] = JsonNode.Parse(json);
            Expect<InvalidDataException>(project.Save);
        }
        project.Fit.Remove("part_assignments");
        foreach (string path in new[] { "donor/with\u0001control.json", new string('a', 1025) })
        {
            project.Fit["donor_import"] = new JsonObject { ["path"] = path, ["sha256"] = new string('a', 64) };
            Expect<InvalidDataException>(project.Save);
        }
        project.Fit["donor_import"] = null;
        project.Fit["joint_mappings"] = JsonNode.Parse("{\"hip\":\"root\"}");
        project.Fit["part_assignments"] = JsonNode.Parse("{\"torso\":{\"joint\":\"hip\",\"faces\":[\"f1\"]}}");
        project.Save();
    }

    private static void LoadoutValidation(string root)
    {
        var project = MechProject.CreatePending(root, "before");
        project.Loadout!["definition_sha256"] = new string('a', 64);
        foreach (var (field, json) in new[] {
            ("equipment", "{\"unknown\":true}"),
            ("equipment", "{\"configuration\":\"c1\",\"kind\":\"laser\",\"location\":\"arm\",\"count\":-1,\"remove\":false}"),
            ("canned_effects", "{\"configuration\":\"c1\",\"effect\":\"jet\",\"remove\":1}"),
            ("configurations", "{\"mass\":-1}"), ("configurations", "{\"armor\":{\"arm\":-1}}"),
            ("configurations", "{\"equipment\":[\"e1\",\"e1\"]}"), ("configurations", "{\"label\":\"\"}") })
        {
            var entries = project.Loadout[field]!.AsObject();
            entries["item1"] = JsonNode.Parse(json);
            Expect<InvalidDataException>(project.Save);
            entries.Clear();
        }
        project.Loadout["equipment"]!["e1"] = JsonNode.Parse(
            "{\"configuration\":\"c1\",\"kind\":\"laser\",\"location\":\"arm\",\"count\":1,\"remove\":false}");
        project.Loadout["canned_effects"]!["jet1"] = JsonNode.Parse(
            "{\"configuration\":\"c1\",\"effect\":\"jet\",\"remove\":false}");
        project.Save();
    }

    private static void Detection(string root)
    {
        foreach (string name in new[] { "fit.json", "loadout.json" })
        foreach (string? content in new string?[] { null, "{", "{}" })
        {
            string folder = Path.Combine(root, name + (content?.Length ?? 0));
            MechProject.CreatePending(folder, "before");
            if (content is null) File.Delete(Path.Combine(folder, name));
            else File.WriteAllText(Path.Combine(folder, name), content);
            Expect<InvalidDataException>(() => StudioProject.Detect(folder));
            var error = Expect<InvalidDataException>(() => MechProject.Open(folder));
            Require(error.Message.Contains(name), "Pending error did not identify " + name);
        }
        string active = Path.Combine(root, "active");
        Active(active);
        File.WriteAllText(Path.Combine(active, "studio.json"), "{\"version\":2,\"type\":\"mech\"}");
        Expect<InvalidDataException>(() => MechProject.Open(active));
        File.WriteAllText(Path.Combine(active, "studio.json"), "{\"version\":1,\"type\":\"content\",\"state\":\"pending\"}");
        File.Delete(Path.Combine(active, "project.json"));
        Expect<InvalidDataException>(() => StudioProject.Detect(active));
    }

    private static void CreationCleanup(string root)
    {
        string folder = Path.Combine(root, "failed");
        var hooks = new ProjectFileAccess.FileAccessHooks { BeforeTransactionCommit = () => throw new IOException("injected") };
        Expect<IOException>(() => MechProject.CreatePendingInternal(folder, "before", null, hooks));
        Require(!Directory.Exists(folder) || !Directory.EnumerateFileSystemEntries(folder).Any(),
            "Failed creation left a lock or partial project that blocks example creation.");
        string template = Path.Combine(root, "template");
        Active(template);
        File.Move(Path.Combine(template, "project.json"), Path.Combine(template, "project.example.json"));
        Require(!MechProject.Create(folder, template).IsPending, "Example retry after failed creation was blocked.");
    }

    private static void NoopSave(string root)
    {
        var project = Active(root);
        string path = Path.Combine(root, ".studio-write.lock");
        File.Delete(path);
        project.Save();
        Require(!File.Exists(path), "No-op Save created a writer lock.");
        using var pinned = ProjectFileAccess.PinDirectory(root);
        using var writer = ProjectFileAccess.AcquireWriterLock(pinned);
        project.Save();
    }

    private static void ActiveHooks(string root)
    {
        var project = Active(root);
        project.SetModel("after");
        int reads = 0, writes = 0;
        project.SaveInternal(new ProjectFileAccess.FileAccessHooks {
            BeforeLeafOpen = _ => reads++, AfterTempWriteBeforePublish = (_, _) => writes++ });
        Require(reads > 0 && writes == 1, "Active save did not forward read/write hooks.");
    }

    private static void ExactIdentities(string root)
    {
        Expect<ArgumentException>(() => MechProject.CreatePending(Path.Combine(root, "bad"), "orion\n"));
        var project = MechProject.CreatePending(Path.Combine(root, "valid"), "before");
        Expect<ArgumentException>(() => project.SetModel("orion\n"));
        project.Loadout!["definition_sha256"] = new string('a', 64) + "\n";
        Expect<InvalidDataException>(project.Save);
        project.Loadout["definition_sha256"] = new string('a', 64);
        project.Loadout["configurations"]!["_pilot\n"] = new JsonObject();
        Expect<InvalidDataException>(project.Save);
    }

    private static void ImmutableEnvironment()
    {
        if (DonorImportFeature.ChildEnvironment is IDictionary<string, string?> dictionary)
            Expect<NotSupportedException>(() => dictionary[DonorImportFeature.EnvironmentVariable] = "invalid");
        Require(DonorImportFeature.ChildEnvironment[DonorImportFeature.EnvironmentVariable]
            == (DonorImportFeature.Enabled ? "1" : "0"), "Child environment is mutable.");
    }

    private static void ArrayDiagnostics()
    {
        var method = typeof(JsonFieldWriter).GetMethod("FindCommaBetween", BindingFlags.NonPublic | BindingFlags.Static)!;
        foreach (string text in new[] { "  ", ",," })
        {
            byte[] bytes = Encoding.UTF8.GetBytes(text);
            try { method.Invoke(null, [bytes, 0, bytes.Length]); throw new Exception("Invalid delimiters were accepted."); }
            catch (TargetInvocationException error) when (error.InnerException is InvalidDataException invalid)
            {
                Require(invalid.Message.Contains("between JSON items"), "Array diagnostic still names object members.");
            }
        }
    }

    private static MechProject Active(string folder)
    {
        Directory.CreateDirectory(folder);
        File.WriteAllText(Path.Combine(folder, "studio.json"), "{\"version\":1,\"type\":\"mech\",\"state\":\"active\"}");
        File.WriteAllText(Path.Combine(folder, "project.json"), "{\"version\":1,\"model\":\"before\",\"lods\":[{},{}]}");
        return MechProject.Open(folder);
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static T Expect<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T error) { return error; }
        throw new Exception($"Expected {typeof(T).Name}.");
    }
}
