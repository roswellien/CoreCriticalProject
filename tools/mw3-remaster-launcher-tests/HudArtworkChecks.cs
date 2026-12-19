using System.Buffers.Binary;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncherTests;

// Typed HUD rules had no launcher unit coverage. Build authored packs so the normal
// file-table check, typed dispatch and install path all see the same bytes.
internal static class HudArtworkChecks
{
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private sealed class Fixture : IDisposable
    {
        private readonly DirectoryInfo temporary =
            Directory.CreateTempSubdirectory("MW3HudChecks-");
        public string Folder { get; }
        public JsonObject Manifest { get; }
        public JsonObject Registry { get; set; }
        public JsonObject Binding => Manifest["visuals"]![1]!.AsObject();

        public Fixture()
        {
            Folder = Path.Combine(temporary.FullName, "pack");
            var source = Path.Combine(PackContractChecks.FindRepositoryRoot(),
                "tests", "fixtures", "packs", "valid", "hud-named-artwork");
            foreach (var file in Directory.EnumerateFiles(source, "*", SearchOption.AllDirectories))
            {
                var target = Path.Combine(Folder, Path.GetRelativePath(source, file));
                Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                File.Copy(file, target);
            }
            Manifest = JsonNode.Parse(File.ReadAllText(
                Path.Combine(Folder, "pack.json")))!.AsObject();
            Registry = JsonNode.Parse(File.ReadAllText(
                Path.Combine(Folder, "ui/hud.json")))!.AsObject();
        }

        public void Write(string path, byte[] bytes)
        {
            var target = Path.Combine(Folder, path);
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            File.WriteAllBytes(target, bytes);
        }

        public void Save(byte[] rawRegistry = null)
        {
            Write("ui/hud.json", rawRegistry ?? Encoding.UTF8.GetBytes(Registry.ToJsonString()));
            var previous = Manifest["files"]!.AsObject();
            var table = new JsonObject();
            foreach (var file in Directory.EnumerateFiles(Folder, "*", SearchOption.AllDirectories))
            {
                var relative = Path.GetRelativePath(Folder, file).Replace('\\', '/');
                if (relative == "pack.json") continue;
                using var stream = File.OpenRead(file);
                var entry = new JsonObject
                {
                    ["bytes"] = stream.Length,
                    ["sha256"] = Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant()
                };
                if (previous[relative] is JsonObject old &&
                    old.TryGetPropertyValue("format", out var format))
                    entry["format"] = format?.DeepClone();
                table[relative] = entry;
            }
            Manifest["files"] = table;
            SaveManifest();
        }

        public void SaveManifest() => File.WriteAllText(Path.Combine(Folder, "pack.json"),
            Manifest.ToJsonString());

        public List<PackProblem> Problems(long registryLimit = 1_048_576,
            long decodedLimit = 536_870_912, string folder = null)
        {
            var check = typeof(PackCheck).GetMethod("CheckPack", BindingFlags.NonPublic |
                BindingFlags.Static, new[] { typeof(string), typeof(long), typeof(long) })!;
            return (List<PackProblem>)check.Invoke(null,
                new object[] { folder ?? Folder, registryLimit, decodedLimit })!;
        }

        public void Expect(string label, string[] codes, long registryLimit = 1_048_576,
            long decodedLimit = 536_870_912, string folder = null)
        {
            var problems = Problems(registryLimit, decodedLimit, folder);
            Require(problems.Select(problem => problem.Code).SequenceEqual(codes),
                $"HUD {label}: expected [{string.Join(", ", codes)}], got " +
                string.Join("; ", problems.Select(problem => problem.Line)));
        }

        public void Install(string expectedCode = null)
        {
            var archive = Path.Combine(temporary.FullName, Guid.NewGuid() + ".mw3pack");
            var library = Path.Combine(temporary.FullName, Guid.NewGuid().ToString());
            ZipFile.CreateFromDirectory(Folder, archive);
            try
            {
                var installed = PackStorage.Install(library, archive);
                Require(expectedCode == null, "Typed-broken pack installed: " + expectedCode);
                Require(Directory.Exists(installed.DirectoryPath),
                    "Valid named HUD pack was not installed.");
            }
            catch (InvalidDataException error)
            {
                Require(expectedCode != null && error.Message.StartsWith(expectedCode + ":",
                    StringComparison.Ordinal), "Typed install diagnostic: " + error.Message);
                Require(!Directory.EnumerateDirectories(library).Any(),
                    "Failed typed installation left a library folder.");
            }
        }

        public void Dispose() => temporary.Delete(recursive: true);
    }

    private static byte[] Image(uint width = 2, uint height = 2, float[] uvs = null)
    {
        var bytes = new byte[checked(28 + (int)(width * height * 4))];
        "MW3H"u8.CopyTo(bytes);
        BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(4), width);
        BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(8), height);
        uvs ??= new float[] { 0, 0, 1, 1 };
        for (int index = 0; index < 4; index++)
            BinaryPrimitives.WriteSingleLittleEndian(bytes.AsSpan(12 + index * 4), uvs[index]);
        return bytes;
    }

    private static JsonObject Record(string name, string image) => new()
    {
        ["name"] = name, ["image"] = image
    };

    private sealed class HeaderOnlyStream : Stream
    {
        private readonly MemoryStream content;
        private readonly long fileSize;
        public int BytesRead { get; private set; }
        public HeaderOnlyStream(byte[] header, long fileSize)
        {
            content = new MemoryStream(header);
            this.fileSize = fileSize;
        }
        public override bool CanRead => true;
        public override bool CanSeek => false;
        public override bool CanWrite => false;
        public override long Length => fileSize;
        public override long Position
        {
            get => content.Position;
            set => throw new NotSupportedException();
        }
        public override int Read(Span<byte> buffer)
        {
            Require(buffer.Length == 28 && BytesRead == 0, "Image check read beyond its header.");
            int count = content.Read(buffer);
            BytesRead += count;
            return count;
        }
        public override int Read(byte[] buffer, int offset, int count) =>
            Read(buffer.AsSpan(offset, count));
        public override void Flush() => throw new NotSupportedException();
        public override long Seek(long offset, SeekOrigin origin) =>
            throw new NotSupportedException();
        public override void SetLength(long value) => throw new NotSupportedException();
        public override void Write(byte[] buffer, int offset, int count) =>
            throw new NotSupportedException();
        protected override void Dispose(bool disposing)
        {
            if (disposing) content.Dispose();
            base.Dispose(disposing);
        }
    }

    private static void HeaderReadAndCatalogue()
    {
        var header = Image()[..28];
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(4), 8192);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(8), 8192);
        const long decodedBytes = 8192L * 8192 * 4;
        using var stream = new HeaderOnlyStream(header, 28 + decodedBytes);
        var validate = typeof(PackCheck).GetMethod("ValidateHudImageHeader",
            BindingFlags.Static | BindingFlags.NonPublic)!;
        Require((long)validate.Invoke(null, new object[] { stream })! == decodedBytes &&
            stream.BytesRead == 28, "Image validation did not use only the header and file size.");

        using var schema = (JsonDocument)typeof(PackCheck).GetMethod("LoadHudSchemaDocument",
            BindingFlags.Static | BindingFlags.NonPublic)!.Invoke(null, null)!;
        var names = schema.RootElement.GetProperty("$defs").GetProperty("artwork_name")
            .GetProperty("enum").EnumerateArray().Select(name => name.GetString()!).ToArray();
        Require(names.Length == 98, "Embedded HUD catalogue must contain 98 names.");
        using var pack = new Fixture();
        pack.Registry["artwork"] = new JsonArray(names.Select(name =>
            (JsonNode)Record(name, "ui/compass-frame.rgba")).ToArray());
        pack.Save();
        pack.Expect("entire embedded catalogue and shared image", Array.Empty<string>(),
            decodedLimit: 16);
    }

    private static void BindingRules()
    {
        using (var pack = new Fixture())
        {
            pack.Expect("legacy menu plus typed HUD", Array.Empty<string>());
            pack.Install();
            pack.Binding.Remove("options");
            pack.Save(Encoding.UTF8.GetBytes("not a named registry"));
            pack.Expect("untyped registry remains legacy", Array.Empty<string>());
        }
        foreach (var profile in new[] { "\"future-hud\"", "null", "false", "1", "[]", "{}" })
        {
            using var pack = new Fixture();
            pack.Binding["lod"] = 99;
            pack.Binding["target"] = 3;
            pack.Binding["name"] = null;
            pack.Binding["files"] = new JsonObject();
            pack.Binding["extra"] = true;
            pack.Binding["options"] = JsonNode.Parse(
                "{\"hud_profile\":" + profile + ",\"extra\":true}");
            pack.Save();
            pack.Expect("profile before binding " + profile, new[] { "hud-profile-unsupported" });
            pack.Install("hud-profile-unsupported");
        }
        foreach (var fault in new[] { "{\"lod\":0}", "{\"name\":\"named\"}",
            "{\"target\":\"world:c1\"}",
            "{\"options\":{\"hud_profile\":\"modular-hud-v1\",\"extra\":true}}",
            "{\"files\":{}}", "{\"extra\":true}", "{\"kind\":\"music\"}",
            "{\"kind\":null}", "{\"needs_gameplay\":\"yes\"}", "{\"files\":3}" })
        {
            using var pack = new Fixture();
            foreach (var field in JsonNode.Parse(fault)!.AsObject())
                pack.Binding[field.Key] = field.Value?.DeepClone();
            pack.Save();
            pack.Expect("closed binding " + fault, new[] { "hud-binding-invalid" });
            pack.Install("hud-binding-invalid");
        }
        foreach (var missing in new[] { "target", "kind", "files" })
        {
            using var pack = new Fixture();
            pack.Binding.Remove(missing);
            pack.Save();
            pack.Expect("missing binding " + missing, new[] { "hud-binding-invalid" });
            pack.Install("hud-binding-invalid");
            pack.Binding["options"]!["hud_profile"] = "future-hud";
            pack.Save();
            pack.Expect("unsupported and missing " + missing, new[] { "hud-profile-unsupported" });
        }
        using (var pack = new Fixture())
        {
            pack.Binding["needs_gameplay"] = true;
            pack.Save();
            pack.Expect("needs gameplay", new[] { "visual-needs-gameplay" });
        }
        foreach (var path in new[] { "ui/hud.json", "ui/other.json" })
        {
            using var pack = new Fixture();
            var duplicate = pack.Binding.DeepClone();
            duplicate["files"]!["registry"] = path;
            pack.Manifest["visuals"]!.AsArray().Add(duplicate);
            pack.Save();
            pack.Expect("profile duplicate " + path, new[] { "visual-duplicate-binding" });
        }
        using (var pack = new Fixture())
        {
            var valid = pack.Binding.DeepClone();
            pack.Binding["kind"] = "music";
            pack.Manifest["visuals"]!.AsArray().Add(valid);
            pack.Save();
            pack.Expect("invalid supported binding still reserves profile",
                new[] { "hud-binding-invalid", "visual-duplicate-binding" });
        }
        foreach (var field in new[] { "visuals/1", "visuals/1/extra", "visuals/11" })
        {
            using var pack = new Fixture();
            pack.Manifest[field] = true;
            pack.Save();
            pack.Expect("unescaped path collision " + field, new[] { "manifest-unknown-field" });
            // The guard disables every skip, including an otherwise deferred type fault.
            pack.Binding["target"] = 3;
            pack.Save();
            pack.Expect("collision disables all skips",
                new[] { "manifest-invalid", "manifest-unknown-field" });
        }
    }

    private static void RegistryRules()
    {
        foreach (var raw in new[] { "[]", "null", "\"text\"", "123", "{}",
            "{\"profile\":\"modular-hud-v1\",\"artwork\":[]}",
            "{\"schema_version\":1,\"artwork\":[]}" })
        {
            using var pack = new Fixture();
            pack.Save(Encoding.UTF8.GetBytes(raw));
            pack.Expect("nonobject or versionless registry " + raw,
                new[] { "hud-registry-invalid" });
        }
        foreach (var raw in new[] { "{\"schema_version\":2}", "{\"profile\":\"future-hud\"}",
            "{\"schema_version\":true}", "{\"schema_version\":1.0}", "{\"schema_version\":1e0}",
            "{\"schema_version\":null}", "{\"profile\":false}" })
        {
            using var pack = new Fixture();
            pack.Save(Encoding.UTF8.GetBytes(raw));
            pack.Expect("independent unsupported registry field " + raw,
                new[] { "hud-registry-unsupported" });
        }
        using (var pack = new Fixture())
        {
            var valid = pack.Registry.ToJsonString();
            var faults = new List<byte[]> { new byte[] { 0xff }, Encoding.UTF8.GetBytes("{"),
                Encoding.UTF8.GetBytes("\ufeff" + valid),
                Encoding.UTF8.GetBytes(valid.Replace("\"schema_version\":1",
                    "\"schema_version\":1,\"schema_version\":1")),
                Encoding.UTF8.GetBytes(valid.Replace("\"compass/frame\"",
                    "\"compass/frame\",\"name\":\"heat/bar\"")) };
            faults.AddRange(new[] { "NaN", "Infinity", "-Infinity" }.Select(number =>
                Encoding.UTF8.GetBytes(valid.Replace("\"artwork\":",
                    "\"bad\":" + number + ",\"artwork\":"))));
            faults.Add(Encoding.UTF8.GetBytes(new string('[', 100_000) + new string(']', 100_000)));
            foreach (var fault in faults)
            {
                pack.Save(fault);
                pack.Expect("strict registry JSON", new[] { "hud-registry-invalid" });
            }
        }
        foreach (var fault in new[] { "{\"pieces\":[]}", "{\"elements\":[]}", "{\"artwork\":[]}",
            "{\"artwork\":[{\"name\":3,\"image\":\"ui/no.rgba\"}]}",
            "{\"artwork\":[{\"name\":\"heat/bar\",\"image\":3}]}",
            "{\"artwork\":[{\"name\":\"unknown\",\"image\":\"ui/no.rgba\",\"extra\":1}]}" })
        {
            using var pack = new Fixture();
            foreach (var field in JsonNode.Parse(fault)!.AsObject())
                pack.Registry[field.Key] = field.Value?.DeepClone();
            pack.Save();
            pack.Expect("closed registry " + fault, new[] { "hud-registry-invalid" });
            pack.Registry["schema_version"] = 2;
            pack.Save();
            pack.Expect("registry support before shape", new[] { "hud-registry-unsupported" });
        }
        using (var pack = new Fixture())
        {
            pack.Registry["artwork"] = new JsonArray(Enumerable.Range(0, 99)
                .Select(_ => (JsonNode)Record("unknown", "ui/no.rgba")).ToArray());
            pack.Save();
            pack.Expect("record count before duplicate", new[] { "hud-registry-invalid" });
            pack.Registry["artwork"] = new JsonArray(Record("unknown", "ui/no.rgba"),
                Record("unknown", "ui/no.rgba"));
            pack.Save();
            pack.Expect("duplicates before name and resource", new[] { "hud-artwork-duplicate" });
            pack.Registry["artwork"] = new JsonArray(Record("unknown", "ui/no.rgba"),
                Record("heat/bar", "ui/no.rgba"), Record("compass/frame", "ui/compass-frame.rgba"));
            pack.Save();
            pack.Expect("record name order", new[] { "hud-resource-invalid", "hud-name-unknown" });
            var message = pack.Problems()[0].Message;
            Require(message.Contains("visual 1, ui/hud.json") && message.Contains("heat/bar") &&
                message.Contains("ui/no.rgba"),
                "Record error does not locate the artwork: " + message);
        }
        using (var pack = new Fixture())
        {
            File.WriteAllText(Path.Combine(pack.Folder, "pack.json"),
                new string('[', 100_000) + new string(']', 100_000));
            pack.Expect("deep manifest", new[] { "manifest-invalid" });
        }
    }

    private static void ResourceRules()
    {
        foreach (var image in new[] { "../outside.rgba", "ui/CON.rgba", "ui/.rgba", "ui/a.RGBA",
            "ui/a\x7f.rgba", "ui/no.rgba", "ui/a.rgba\n", new string('a', 241) + ".rgba" })
        {
            using var pack = new Fixture();
            pack.Registry["artwork"]![0]!["image"] = image;
            pack.Save();
            pack.Expect("image spelling " + image, new[] { "hud-resource-invalid" });
        }
        // Exercise the schema's pattern with .NET's engine, including dots in folders.
        // These are also accepted by Python re; the stem must still be nonempty.
        foreach (var image in new[] { "ui/v1.2/heat.rgba", "ui/v1.2/x/heat.rgba",
            "ui/\U0001f600.rgba" })
        {
            using var pack = new Fixture();
            pack.Write(image, Image());
            pack.Manifest["files"]![image] = new JsonObject { ["format"] = "MW3H-v1" };
            pack.Registry["artwork"]![0]!["image"] = image;
            pack.Save();
            pack.Expect("schema pattern accepted path " + image, Array.Empty<string>());
        }
        foreach (var format in new[] { "missing", "RGBA8" })
        {
            using var pack = new Fixture();
            var entry = pack.Manifest["files"]!["ui/compass-frame.rgba"]!.AsObject();
            if (format == "missing") entry.Remove("format");
            else entry["format"] = format;
            pack.Save();
            pack.Expect("required image format", new[] { "hud-resource-invalid" });
            File.Delete(Path.Combine(pack.Folder, "ui/compass-frame.rgba"));
            pack.Expect("missing image before format", new[] { "file-missing" });
        }
        using (var pack = new Fixture())
        {
            File.Delete(Path.Combine(pack.Folder, "ui/hud.json"));
            pack.Expect("declared missing registry", new[] { "file-missing" });
        }
        using (var pack = new Fixture())
        {
            pack.Binding["files"]!["registry"] = "ui/missing.json";
            pack.Save();
            pack.Expect("undeclared registry", new[] { "visual-file-undeclared" });
        }
        using (var pack = new Fixture())
        {
            var image = Path.Combine(pack.Folder, "ui/compass-frame.rgba");
            File.Delete(image);
            Directory.CreateDirectory(image);
            pack.Expect("directory as image", new[] { "file-missing", "hud-resource-invalid" });
        }
        var valid = Image();
        var faults = new List<byte[]> { valid[..27], valid[..^1],
            valid.Concat(new byte[1]).ToArray() };
        var badMagic = valid.ToArray();
        "RGBA"u8.CopyTo(badMagic);
        faults.Add(badMagic);
        foreach (var dimensions in new[] { (0u, 2u), (2u, 0u), (8193u, 2u), (2u, 8193u) })
        {
            var header = valid[..28];
            BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(4), dimensions.Item1);
            BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(8), dimensions.Item2);
            faults.Add(header);
        }
        var bigEndian = valid.ToArray();
        BinaryPrimitives.WriteUInt32BigEndian(bigEndian.AsSpan(4), 2);
        BinaryPrimitives.WriteUInt32BigEndian(bigEndian.AsSpan(8), 2);
        faults.Add(bigEndian);
        for (int component = 0; component < 4; component++)
        {
            foreach (var number in new[] { float.NaN, float.PositiveInfinity,
                float.NegativeInfinity })
            {
                var uvs = new float[] { 0, 0, 1, 1 };
                uvs[component] = number;
                faults.Add(Image(uvs: uvs));
            }
        }
        foreach (var uvs in new[] { new float[] { -.1f, 0, 1, 1 }, new float[] { 0, -.1f, 1, 1 },
            new float[] { 0, 0, 1.1f, 1 }, new float[] { 0, 0, 1, 1.1f },
            new float[] { .5f, 0, .5f, 1 }, new float[] { 0, .5f, 1, .5f },
            new float[] { .7f, 0, .3f, 1 }, new float[] { 0, .7f, 1, .3f } })
            faults.Add(Image(uvs: uvs));
        using (var pack = new Fixture())
        {
            int index = 0;
            foreach (var fault in faults)
            {
                pack.Write("ui/compass-frame.rgba", fault);
                pack.Save();
                pack.Expect("MW3H fault " + index++, new[] { "hud-resource-invalid" });
            }
            pack.Write("ui/compass-frame.rgba",
                Image(1, 1, new float[] { .25f, .25f, .75f, .75f }));
            pack.Save();
            pack.Expect("one pixel with UV crop", Array.Empty<string>());
        }
    }

    private static void Limits()
    {
        using var pack = new Fixture();
        pack.Save(Encoding.UTF8.GetBytes(new string('x', 110)));
        pack.Expect("registry size before parse", new[] { "hud-limit-exceeded" },
            registryLimit: 100);
        pack.Save();
        var size = new FileInfo(Path.Combine(pack.Folder, "ui/hud.json")).Length;
        pack.Expect("inclusive registry limit", Array.Empty<string>(), registryLimit: size);
        pack.Write("ui/small.rgba", Image(1, 1));
        pack.Write("ui/other.rgba", Image(1, 1));
        foreach (var path in new[] { "ui/small.rgba", "ui/other.rgba" })
            pack.Manifest["files"]![path] = new JsonObject { ["format"] = "MW3H-v1" };
        pack.Registry["artwork"] = new JsonArray(Record("heat/meter", "ui/small.rgba"),
            Record("heat/bar", "ui/other.rgba"), Record("coolant/frame", "ui/compass-frame.rgba"),
            Record("compass/frame", "ui/small.rgba"));
        pack.Save();
        pack.Expect("sort, reuse, and continue after limit", new[] { "hud-limit-exceeded" },
            decodedLimit: 8);
        Require(pack.Problems(decodedLimit: 8)[0].Message.Contains("coolant/frame"),
            "Decoded limit was charged in array order.");
        pack.Expect("inclusive decoded limit", Array.Empty<string>(), decodedLimit: 24);
        pack.Manifest["files"]!["ui/compass-frame.rgba"]!.AsObject().Remove("format");
        pack.SaveManifest();
        pack.Expect("invalid record charges nothing", new[] { "hud-resource-invalid" },
            decodedLimit: 8);
    }

    private static void Links()
    {
        foreach (var registryLink in new[] { true, false })
        {
            using var pack = new Fixture();
            string linkedFolder;
            if (registryLink) linkedFolder = Path.Combine(pack.Folder, "ui");
            else
            {
                pack.Write("ui/images/compass.rgba", Image());
                pack.Manifest["files"]!["ui/images/compass.rgba"] =
                    new JsonObject { ["format"] = "MW3H-v1" };
                pack.Registry["artwork"]![0]!["image"] = "ui/images/compass.rgba";
                pack.Save();
                linkedFolder = Path.Combine(pack.Folder, "ui/images");
            }
            var target = Path.Combine(Path.GetDirectoryName(pack.Folder)!, "target");
            Directory.Move(linkedFolder, target);
            PackEntryTickChecks.CreateJunction(linkedFolder, target);
            try
            {
                pack.Expect("HUD parent junction", new[] {
                    registryLink ? "hud-registry-invalid" : "hud-resource-invalid" });
            }
            finally { Directory.Delete(linkedFolder); }
        }
        foreach (var linked in new[] { "ui/hud.json", "ui/compass-frame.rgba" })
        {
            using var pack = new Fixture();
            var path = Path.Combine(pack.Folder, linked);
            // Keep targets inside the task's temporary folder, outside this pack.
            var target = Path.Combine(Path.GetDirectoryName(pack.Folder)!, "target");
            File.Move(path, target);
            try { File.CreateSymbolicLink(path, target); }
            catch (Exception error) when (error is UnauthorizedAccessException or IOException)
            {
                Console.WriteLine("NOT RUN HUD file link (no symlink privilege): " + error.Message);
                continue;
            }
            try
            {
                pack.Expect("linked HUD file " + linked, new[] {
                    linked.EndsWith(".json") ? "hud-registry-invalid" : "hud-resource-invalid" });
            }
            finally { File.Delete(path); }
        }
    }

    // The link walk must stop at the pack folder however the folder path is spelled.
    // A pack that sits below a junction is not itself a linked HUD file.
    private static void PackBelowJunctionWithTrailingSeparator()
    {
        using var pack = new Fixture();
        // The junction lives in its own folder: one inside its own target would be a
        // cycle on disk if this test were stopped before the cleanup below.
        var junctionHome = Directory.CreateTempSubdirectory("MW3HudJunction-");
        var junction = Path.Combine(junctionHome.FullName, "junction");
        PackEntryTickChecks.CreateJunction(junction, Path.GetDirectoryName(pack.Folder)!);
        try
        {
            var throughJunction = Path.Combine(junction, "pack");
            pack.Expect("pack below a junction", Array.Empty<string>(),
                folder: throughJunction);
            pack.Expect("pack below a junction, trailing separator", Array.Empty<string>(),
                folder: throughJunction + Path.DirectorySeparatorChar);
        }
        finally
        {
            // Remove the junction itself first; a recursive delete must not follow it.
            Directory.Delete(junction);
            junctionHome.Delete();
        }
    }

    // The registry is read in 64 KiB pieces, so one larger than a piece must still be
    // read whole. JSON allows trailing white space, which makes a large valid registry.
    private static void RegistryLargerThanOneReadPiece()
    {
        using var pack = new Fixture();
        var padded = pack.Registry.ToJsonString() + new string(' ', 200_000);
        pack.Save(Encoding.UTF8.GetBytes(padded));
        pack.Expect("registry larger than one read piece", Array.Empty<string>());
    }

    private static void UnsupportedProfileDoesNotCountAsTheOneHudBinding()
    {
        using var pack = new Fixture();
        var unsupported = pack.Binding.DeepClone().AsObject();
        unsupported["options"]!["hud_profile"] = "future-hud";
        // Put the unsupported binding first: it must not make the valid one a duplicate.
        pack.Manifest["visuals"]!.AsArray().Insert(1, unsupported);
        pack.Save();
        pack.Expect("unsupported profile before a valid one",
            new[] { "hud-profile-unsupported" });
    }

    private static void UnreadableFiles()
    {
        foreach (var path in new[] { "pack.json", "ui/hud.json", "ui/compass-frame.rgba" })
        {
            using var pack = new Fixture();
            using var locked = new FileStream(Path.Combine(pack.Folder, path), FileMode.Open,
                FileAccess.Read, FileShare.None);
            // The existing file-table check reports an unreadable payload as file-missing.
            // The HUD check must also report its own read error and never throw.
            var codes = path == "pack.json" ? new[] { "manifest-invalid" } :
                new[] { "file-missing", path.EndsWith(".json") ?
                    "hud-registry-invalid" : "hud-resource-invalid" };
            pack.Expect("unreadable " + path, codes);
            if (path == "ui/hud.json")
                pack.Expect("oversized registry before open",
                    new[] { "file-missing", "hud-limit-exceeded" }, registryLimit: 10);
        }
    }

    public static void Run()
    {
        BindingRules();
        RegistryRules();
        ResourceRules();
        Limits();
        HeaderReadAndCatalogue();
        Links();
        PackBelowJunctionWithTrailingSeparator();
        RegistryLargerThanOneReadPiece();
        UnsupportedProfileDoesNotCountAsTheOneHudBinding();
        UnreadableFiles();
        Console.WriteLine(
            "Typed HUD binding, registry, MW3H, limits and installation checks passed.");
    }
}
