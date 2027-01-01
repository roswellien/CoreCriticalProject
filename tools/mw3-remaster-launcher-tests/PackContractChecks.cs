using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text.Json;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncherTests
{
    /// <summary>
    /// Verification and regression checks for Contract 1 pack checks and schema 3 pack lifecycle (#646).
    /// Tests Contract 1 check against tests/fixtures/packs/expected.json, install of valid packs,
    /// rejection of broken packs with correct problem codes, staging cleanup, uninstall,
    /// UI display ("what it provides" and "no update source"), and --pack-library argument passing.
    /// </summary>
    public static class PackContractChecks
    {
        private static void Assert(bool condition, string message)
        {
            if (!condition) throw new Exception(message);
        }

        public static string FindRepositoryRoot()
        {
            for (var dir = new DirectoryInfo(AppDomain.CurrentDomain.BaseDirectory); dir != null; dir = dir.Parent)
            {
                var marker = Path.Combine(dir.FullName, "tests", "fixtures", "packs", "expected.json");
                if (File.Exists(marker)) return dir.FullName;
            }

            // Also try current directory
            for (var dir = new DirectoryInfo(Directory.GetCurrentDirectory()); dir != null; dir = dir.Parent)
            {
                var marker = Path.Combine(dir.FullName, "tests", "fixtures", "packs", "expected.json");
                if (File.Exists(marker)) return dir.FullName;
            }

            throw new FileNotFoundException("Cannot find repository root containing tests/fixtures/packs/expected.json.");
        }

        private static void CreateArchiveFromDirectory(string sourceFolder, string targetZipPath)
        {
            if (File.Exists(targetZipPath)) File.Delete(targetZipPath);
            using var archive = ZipFile.Open(targetZipPath, ZipArchiveMode.Create);
            var dirInfo = new DirectoryInfo(sourceFolder);
            foreach (var file in dirInfo.EnumerateFiles("*", SearchOption.AllDirectories))
            {
                var relativePath = Path.GetRelativePath(sourceFolder, file.FullName).Replace('\\', '/');
                var entry = archive.CreateEntry(relativePath);
                using var entryStream = entry.Open();
                using var fileStream = file.OpenRead();
                fileStream.CopyTo(entryStream);
            }
        }

        public static void CheckEmbeddedSchema()
        {
            var temporary = Directory.CreateTempSubdirectory("MW3EmbeddedPack-");
            try
            {
                using var schema = PackCheck.LoadSchemaDocument();
                Assert(schema.RootElement.GetProperty("properties").GetProperty("schema_version")
                    .GetProperty("const").GetInt32() == 3, "Embedded schema is not version 3.");
                var kindTable = (System.Collections.IDictionary)typeof(PackCheck).GetField("VisualKinds",
                    System.Reflection.BindingFlags.Static | System.Reflection.BindingFlags.NonPublic)!.GetValue(null)!;
                var schemaKinds = schema.RootElement.GetProperty("$defs").GetProperty("visual")
                    .GetProperty("properties").GetProperty("kind").GetProperty("enum")
                    .EnumerateArray().Select(kind => kind.GetString()!).OrderBy(kind => kind);
                Assert(schemaKinds.SequenceEqual(kindTable.Keys.Cast<string>().OrderBy(kind => kind)),
                    "Embedded visual kinds and the launcher's kind table disagree.");
                File.WriteAllText(Path.Combine(temporary.FullName, "pack.json"),
                    """{"schema_version":3,"game_id":"mw3","id":"embedded-test","name":"Embedded test","version":"1.0.0","files":{}}""");
                Assert(PackCheck.CheckPack(temporary.FullName).Count == 0,
                    "Installed launcher could not validate using its embedded schema.");
                Console.WriteLine("Embedded schema loaded and validated an authored pack.");
            }
            finally { temporary.Delete(recursive: true); }
        }

        private static void CheckSchemaSubset()
        {
            void Check(string valueJson, string schemaJson, params string[] keywords)
            {
                using var value = JsonDocument.Parse(valueJson);
                using var schema = JsonDocument.Parse(schemaJson);
                var actual = JsonSchemaSubset.FindViolations(value.RootElement, schema.RootElement)
                    .Select(violation => violation.Keyword);
                Assert(actual.SequenceEqual(keywords), $"Schema subset mismatch for {valueJson} against {schemaJson}.");
            }
            Check("1.0", """{"type":"integer"}""", "type");
            Check("1e0", """{"type":"integer"}""", "type");
            Check("18446744073709551616", """{"type":"integer","minimum":0}""");
            Check("0.0", """{"enum":[0,1]}""", "enum");
            Check("true", """{"type":"number"}""", "type");
            Check("true", """{"const":1}""", "const");
            Check("[]", """{"type":"array","minItems":1}""", "minItems");
            Check("[1,1]", """{"maxItems":1,"uniqueItems":true}""", "maxItems", "uniqueItems");
            Check("[[1],[true]]", """{"uniqueItems":true}""", "uniqueItems");
            Check("[1,1.0]", """{"uniqueItems":true}""");
            Check("[false]", """{"items":{"type":"string"}}""", "type");
            Check("9007199254740992", """{"minimum":9007199254740993}""", "minimum");
            Check("[[9007199254740993],[9007199254740992.0]]", """{"uniqueItems":true}""");
            Check("-1", """{"minimum":0}""", "minimum");
            Check("2", """{"maximum":1}""", "maximum");
            Check("1e400", """{"maximum":1}""", "maximum");
            Check("-1e400", """{"minimum":0}""", "minimum");
            Check("{}", """{"required":["name"]}""", "required");
            Check("{\"typo\":1}", """{"additionalProperties":false}""", "additionalProperties");
            Check("{\"value\":1}", """{"additionalProperties":{"type":"string"}}""", "type");
            Check("\"ab\"", """{"minLength":3,"pattern":"^[0-9]+$"}""", "minLength", "pattern");
            Check("\"ab\"", """{"maxLength":1}""", "maxLength");
            Check("\"\U0001F600\"", """{"minLength":1,"maxLength":1}""");
            Check("1", """{"$ref":"#/$defs/text","$defs":{"text":{"type":"string"}}}""", "type");
            Assert(!PackCheck.TargetIsWellFormed("game:mw3\n"), "Target grammar accepted a trailing newline.");
            Assert(!PackCheck.PathIsSafe("a/CON.txt"), "Path grammar accepted a device name.");
            var deviceNames = (System.Text.RegularExpressions.Regex)typeof(PackCheck).GetField("WindowsDeviceName",
                System.Reflection.BindingFlags.Static | System.Reflection.BindingFlags.NonPublic)!.GetValue(null)!;
            Assert(!deviceNames.IsMatch("CON\n"), "Device matcher depends on prior control-character validation.");
            Assert(PackCheck.PathIsSafe(new string('a', 239) + "\U0001F600"), "Path length counted UTF-16 units.");
            using var unsupported = JsonDocument.Parse("""{"not_a_keyword":true}""");
            using var item = JsonDocument.Parse("1");
            try { JsonSchemaSubset.FindViolations(item.RootElement, unsupported.RootElement); }
            catch (UnsupportedSchemaException) { return; }
            throw new Exception("Unknown schema keywords were silently ignored.");
        }

        private static void CheckLegacyManifestBehavior()
        {
            var temporary = Directory.CreateTempSubdirectory("MW3LegacyManifest-");
            try
            {
                var path = Path.Combine(temporary.FullName, "pack.json");
                void Reject(string json, string message)
                {
                    File.WriteAllText(path, json);
                    try { PackStorage.ReadManifest(path); }
                    catch (InvalidDataException error)
                    {
                        Assert(error.Message == message, $"Legacy message changed: '{error.Message}'.");
                        return;
                    }
                    throw new Exception("Invalid legacy manifest was accepted.");
                }
                foreach (var version in new[] { 1, 2 })
                {
                    Reject($"{{\"schema_version\":{version},\"id\":\"../bad\"}}", "Invalid pack ID.");
                    Reject($"{{\"schema_version\":{version},\"id\":\"test\",\"id\":\"test\"}}", "Duplicate JSON property.");
                }
                Reject("""{"schema_version":2,"id":"test"}""", "Unsupported prepared-native pack contract.");
                Reject("""{"schema_version":4,"id":"test"}""", "Unsupported pack schema.");
                File.WriteAllText(path, """{"schema_version":1,"id":"legacy.test","unknown":"still allowed"}""");
                Assert(PackStorage.ReadManifest(path).SchemaVersion == 1, "Schema 1 gained schema 3 restrictions.");
                var legacyExtras = "\"gameplay\":42,\"visuals\":false,\"provides\":{\"skins\":false,\"weapons\":1}";
                File.WriteAllText(path, "{\"schema_version\":1,\"id\":\"legacy.test\"," + legacyExtras + "}");
                Assert(PackStorage.ReadManifest(path).Gameplay == null, "Schema 1 stopped ignoring unknown metadata.");
                File.WriteAllText(path, "{\"schema_version\":2,\"id\":\"legacy.test\"," + legacyExtras +
                    ",\"native_payload\":{\"profile\":\"prepared-native-v1\",\"path_base\":\"pack-root\",\"registry\":\"models/models.json\"}," +
                    "\"files\":{\"models/models.json\":{\"bytes\":0,\"sha256\":\"" + new string('0', 64) + "\"}}}");
                Assert(PackStorage.ReadManifest(path).SchemaVersion == 2, "Schema 2 stopped ignoring unknown metadata.");
                File.WriteAllText(path, """{"schema_version":3,"id":"truncated",""");
                var rejectedTruncated = false;
                try { PackStorage.ReadManifest(path); }
                catch (InvalidDataException error)
                {
                    rejectedTruncated = true;
                    Assert(error.Message.StartsWith("manifest-invalid:", StringComparison.Ordinal),
                        "Truncated schema 3 manifest did not report its problem code.");
                }
                Assert(rejectedTruncated, "Truncated schema 3 manifest was accepted.");
                File.WriteAllText(path, "{\"schema_version\":1,");
                try { PackStorage.ReadManifest(path); }
                catch (JsonException) { return; }
                throw new Exception("Legacy JSON syntax exception changed.");
            }
            finally { temporary.Delete(recursive: true); }
        }

        private static void CheckVisualKindRules()
        {
            var temporary = Directory.CreateTempSubdirectory("MW3VisualKindChecks-");
            try
            {
                File.WriteAllBytes(Path.Combine(temporary.FullName, "visual.txt"), Array.Empty<byte>());
                var fileTable = new Dictionary<string, object>
                {
                    ["visual.txt"] = new
                    {
                        bytes = 0,
                        sha256 = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(
                            Array.Empty<byte>())).ToLowerInvariant()
                    }
                };
                // A cockpit's marks role must hold real marks JSON; the empty placeholder
                // would fail the marks check, so it gets its own file.
                void WriteMarks(string marksJson)
                {
                    var bytes = System.Text.Encoding.UTF8.GetBytes(marksJson);
                    File.WriteAllBytes(Path.Combine(temporary.FullName, "marks.json"), bytes);
                    fileTable["marks.json"] = new
                    {
                        bytes = bytes.Length,
                        sha256 = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(
                            bytes)).ToLowerInvariant()
                    };
                }
                const string validMarks =
                    """{"version":1,"glass":["canopy_glass"],"screens":[{"slot":0,"material":"radar"}]}""";
                WriteMarks(validMarks);
                Dictionary<string, object> Visual(string kind, string target, params string[] roles)
                {
                    var visual = new Dictionary<string, object>
                    {
                        ["kind"] = kind,
                        ["target"] = target,
                        ["files"] = roles.ToDictionary(role => role,
                            role => role == "marks" ? "marks.json" : "visual.txt")
                    };
                    if (kind == "model") visual["lod"] = 0;
                    if (kind == "skin") visual["name"] = "Test skin";
                    return visual;
                }
                void CheckManifest(Dictionary<string, object>[] visuals, string minEngineVersion,
                    string[] expectedCodes)
                {
                    var manifest = new Dictionary<string, object>
                    {
                        ["schema_version"] = 3,
                        ["game_id"] = "mw3",
                        ["id"] = "visual-kind-test",
                        ["name"] = "Visual kind test",
                        ["version"] = "1.0.0",
                        ["files"] = fileTable,
                        ["visuals"] = visuals
                    };
                    // null leaves the field out.
                    if (minEngineVersion != null) manifest["min_engine_version"] = minEngineVersion;
                    File.WriteAllText(Path.Combine(temporary.FullName, "pack.json"),
                        JsonSerializer.Serialize(manifest));
                    var actual = PackCheck.CheckPack(temporary.FullName).Select(problem => problem.Code).ToArray();
                    Assert(actual.SequenceEqual(expectedCodes),
                        $"Visual kind check expected [{string.Join(", ", expectedCodes)}], got [{string.Join(", ", actual)}].");
                }
                void Check(Dictionary<string, object>[] visuals, params string[] expectedCodes) =>
                    CheckManifest(visuals, null, expectedCodes);
                // A pack with a cockpit binding must name its minimum engine release.
                void CheckCockpit(Dictionary<string, object>[] visuals, params string[] expectedCodes) =>
                    CheckManifest(visuals, "1.0.0", expectedCodes);
                Dictionary<string, object> Cockpit(string target = "mech-model:thor") =>
                    Visual("cockpit", target, "mesh", "textures", "marks");

                Dictionary<string, object> Skin(int? lod, string name = "Test skin",
                    string target = "mech-model:thor")
                {
                    var skin = Visual("skin", target, "textures");
                    skin["name"] = name;
                    if (lod.HasValue) skin["lod"] = lod.Value;
                    return skin;
                }
                void CheckSkinLods(int?[] lods, params string[] expectedCodes)
                {
                    try { Check(lods.Select(lod => Skin(lod)).ToArray(), expectedCodes); }
                    catch (Exception error)
                    {
                        var description = string.Join(", ", lods.Select(lod =>
                            lod.HasValue ? lod.Value.ToString() : "absent"));
                        throw new Exception($"Skin LODs [{description}]: {error.Message}", error);
                    }
                }

                foreach (var lods in new[]
                {
                    new int?[] { null }, new int?[] { 0 }, new int?[] { 1 },
                    new int?[] { 0, 1 }, new int?[] { 1, 0 }
                })
                    CheckSkinLods(lods);

                // A missing lod occupies both slots, including when it follows an
                // explicit lod. Reuse the same path so duplicate checks cannot key on files.
                foreach (var lods in new[]
                {
                    new int?[] { 0, null }, new int?[] { null, 0 },
                    new int?[] { 1, null }, new int?[] { null, 1 },
                    new int?[] { null, null }, new int?[] { 0, 0 }, new int?[] { 1, 1 }
                })
                    CheckSkinLods(lods, "visual-duplicate-binding");
                Check(new[]
                {
                    Skin(0, "Alpha"), Skin(0, "Beta"),
                    Skin(0, "Alpha", "mech-model:atlas"), Skin(1, "Alpha")
                });
                foreach (var invalidLod in new[] { "-1", "2", "true", "\"0\"", "null", "0.0" })
                {
                    var skin = Skin(null);
                    // Preserve 0.0 as authored JSON rather than serializing it as integer 0.
                    skin["lod"] = JsonSerializer.Deserialize<JsonElement>(invalidLod);
                    Check(new[] { skin }, "manifest-invalid");
                }

                Check(new[] { Visual("model", "mech-model:thor", "mesh", "textures", "normals", "materials") });
                Check(new[] { Visual("skin", "mech-model:thor", "textures", "normals") });
                foreach (var target in new[] { "world:c1", "mission:c1/2" })
                    Check(new[] { Visual("environment", target, "registry") });
                foreach (var kind in new[] { "ui", "music", "cinematic" })
                    Check(new[] { Visual(kind, "game:mw3", "registry") });
                CheckCockpit(new[] { Visual("cockpit", "mech-model:thor", "mesh", "textures", "marks",
                    "normals", "materials") });

                // Exercise schema/table drift without changing the shipped schema.
                var kindTable = (System.Collections.IDictionary)typeof(PackCheck).GetField("VisualKinds",
                    System.Reflection.BindingFlags.Static | System.Reflection.BindingFlags.NonPublic)!.GetValue(null)!;
                var savedRule = kindTable["ui"];
                kindTable.Remove("ui");
                try { Check(new[] { Visual("ui", "game:mw3", "registry") }, "manifest-invalid"); }
                finally { kindTable.Add("ui", savedRule); }

                Check(new[] { Visual("skin", "world:c1", "textures") }, "visual-kind-target-mismatch");
                Check(new[] { Visual("skin", "world:INVALID", "textures") }, "visual-target-invalid");
                Check(new[] { Visual("model", "mech-model:thor", "textures") }, "visual-role-missing");
                Check(new[] { Visual("skin", "mech-model:thor", "textures", "mesh") }, "visual-role-unknown");
                foreach (var kind in new[] { "model", "skin" })
                {
                    var roles = kind == "model" ? new[] { "mesh", "textures" } : new[] { "textures" };
                    var field = kind == "model" ? "lod" : "name";
                    var first = Visual(kind, "mech-model:thor", roles);
                    var second = Visual(kind, "mech-model:thor", roles);
                    Check(new[] { first, second }, "visual-duplicate-binding");
                    second[field] = kind == "model" ? (object)1 : "Other skin";
                    Check(new[] { first, second });
                    second["target"] = "mech-model:atlas";
                    second[field] = first[field];
                    Check(new[] { first, second });
                    first.Remove(field);
                    Check(new[] { first }, "visual-field-missing");
                    second["target"] = first["target"];
                    second.Remove(field);
                    Check(new[] { first, second },
                        "visual-field-missing", "visual-field-missing", "visual-duplicate-binding");
                }

                // Contract 4, Cockpits: the same codes as tools/packs/check_pack.py.
                foreach (var field in new[] { "lod", "name" })
                {
                    var cockpit = Cockpit();
                    cockpit[field] = field == "lod" ? (object)0 : "Cockpit";
                    CheckCockpit(new[] { cockpit }, "visual-field-forbidden");
                }
                CheckCockpit(new[] { Visual("cockpit", "mech-model:thor", "mesh", "textures") },
                    "visual-role-missing");
                CheckCockpit(new[] { Cockpit("world:c1") }, "visual-kind-target-mismatch");
                CheckCockpit(new[] { Cockpit(), Cockpit() }, "visual-duplicate-binding");
                CheckCockpit(new[] { Cockpit(), Cockpit("mech-model:atlas") });
                Check(new[] { Cockpit() }, "cockpit-min-engine-missing");
                foreach (var badMarks in new[]
                {
                    "{not json",
                    """{"version":1,"version":1,"glass":["a"]}""",
                    """{"version":1,"glass":[]}""",
                    """{"version":2,"glass":["a"]}""",
                    """{"version":1,"glass":["a"],"lights":[]}""",
                    """{"version":1,"glass":["a"],"screens":[{"slot":16,"material":"s"}]}""",
                    """{"version":1,"glass":["a"],"screens":[{"slot":2,"material":"s"},{"slot":2,"material":"t"}]}""",
                    """{"version":1,"glass":["a"],"damage":[{"material":"d","piece":"crack04"}]}""",
                    """{"version":1,"glass":["a"],"damage":[{"material":"d"}]}""",
                    """{"version":1,"glass":["a"],"damage":[{"material":"d","piece":"crack01"},{"material":"d","piece":"ding01"}]}""",
                    """{"version":1,"glass":["a"],"damage":[{"material":"a","piece":"crack01"}]}""",
                    """{"version":1,"glass":["a"],"screens":[{"slot":0,"material":"s"}],"damage":[{"material":"s","piece":"ding02"}]}"""
                })
                {
                    WriteMarks(badMarks);
                    try { CheckCockpit(new[] { Cockpit() }, "cockpit-marks-invalid"); }
                    catch (Exception error) { throw new Exception($"Marks {badMarks}: {error.Message}", error); }
                }

                // Damage marks are optional; several materials may follow one piece.
                WriteMarks("""{"version":1,"glass":["a"],"damage":[{"material":"c1","piece":"crack01"},{"material":"c2","piece":"crack01"},{"material":"p","piece":"hcrack02"}]}""");
                CheckCockpit(new[] { Cockpit() });

                // The 64 KiB marks cap: valid marks padded with trailing spaces, so only
                // the size can refuse them.
                const int marksCap = 64 * 1024;
                const string smallMarks = """{"version":1,"glass":["a"]}""";
                WriteMarks(smallMarks + new string(' ', marksCap - smallMarks.Length));
                CheckCockpit(new[] { Cockpit() });
                WriteMarks(smallMarks + new string(' ', marksCap - smallMarks.Length + 1));
                CheckCockpit(new[] { Cockpit() }, "cockpit-marks-invalid");
                WriteMarks(validMarks);

                // A marks file reached through a link is refused, as a HUD registry is.
                // Link targets sit outside this pack in their own temporary folder.
                var outside = Directory.CreateTempSubdirectory("MW3CockpitMarksTarget-");
                try
                {
                    var marksFile = Path.Combine(temporary.FullName, "marks.json");
                    var marksTarget = Path.Combine(outside.FullName, "marks.json");
                    File.Copy(marksFile, marksTarget);
                    // A junction needs no symlink privilege, so the parent-folder case always runs.
                    var linkedFolder = Path.Combine(temporary.FullName, "linked");
                    PackEntryTickChecks.CreateJunction(linkedFolder, outside.FullName);
                    try
                    {
                        fileTable["linked/marks.json"] = fileTable["marks.json"];
                        var throughJunction = Cockpit();
                        ((Dictionary<string, string>)throughJunction["files"])["marks"] =
                            "linked/marks.json";
                        CheckCockpit(new[] { throughJunction }, "cockpit-marks-invalid");
                    }
                    finally
                    {
                        fileTable.Remove("linked/marks.json");
                        Directory.Delete(linkedFolder);
                    }
                    File.Delete(marksFile);
                    bool linked = true;
                    try { File.CreateSymbolicLink(marksFile, marksTarget); }
                    catch (Exception error) when (
                        error is UnauthorizedAccessException or IOException)
                    {
                        Console.WriteLine("NOT RUN cockpit marks file link " +
                            "(no symlink privilege): " + error.Message);
                        linked = false;
                    }
                    if (linked)
                    {
                        try { CheckCockpit(new[] { Cockpit() }, "cockpit-marks-invalid"); }
                        finally { File.Delete(marksFile); }
                    }
                }
                finally { outside.Delete(recursive: true); }
                WriteMarks(validMarks);

                var manifestPath = Path.Combine(temporary.FullName, "pack.json");
                var validJson = File.ReadAllText(manifestPath);
                foreach (var constant in new[] { "NaN", "Infinity", "-Infinity" })
                {
                    File.WriteAllText(manifestPath, validJson.Replace("\"schema_version\":3",
                        $"\"schema_version\":{constant}", StringComparison.Ordinal));
                    Assert(PackCheck.CheckPack(temporary.FullName).Select(problem => problem.Code)
                        .SequenceEqual(new[] { "manifest-invalid" }),
                        $"Non-JSON constant {constant} did not report manifest-invalid.");
                }
            }
            finally { temporary.Delete(recursive: true); }
        }

        private static void CheckCampaignPictureRules()
        {
            static byte[] Mw3h(uint width, uint height, float u0 = 0f, float v0 = 0f,
                float u1 = 1f, float v1 = 1f, string magic = "MW3H", int bodyDelta = 0)
            {
                int pixelBytes = Math.Max(0, (int)(width * height * 4) + bodyDelta);
                var bytes = new byte[28 + pixelBytes];
                System.Text.Encoding.ASCII.GetBytes(magic).CopyTo(bytes, 0);
                System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(4), width);
                System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(8), height);
                System.Buffers.Binary.BinaryPrimitives.WriteSingleLittleEndian(bytes.AsSpan(12), u0);
                System.Buffers.Binary.BinaryPrimitives.WriteSingleLittleEndian(bytes.AsSpan(16), v0);
                System.Buffers.Binary.BinaryPrimitives.WriteSingleLittleEndian(bytes.AsSpan(20), u1);
                System.Buffers.Binary.BinaryPrimitives.WriteSingleLittleEndian(bytes.AsSpan(24), v1);
                return bytes;
            }

            static string[] CheckPackWith(Dictionary<string, byte[]> payloads,
                Dictionary<string, string>? formats = null,
                Dictionary<string, object>? extraFiles = null)
            {
                var temporary = Directory.CreateTempSubdirectory("MW3CampaignPic-");
                try
                {
                    var fileTable = new Dictionary<string, object>(StringComparer.Ordinal);
                    foreach (var (relative, content) in payloads)
                    {
                        var full = Path.Combine(temporary.FullName,
                            relative.Replace('/', Path.DirectorySeparatorChar));
                        Directory.CreateDirectory(Path.GetDirectoryName(full)!);
                        File.WriteAllBytes(full, content);
                        var entry = new Dictionary<string, object>
                        {
                            ["bytes"] = content.Length,
                            ["sha256"] = Convert.ToHexString(
                                System.Security.Cryptography.SHA256.HashData(content)).ToLowerInvariant()
                        };
                        if (formats != null && formats.TryGetValue(relative, out var format))
                            entry["format"] = format;
                        fileTable[relative] = entry;
                    }
                    if (extraFiles != null)
                        foreach (var (key, value) in extraFiles)
                            fileTable[key] = value;
                    var manifest = new Dictionary<string, object>
                    {
                        ["schema_version"] = 3,
                        ["game_id"] = "mw3",
                        ["id"] = "campaign-pic-test",
                        ["name"] = "Campaign picture test",
                        ["version"] = "1.0.0",
                        ["gameplay"] = new Dictionary<string, object> { ["root"] = "mod" },
                        ["files"] = fileTable
                    };
                    File.WriteAllText(Path.Combine(temporary.FullName, "pack.json"),
                        JsonSerializer.Serialize(manifest));
                    return PackCheck.CheckPack(temporary.FullName)
                        .Select(problem => problem.Code).ToArray();
                }
                finally { temporary.Delete(recursive: true); }
            }

            static byte[] Utf8WithBom(string text)
            {
                var bom = new byte[] { 0xEF, 0xBB, 0xBF };
                var body = System.Text.Encoding.UTF8.GetBytes(text);
                var result = new byte[bom.Length + body.Length];
                bom.CopyTo(result, 0);
                body.CopyTo(result, bom.Length);
                return result;
            }
            var validPayloads = new Dictionary<string, byte[]>
            {
                ["mod/mod.txt"] = Utf8WithBom("name=Camp\ncampaign=camp.txt\n"),
                ["mod/camp.txt"] = Utf8WithBom("name=Long Night\npicture=art/card.rgba\nmission=c1 1\n"),
                ["mod/art/card.rgba"] = Mw3h(4, 4)
            };
            var validFormat = new Dictionary<string, string> { ["mod/art/card.rgba"] = "MW3H-v1" };
            Assert(CheckPackWith(validPayloads, validFormat).Length == 0,
                "Valid campaign picture pack with UTF-8 BOM was rejected.");

            // Missing format or wrong format -> campaign-picture-invalid.
            Assert(CheckPackWith(validPayloads).SequenceEqual(new[] { "campaign-picture-invalid" }),
                "Campaign picture without format MW3H-v1 was not rejected.");
            Assert(CheckPackWith(validPayloads, new() { ["mod/art/card.rgba"] = "PNG" })
                .SequenceEqual(new[] { "campaign-picture-invalid" }),
                "Campaign picture with wrong format was not rejected.");

            // Declared but missing picture stays file-missing only.
            var missingPayloads = new Dictionary<string, byte[]>
            {
                ["mod/mod.txt"] = System.Text.Encoding.UTF8.GetBytes("name=Camp\ncampaign=camp.txt\n"),
                ["mod/camp.txt"] = System.Text.Encoding.UTF8.GetBytes("name=Long Night\npicture=art/missing.rgba\nmission=c1 1\n")
            };
            var declaredMissing = new Dictionary<string, object>
            {
                ["mod/art/missing.rgba"] = new Dictionary<string, object>
                {
                    ["bytes"] = 44,
                    ["sha256"] = new string('0', 64),
                    ["format"] = "MW3H-v1"
                }
            };
            Assert(CheckPackWith(missingPayloads, extraFiles: declaredMissing)
                .SequenceEqual(new[] { "file-missing" }),
                "Declared missing campaign picture did not stay file-missing only.");
            Assert(CheckPackWith(missingPayloads).SequenceEqual(new[] { "campaign-picture-invalid" }),
                "Undeclared campaign picture was not rejected.");
            foreach (var spelling in new[] { "./camps/camp.txt", "camps\\camp.txt", "Camps//CAMP.txt" })
            {
                var otherSpelling = new Dictionary<string, byte[]>
                {
                    ["mod/mod.txt"] = System.Text.Encoding.UTF8.GetBytes($"name=Camp\ncampaign={spelling}\n"),
                    ["mod/camps/camp.txt"] = System.Text.Encoding.UTF8.GetBytes(
                        "name=Camp\npicture=art/missing.rgba\nmission=c1 1\n")
                };
                Assert(CheckPackWith(otherSpelling).SequenceEqual(new[] { "campaign-picture-invalid" }),
                    $"campaign={spelling} hid a missing picture from the pack check.");
            }

            // Bad MW3H headers and >1024 dimensions.
            foreach (var badImage in new[]
            {
                Mw3h(2, 2, magic: "NOPE"),
                Mw3h(2, 2, bodyDelta: -4),
                Mw3h(2, 2, u0: 0.8f, u1: 0.2f),
                Mw3h(1025, 1),
                Mw3h(1, 1025)
            })
            {
                var payloads = new Dictionary<string, byte[]>(validPayloads)
                {
                    ["mod/art/card.rgba"] = badImage
                };
                Assert(CheckPackWith(payloads, validFormat)
                    .SequenceEqual(new[] { "campaign-picture-invalid" }),
                    "Invalid or oversized MW3H campaign picture was not rejected.");
            }

            // Bad picture= syntax and duplicate picture=.
            foreach (var badCampaign in new[]
            {
                "name=X\npicture=\nmission=c1 1\n",
                "name=X\npicture=art/card.rgba\npicture=art/card.rgba\nmission=c1 1\n",
                "name=X\npicture=../card.rgba\nmission=c1 1\n",
                "name=X\npicture=art/card.RGBA\nmission=c1 1\n",
                "name=X\npicture=art/card.png\nmission=c1 1\n",
                "name=X\npicture=art/.rgba\nmission=c1 1\n",
                "name=X\npicture=art/card.rgba\nmission=c1 1\n" + new string('#', 1_048_577)
            })
            {
                var payloads = new Dictionary<string, byte[]>(validPayloads)
                {
                    ["mod/camp.txt"] = System.Text.Encoding.UTF8.GetBytes(badCampaign)
                };
                Assert(CheckPackWith(payloads, validFormat)
                    .SequenceEqual(new[] { "campaign-picture-invalid" }),
                    "Invalid campaign file picture= or over-1-MiB campaign file was not rejected.");
            }

            // Picture reached through a junction is refused.
            var linkTemp = Directory.CreateTempSubdirectory("MW3CampaignPicLink-");
            var outside = Directory.CreateTempSubdirectory("MW3CampaignPicOutside-");
            try
            {
                var cardBytes = Mw3h(2, 2);
                File.WriteAllBytes(Path.Combine(outside.FullName, "card.rgba"), cardBytes);
                var modDir = Path.Combine(linkTemp.FullName, "mod");
                Directory.CreateDirectory(modDir);
                var modTxtBytes = System.Text.Encoding.UTF8.GetBytes("name=Camp\ncampaign=camp.txt\n");
                var campTxtBytes = System.Text.Encoding.UTF8.GetBytes("name=Long Night\npicture=art/card.rgba\nmission=c1 1\n");
                File.WriteAllBytes(Path.Combine(modDir, "mod.txt"), modTxtBytes);
                File.WriteAllBytes(Path.Combine(modDir, "camp.txt"), campTxtBytes);
                var linkedArt = Path.Combine(modDir, "art");
                PackEntryTickChecks.CreateJunction(linkedArt, outside.FullName);
                try
                {
                    static Dictionary<string, object> FileEntry(byte[] data, string? format = null)
                    {
                        var entry = new Dictionary<string, object>
                        {
                            ["bytes"] = data.Length,
                            ["sha256"] = Convert.ToHexString(
                                System.Security.Cryptography.SHA256.HashData(data)).ToLowerInvariant()
                        };
                        if (format != null) entry["format"] = format;
                        return entry;
                    }
                    var manifest = new Dictionary<string, object>
                    {
                        ["schema_version"] = 3,
                        ["game_id"] = "mw3",
                        ["id"] = "campaign-pic-link",
                        ["name"] = "Campaign picture link test",
                        ["version"] = "1.0.0",
                        ["gameplay"] = new Dictionary<string, object> { ["root"] = "mod" },
                        ["files"] = new Dictionary<string, object>
                        {
                            ["mod/mod.txt"] = FileEntry(modTxtBytes),
                            ["mod/camp.txt"] = FileEntry(campTxtBytes),
                            ["mod/art/card.rgba"] = FileEntry(cardBytes, "MW3H-v1")
                        }
                    };
                    File.WriteAllText(Path.Combine(linkTemp.FullName, "pack.json"),
                        JsonSerializer.Serialize(manifest));
                    var codes = PackCheck.CheckPack(linkTemp.FullName)
                        .Select(problem => problem.Code).ToArray();
                    Assert(codes.SequenceEqual(new[] { "campaign-picture-invalid" }),
                        "Campaign picture reached through a junction was not rejected.");
                }
                finally { Directory.Delete(linkedArt); }
            }
            finally
            {
                linkTemp.Delete(recursive: true);
                outside.Delete(recursive: true);
            }
        }

        private static void CheckInstallDiagnostics()
        {
            var temporary = Directory.CreateTempSubdirectory("MW3InstallDiagnostics-");
            var failures = new List<string>();
            try
            {
                foreach (var kind in new[] { "duplicate-case", "unix-link", "windows-link", "directory-link",
                    "file-parent", "file-parent-reversed", "unsupported-manifest-compression", "truncated-header", "NaN", "Infinity", "-Infinity" })
                {
                    var archivePath = Path.Combine(temporary.FullName, kind + ".mw3pack");
                    var library = Path.Combine(temporary.FullName, kind);
                    using (var zip = ZipFile.Open(archivePath, ZipArchiveMode.Create))
                    {
                        var manifest = """{"schema_version":3,"game_id":"mw3","id":"diagnostic","name":"Diagnostic","version":"1.0.0","files":{}}""";
                        if (kind == "truncated-header") manifest = "{\"schema_version\":";
                        if (kind is "NaN" or "Infinity" or "-Infinity")
                            manifest = manifest[..^1] + ",\"visuals\":[{\"options\":{\"number\":" + kind + "}}]}";
                        using (var writer = new StreamWriter(zip.CreateEntry("pack.json").Open())) writer.Write(manifest);
                        if (kind == "duplicate-case") zip.CreateEntry("PACK.JSON");
                        if (kind is "unix-link" or "directory-link")
                            zip.CreateEntry(kind == "directory-link" ? "linked/" : "linked").ExternalAttributes = 0xA000 << 16;
                        if (kind == "windows-link") zip.CreateEntry("linked").ExternalAttributes = (int)FileAttributes.ReparsePoint;
                        if (kind == "file-parent") { zip.CreateEntry("parent"); zip.CreateEntry("parent/child"); }
                        if (kind == "file-parent-reversed") { zip.CreateEntry("parent/child"); zip.CreateEntry("PARENT"); }
                    }
                    if (kind == "unsupported-manifest-compression")
                    {
                        var bytes = File.ReadAllBytes(archivePath);
                        for (var index = 0; index < bytes.Length - 12; index++)
                        {
                            var signature = System.Buffers.Binary.BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(index));
                            if (signature == 0x04034b50) bytes[index + 8] = 99;
                            if (signature == 0x02014b50) bytes[index + 10] = 99;
                        }
                        File.WriteAllBytes(archivePath, bytes);
                    }
                    var expected = kind is "unsupported-manifest-compression" or "truncated-header" or "NaN" or "Infinity" or "-Infinity"
                        ? "manifest-invalid:" : "path-unsafe:";
                    try
                    {
                        PackStorage.Install(library, archivePath);
                        failures.Add(kind + " was accepted");
                    }
                    catch (Exception error)
                    {
                        if (!error.Message.StartsWith(expected, StringComparison.Ordinal))
                            failures.Add(kind + ": " + error.Message);
                        else Console.WriteLine("PASS install diagnostic: " + kind);
                    }
                    Assert(!Directory.GetDirectories(library).Any(), "Rejected archive left a library directory: " + kind);
                }
                Assert(failures.Count == 0, "Install diagnostics failed:\n" + string.Join("\n", failures));
            }
            finally { temporary.Delete(recursive: true); }
        }

        public static void Run()
        {
            Console.WriteLine("Running schema 3 pack contract and lifecycle checks...");
            CheckInstallDiagnostics();
            var repoRoot = FindRepositoryRoot();
            var fixturesDir = Path.Combine(repoRoot, "tests", "fixtures", "packs");
            var expectedJsonPath = Path.Combine(fixturesDir, "expected.json");
            Assert(File.Exists(expectedJsonPath), "expected.json fixture missing: " + expectedJsonPath);

            using var doc = JsonDocument.Parse(File.ReadAllText(expectedJsonPath));
            var root = doc.RootElement;

            // 1. Verify Contract 1 PackCheck on all valid fixtures
            Console.WriteLine("Checking valid pack fixtures against Contract 1...");
            foreach (var validElem in root.GetProperty("valid").EnumerateArray())
            {
                var name = validElem.GetString()!;
                var packDir = Path.Combine(fixturesDir, "valid", name);
                Assert(Directory.Exists(packDir), "Valid fixture folder missing: " + packDir);

                var problems = PackCheck.CheckPack(packDir);
                Assert(problems.Count == 0,
                    $"Valid fixture '{name}' failed pack check with {problems.Count} problem(s): " +
                    string.Join("; ", problems.Select(p => p.Line)));
            }

            // 2. Verify Contract 1 PackCheck on all broken fixtures
            Console.WriteLine("Checking broken pack fixtures against Contract 1 expected problem codes...");
            foreach (var prop in root.GetProperty("broken").EnumerateObject())
            {
                var name = prop.Name;
                var expectedCode = prop.Value.GetProperty("code").GetString()!;
                var foundBy = prop.Value.GetProperty("found_by").GetString()!;
                var packDir = Path.Combine(fixturesDir, "broken", name);
                Assert(Directory.Exists(packDir), "Broken fixture folder missing: " + packDir);

                var problems = PackCheck.CheckPack(packDir);
                if (foundBy == "pack-check")
                {
                    var actualCodes = problems.Select(problem => problem.Code)
                        .ToArray();
                    Assert(actualCodes.SequenceEqual(new[] { expectedCode }),
                        $"Fixture '{name}' expected only '{expectedCode}', got: " +
                        string.Join("; ", problems.Select(problem => problem.Line)));
                }
                else if (foundBy == "runtime")
                {
                    // Runtime-only problems are well-formed packs that pass pack-check
                    Assert(problems.Count == 0,
                        $"Fixture '{name}' marked found_by 'runtime' failed pack check: " +
                        string.Join("; ", problems.Select(p => p.Line)));
                }
                else throw new Exception($"Unknown found_by '{foundBy}' in fixture '{name}'.");
            }

            // The expectation file must cover every shared pack, including newly added fixtures.
            foreach (var group in new[] { "valid", "broken" })
            {
                var expectedNames = group == "valid"
                    ? root.GetProperty(group).EnumerateArray().Select(item => item.GetString()!)
                    : root.GetProperty(group).EnumerateObject().Select(item => item.Name);
                var actualNames = Directory.GetDirectories(Path.Combine(fixturesDir, group))
                    .Select(Path.GetFileName).OrderBy(name => name, StringComparer.Ordinal);
                Assert(actualNames.SequenceEqual(expectedNames.OrderBy(name => name, StringComparer.Ordinal)),
                    $"expected.json does not cover every {group} fixture directory.");
            }

            CheckEmbeddedSchema();
            CheckSchemaSubset();
            CheckVisualKindRules();
            CheckCampaignPictureRules();
            CheckLegacyManifestBehavior();
            HudArtworkChecks.Run();
            PackVisualsListChecks.Run();

            // 3. Test pack installation, UI display, staging cleanup, and uninstallation
            Console.WriteLine("Testing schema 3 pack installation, staging cleanup, and uninstallation...");
            var testTempDir = Path.Combine(Path.GetTempPath(), "MW3Schema3Checks-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(testTempDir);
            try
            {
                var packManager = new PackManager(testTempDir, entryTicks: new PackEntryTicks(testTempDir, gameIsRunning: () => false));
                var installedValidPacks = new List<PackManifest>();

                // Install valid packs
                foreach (var validElem in root.GetProperty("valid").EnumerateArray())
                {
                    var name = validElem.GetString()!;
                    var packDir = Path.Combine(fixturesDir, "valid", name);
                    var archivePath = Path.Combine(testTempDir, $"{name}.mw3pack");
                    CreateArchiveFromDirectory(packDir, archivePath);

                    var installed = packManager.InstallPack(archivePath);
                    Assert(installed != null, $"Install returned null for valid pack: {name}");
                    Assert(installed!.SchemaVersion == 3, $"Installed pack schema version is {installed.SchemaVersion}, expected 3");
                    Assert(Directory.Exists(installed.DirectoryPath), $"Installed pack directory does not exist: {installed.DirectoryPath}");

                    // Check UI display: provides summary and "no update source"
                    Assert(!string.IsNullOrWhiteSpace(installed.ProvidesSummary),
                        $"Pack '{installed.Id}' provides summary was empty");
                    Assert(installed.RuntimeLabel.Contains("no update source"),
                        $"Pack '{installed.Id}' RuntimeLabel '{installed.RuntimeLabel}' missing 'no update source' label");
                    Assert(installed.RuntimeLabel.StartsWith(installed.ProvidesSummary, StringComparison.Ordinal),
                        $"Pack '{installed.Id}' RuntimeLabel '{installed.RuntimeLabel}' does not start with ProvidesSummary '{installed.ProvidesSummary}'");

                    installedValidPacks.Add(installed);
                    var reloaded = new PackManager(testTempDir, entryTicks: new PackEntryTicks(testTempDir, gameIsRunning: () => false));
                    reloaded.RefreshPacks();
                    Assert(reloaded.DiscoveryErrors.Count == 0 && reloaded.Packs.Any(pack => pack.Id == installed.Id),
                        $"Installed pack '{installed.Id}' was not rediscovered.");
                }

                // Verify rejection of broken packs and staging cleanup
                foreach (var prop in root.GetProperty("broken").EnumerateObject())
                {
                    var name = prop.Name;
                    var expectedCode = prop.Value.GetProperty("code").GetString()!;
                    var foundBy = prop.Value.GetProperty("found_by").GetString()!;
                    var packDir = Path.Combine(fixturesDir, "broken", name);
                    var archivePath = Path.Combine(testTempDir, $"broken-{name}.mw3pack");
                    CreateArchiveFromDirectory(packDir, archivePath);

                    if (foundBy == "runtime")
                    {
                        var installed = packManager.InstallPack(archivePath);
                        Assert(Directory.Exists(installed.DirectoryPath),
                            $"Runtime-only fixture '{name}' did not install.");
                        packManager.UninstallPack(installed);
                    }
                    else if (foundBy == "pack-check")
                    {
                        var directoriesBefore = Directory.GetDirectories(packManager.ModsRoot)
                            .OrderBy(path => path, StringComparer.Ordinal).ToArray();
                        bool rejected = false;
                        string rejectedMessage = "";
                        try
                        {
                            packManager.InstallPack(archivePath);
                        }
                        catch (InvalidDataException ex)
                        {
                            rejected = true;
                            rejectedMessage = ex.Message;
                        }

                        Assert(rejected, $"Broken pack '{name}' was accepted during InstallPack but should have been rejected.");
                        Assert(rejectedMessage.Contains(expectedCode),
                            $"Broken pack '{name}' rejection message '{rejectedMessage}' did not contain expected code '{expectedCode}'.");

                        // Invalid JSON cannot supply an id; compare directories instead
                        // so syntax failures also prove that no installation was left behind.
                        var directoriesAfter = Directory.GetDirectories(packManager.ModsRoot)
                            .OrderBy(path => path, StringComparer.Ordinal).ToArray();
                        Assert(directoriesAfter.SequenceEqual(directoriesBefore),
                            $"Broken pack '{name}' changed library directories after failed installation.");

                        // Verify staging directory cleanup: no .staging-* folders remain
                        var stagingFolders = Directory.GetDirectories(packManager.ModsRoot, ".staging-*");
                        Assert(stagingFolders.Length == 0,
                            $"Staging cleanup failed for broken pack '{name}': leftover folders: " + string.Join(", ", stagingFolders));
                    }
                }

                // 4. Test Uninstall of a schema 3 pack
                var packToUninstall = installedValidPacks.First();
                var packPathBeforeUninstall = packToUninstall.DirectoryPath;
                Assert(Directory.Exists(packPathBeforeUninstall), "Pack directory missing before uninstall");

                var uninstalled = packManager.UninstallPack(packToUninstall);
                Assert(uninstalled, "UninstallPack returned false");
                Assert(!Directory.Exists(packPathBeforeUninstall),
                    $"UninstallPack did not delete the pack directory: {packPathBeforeUninstall}");
                Assert(!packManager.Packs.Contains(packToUninstall),
                    "UninstallPack did not remove the pack from PackManager.Packs");

                // 5. Verify the launcher writes nothing to <write dir>\mods\
                var writeDir = Path.Combine(testTempDir, "mw3-re", "profiles", "native-preview");
                var writeDirMods = Path.Combine(writeDir, "mods");
                Assert(!Directory.Exists(writeDirMods),
                    $"Launcher wrote to runtime write dir mods folder: {writeDirMods}");

                // 6. Test --pack-library argument passing logic
                // Case A: With at least one schema 3 gameplay pack installed (we have 'gameplay-and-visuals' or 'gameplay-only' installed)
                bool hasGameplayInstalled = NativeGameRunner.HasInstalledRuntimePack(testTempDir, out var packLibraryFolder);
                Assert(hasGameplayInstalled, "HasInstalledRuntimePack returned false when schema 3 gameplay pack was installed");
                Assert(string.Equals(Path.GetFullPath(packLibraryFolder), Path.GetFullPath(packManager.ModsRoot), StringComparison.OrdinalIgnoreCase),
                    $"packLibraryFolder '{packLibraryFolder}' does not match mods root '{packManager.ModsRoot}'");

                Assert(NativeGameRunner.PackLibraryArguments(testTempDir).SequenceEqual(
                    new[] { "--pack-library", packManager.ModsRoot }),
                    "Native launch arguments did not name the folder holding installed packs.");

                // Case B: In a separate clean folder with only visuals-only installed or empty
                var visualsOnlyTempDir = Path.Combine(Path.GetTempPath(), "MW3VisualsOnlyChecks-" + Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(visualsOnlyTempDir);
                try
                {
                    var visualsManager = new PackManager(visualsOnlyTempDir, entryTicks: new PackEntryTicks(visualsOnlyTempDir, gameIsRunning: () => false));
                    var visualsArchive = Path.Combine(visualsOnlyTempDir, "visuals-only.mw3pack");
                    CreateArchiveFromDirectory(Path.Combine(fixturesDir, "valid", "visuals-only"), visualsArchive);
                    var visualsInstalled = visualsManager.InstallPack(visualsArchive);

                    var legacyFolder = Path.Combine(visualsManager.ModsRoot, "legacy");
                    Directory.CreateDirectory(legacyFolder);
                    File.WriteAllText(Path.Combine(legacyFolder, "pack.json"),
                        """{"schema_version":1,"id":"legacy","gameplay":{"root":"gameplay"}}""");
                    Assert(NativeGameRunner.PackLibraryArguments(visualsOnlyTempDir).SequenceEqual(
                        new[] { "--pack-library", visualsManager.ModsRoot }),
                        "A visual-only pack did not add --pack-library to native arguments.");
                    bool hasVisualsOnly = NativeGameRunner.HasInstalledRuntimePack(visualsOnlyTempDir, out _);
                    Assert(hasVisualsOnly, "HasInstalledRuntimePack returned false for a visual-only pack.");
                    visualsManager.UninstallPack(visualsInstalled);
                    // Staging, rollback and mismatched identities must not count as installations.
                    foreach (var folder in new[] { ".staging-test", ".rollback-test", "wrong-id" })
                    {
                        var path = Path.Combine(visualsManager.ModsRoot, folder);
                        Directory.CreateDirectory(path);
                        File.Copy(Path.Combine(fixturesDir, "valid", "gameplay-only", "pack.json"),
                            Path.Combine(path, "pack.json"));
                    }
                    Assert(NativeGameRunner.PackLibraryArguments(visualsOnlyTempDir).Count == 0,
                        "A staging, rollback or mismatched folder enabled --pack-library.");

                    // Empty library
                    var emptyTempDir = Path.Combine(Path.GetTempPath(), "MW3EmptyLibraryChecks-" + Guid.NewGuid().ToString("N"));
                    Directory.CreateDirectory(emptyTempDir);
                    try
                    {
                        Assert(NativeGameRunner.PackLibraryArguments(emptyTempDir).Count == 0,
                            "An empty library added --pack-library to native arguments.");
                        bool hasGameplayEmpty = NativeGameRunner.HasInstalledRuntimePack(emptyTempDir, out _);
                        Assert(!hasGameplayEmpty,
                            "HasInstalledRuntimePack returned true for empty library; must be false!");
                    }
                    finally
                    {
                        if (Directory.Exists(emptyTempDir)) Directory.Delete(emptyTempDir, true);
                    }
                }
                finally
                {
                    if (Directory.Exists(visualsOnlyTempDir)) Directory.Delete(visualsOnlyTempDir, true);
                }
            }
            finally
            {
                if (Directory.Exists(testTempDir)) Directory.Delete(testTempDir, true);
            }

            Console.WriteLine("All schema 3 pack contract checks passed.");
        }
    }
}
