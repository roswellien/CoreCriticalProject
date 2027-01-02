using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace MW3RemasterLauncher.Core
{
    /// <summary>
    /// One problem found by Contract 1 and 4 pack checks.
    /// Code is one of the standard problem codes (e.g. "manifest-invalid", "file-undeclared").
    /// </summary>
    public sealed record PackProblem(string Code, string Message)
    {
        public string Line => $"{Code}: {Message}";
    }

    /// <summary>
    /// Checks an unpacked content pack against Contracts 1 and 4 (docs/packs/contracts.md).
    /// Faithfully mirrors tools/packs/check_pack.py.
    /// </summary>
    public static partial class PackCheck
    {
        public const string ManifestName = "pack.json";

        // Contract 1: a pack never carries anything that can run.
        private static readonly HashSet<string> ExecutableSuffixes = new(StringComparer.OrdinalIgnoreCase)
        {
            ".bat", ".cmd", ".com", ".dll", ".dylib", ".exe", ".jar", ".js", ".lua", ".msi",
            ".ps1", ".py", ".scr", ".sh", ".so", ".vbs"
        };

        // Reserved Windows device names that cannot be files regardless of extension.
        private static readonly Regex WindowsDeviceName = new(
            @"\A(CON|CONIN\$|CONOUT\$|PRN|AUX|NUL|COM[0-9]|LPT[0-9])\z",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

        public const int MaxPathLength = 240;

        // The reserved development min_engine_version. The manifest schema accepts it as a
        // numeric triple, but it is never a real first supporting release, so ordinary
        // validation — shared, imported, release and published packs alike — refuses it
        // everywhere, and only the explicit LocalModStudioDevelopment context accepts it.
        // Nothing inside a pack, project or archive can grant that context.
        public const string DevelopmentEngineVersion = "0.0.0";
        public const string ReservedEngineVersionCode = "min-engine-version-reserved";

        /// <summary>
        /// Whether a version triple is the reserved development value, compared numerically:
        /// the schema also admits spellings such as 00.0.0, so 00.0.0 is reserved too. Only an
        /// exact three-part zero triple counts: "0", "0.0" and "0.0.0.0" are not reserved — the
        /// manifest schema and the native reader's version pattern reject them as
        /// manifest-invalid before this runs, and tools/packs/check_pack.py agrees.
        /// A malformed value is not reserved; the schema reports it as manifest-invalid.
        /// </summary>
        public static bool IsReservedEngineVersion(string? version)
        {
            if (version is null) return false;
            var parts = version.Split('.');
            if (parts.Length != 3) return false;
            foreach (var part in parts)
            {
                // NumberStyles.Integer matches Python's int(): surrounding whitespace and a
                // sign are accepted. Where this runs after CheckManifest, the schema has
                // already restricted the spelling, so this only decides "reserved or not".
                if (!long.TryParse(part, System.Globalization.NumberStyles.Integer,
                        System.Globalization.CultureInfo.InvariantCulture, out var component) || component != 0)
                    return false;
            }
            return true;
        }

        internal static List<PackProblem> ReservedEngineVersionProblems(
            JsonElement manifest, LocalModStudioDevelopment context)
        {
            var problems = new List<PackProblem>();
            if (context.Enabled) return problems;
            if (manifest.ValueKind != JsonValueKind.Object) return problems;
            if (!manifest.TryGetProperty("min_engine_version", out var version)
                || version.ValueKind != JsonValueKind.String) return problems;
            if (!IsReservedEngineVersion(version.GetString())) return problems;
            problems.Add(new PackProblem(ReservedEngineVersionCode,
                $"min_engine_version {DevelopmentEngineVersion} is reserved for a local Mod Studio development pack " +
                "and is refused by ordinary validation; only an explicit LocalModStudioDevelopment context accepts it"));
            return problems;
        }


        // Contract 4: what a visual may dress, and how each kind of target is named.
        private static readonly Regex[] TargetPatterns =
        {
            new(@"\A(mech-model|world):[a-z0-9][a-z0-9_-]{0,31}\z", RegexOptions.CultureInvariant),
            new(@"\Amission:[a-z0-9][a-z0-9_-]{0,31}/[0-9]{1,2}\z", RegexOptions.CultureInvariant),
            new(@"\Agame:mw3\z", RegexOptions.CultureInvariant)
        };

        private sealed record VisualKindRule(
            string[] AllowedTargetKinds,
            string[] RequiredRoles,
            string[] OptionalRoles,
            string[] RequiredFields)
        {
            // Fields the kind gives no meaning; only the cockpit row sets any.
            public string[] ForbiddenFields { get; init; } = Array.Empty<string>();
        }

        // Keep this table aligned with contract 4 and the Python pack checker so
        // installation and authoring reject the same visual bindings.
        private static readonly Dictionary<string, VisualKindRule> VisualKinds = new(StringComparer.Ordinal)
        {
            ["model"] = new(new[] { "mech-model" }, new[] { "mesh", "textures" },
                new[] { "normals", "materials", "emission" }, new[] { "lod" }),
            ["skin"] = new(new[] { "mech-model" }, new[] { "textures" },
                new[] { "normals" }, new[] { "name" }),
            // Contract 4, "Cockpits": one HD cockpit per mech model, so no LOD and no
            // Mech Lab name. "marks" names the glass and screen materials.
            ["cockpit"] = new(new[] { "mech-model" }, new[] { "mesh", "textures", "marks" },
                new[] { "normals", "materials" }, Array.Empty<string>())
            {
                ForbiddenFields = new[] { "lod", "name" }
            },
            ["environment"] = new(new[] { "world", "mission" }, new[] { "registry" },
                Array.Empty<string>(), Array.Empty<string>()),
            ["ui"] = new(new[] { "game" }, new[] { "registry" },
                Array.Empty<string>(), Array.Empty<string>()),
            ["music"] = new(new[] { "game" }, new[] { "registry" },
                Array.Empty<string>(), Array.Empty<string>()),
            ["cinematic"] = new(new[] { "game" }, new[] { "registry" },
                Array.Empty<string>(), Array.Empty<string>())
        };

        /// <summary>
        /// Whether a pack-relative path stays inside the pack on every operating system.
        /// </summary>
        public static bool PathIsSafe(string path)
        {
            if (string.IsNullOrEmpty(path) || path.EnumerateRunes().Count() > MaxPathLength || path.Contains('\\'))
                return false;

            var parts = path.Split('/');
            foreach (var part in parts)
            {
                if (part == "" || part == "." || part == "..")
                    return false;

                // Windows drops a trailing dot or space, which would collapse paths.
                if (part.EndsWith('.') || part.EndsWith(' '))
                    return false;

                if (part.Any(c => c < 32 || "<>:\"|?*".Contains(c)))
                    return false;

                var nameBeforeFirstDot = part.Split('.')[0];
                if (WindowsDeviceName.IsMatch(nameBeforeFirstDot))
                    return false;
            }

            return true;
        }

        /// <summary>
        /// Whether a visual target string matches one of the authorized target patterns.
        /// </summary>
        public static bool TargetIsWellFormed(string target)
        {
            return TargetPatterns.Any(pattern => pattern.IsMatch(target));
        }

        /// <summary>
        /// Loads the contract shipped in the launcher, including installed copies outside the repository.
        /// </summary>
        public static JsonDocument LoadSchemaDocument()
        {
            // Use the shipped contract, independent of the pack or working directory.
            var assembly = typeof(PackCheck).Assembly;
            var stream = assembly.GetManifestResourceStream("MW3RemasterLauncher.Core.pack-manifest-v3.schema.json");
            if (stream != null)
            {
                using (stream)
                {
                    return JsonDocument.Parse(stream);
                }
            }

            throw new FileNotFoundException("The launcher is missing its embedded pack-manifest-v3.schema.json contract.");
        }

        /// <summary>
        /// Runs Contract 1 and Contract 4 kind-table checks against an unpacked pack folder.
        /// Returns an empty list if the pack is completely valid.
        /// </summary>
        public static List<PackProblem> CheckPack(string packFolder) =>
            CheckPack(packFolder, MaxHudRegistryBytes, MaxHudDecodedBytes);

        /// <summary>CheckPack with the explicit local Mod Studio development context.</summary>
        public static List<PackProblem> CheckPack(string packFolder, LocalModStudioDevelopment context) =>
            CheckPack(packFolder, MaxHudRegistryBytes, MaxHudDecodedBytes, context);

        // Per-call limits let tests exercise the real accounting without changing shared state.
        internal static List<PackProblem> CheckPack(string packFolder, long registryLimit,
            long decodedLimit) =>
            CheckPack(packFolder, registryLimit, decodedLimit, LocalModStudioDevelopment.Ordinary);

        internal static List<PackProblem> CheckPack(string packFolder, long registryLimit,
            long decodedLimit, LocalModStudioDevelopment context)
        {
            var manifestPath = Path.Combine(packFolder, ManifestName);
            if (!File.Exists(manifestPath))
            {
                return new List<PackProblem> { new("manifest-invalid", $"no {ManifestName}") };
            }

            string text;
            try
            {
                text = new UTF8Encoding(false, true).GetString(File.ReadAllBytes(manifestPath));
            }
            catch (Exception ex)
            {
                return new List<PackProblem> { new("manifest-invalid", ex.Message) };
            }

            // Check for duplicate properties (disallowed in pack manifests)
            JsonDocument parsedDocument;
            try
            {
                parsedDocument = JsonDocument.Parse(text, new JsonDocumentOptions { MaxDepth = 1024 });
                try { PackStorage.ValidateUniqueProperties(parsedDocument.RootElement); }
                catch
                {
                    parsedDocument.Dispose();
                    throw;
                }
            }
            catch (Exception ex)
            {
                return new List<PackProblem> { new("manifest-invalid", ex.Message) };
            }

            using var documentLifetime = parsedDocument;

            var schemaProblems = CheckManifest(parsedDocument.RootElement, context);

            // If schema validation or the version policy failed, stop here!
            // Later checks read fields the schema has just said are wrong or missing.
            if (schemaProblems.Count > 0)
            {
                return schemaProblems;
            }

            var problems = new List<PackProblem>();

            // Files table checks
            var root = parsedDocument.RootElement;
            var fileTable = new Dictionary<string, JsonElement>(StringComparer.Ordinal);
            if (root.TryGetProperty("files", out var filesElem) && filesElem.ValueKind == JsonValueKind.Object)
            {
                foreach (var fileProp in filesElem.EnumerateObject())
                {
                    fileTable[fileProp.Name] = fileProp.Value;
                }
            }

            var onDisk = GetFilesOnDisk(packFolder);

            // 1. Files on disk not in files table -> file-undeclared
            foreach (var path in onDisk.Except(fileTable.Keys).OrderBy(p => p, StringComparer.Ordinal))
            {
                problems.Add(new PackProblem("file-undeclared", $"{path} is in the pack but not in files"));
            }

            // 2. Declared files checks
            foreach (var (path, entry) in fileTable.OrderBy(kv => kv.Key, StringComparer.Ordinal))
            {
                if (!PathIsSafe(path))
                {
                    problems.Add(new PackProblem("path-unsafe", $"{path} could leave the pack folder"));
                    continue;
                }

                // pathlib treats a lone leading dot (".exe") as a filename, not a suffix.
                var fileName = path[(path.LastIndexOf('/') + 1)..];
                var lastDot = fileName.LastIndexOf('.');
                var suffix = lastDot > 0 ? fileName[lastDot..] : "";
                if (ExecutableSuffixes.Contains(suffix))
                {
                    problems.Add(new PackProblem("payload-executable", $"{path} is a program or script"));
                }

                if (!onDisk.Contains(path))
                {
                    problems.Add(new PackProblem("file-missing", $"{path} is in files but not in the pack"));
                    continue;
                }

                var fullPath = Path.Combine(packFolder, path.Replace('/', Path.DirectorySeparatorChar));
                try
                {
                    using var content = File.OpenRead(fullPath);
                    var expectedBytes = System.Numerics.BigInteger.Parse(entry.GetProperty("bytes").GetRawText());
                    string expectedSha256 = entry.TryGetProperty("sha256", out var s) ? s.GetString() ?? "" : "";

                    bool sizeMatches = content.Length == expectedBytes;
                    var actualSha256 = Convert.ToHexString(SHA256.HashData(content)).ToLowerInvariant();
                    bool hashMatches = string.Equals(actualSha256, expectedSha256, StringComparison.Ordinal);

                    if (!sizeMatches || !hashMatches)
                    {
                        problems.Add(new PackProblem("file-hash-mismatch", $"{path} differs from its files entry"));
                    }
                }
                catch
                {
                    problems.Add(new PackProblem("file-missing", $"{path} could not be read"));
                }
            }

            // 3. Gameplay payload checks
            if (root.TryGetProperty("gameplay", out var gameplayElem) && gameplayElem.ValueKind == JsonValueKind.Object)
            {
                var gpRoot = gameplayElem.TryGetProperty("root", out var r) ? r.GetString() ?? "" : "";
                if (!PathIsSafe(gpRoot))
                {
                    problems.Add(new PackProblem("path-unsafe", $"gameplay root {gpRoot} could leave the pack folder"));
                }
                else if (!fileTable.ContainsKey($"{gpRoot}/mod.txt"))
                {
                    problems.Add(new PackProblem("gameplay-root-invalid", $"{gpRoot}/mod.txt is not listed in files"));
                }
            }

            // 4. Visuals payload checks
            bool hasGameplay = root.TryGetProperty("gameplay", out var gp) && gp.ValueKind == JsonValueKind.Object;
            var seenModelKeys = new HashSet<(string Target, int? Lod)>();
            var seenSkinKeys = new HashSet<(string Target, string? Name, int Lod)>();
            // A cockpit is keyed by its target alone.
            var seenCockpitTargets = new HashSet<string>(StringComparer.Ordinal);
            bool hasCockpitBinding = false;
            bool seenHudProfile = false;
            if (root.TryGetProperty("visuals", out var visualsElem) && visualsElem.ValueKind == JsonValueKind.Array)
            {
                int index = 0;
                foreach (var visual in visualsElem.EnumerateArray())
                {
                    bool typedHud = IsTypedHud(visual);
                    if (typedHud)
                    {
                        var bindingProblems = HudBindingProblems(visual, index);
                        bool supported = SupportsHudProfile(visual.GetProperty("options")
                            .GetProperty("hud_profile"));
                        bool duplicate = supported && seenHudProfile;
                        seenHudProfile |= supported;
                        if (bindingProblems.Count > 0)
                        {
                            problems.AddRange(bindingProblems);
                            index++;
                            continue;
                        }
                        if (duplicate)
                        {
                            var registry = visual.GetProperty("files").GetProperty("registry").GetString();
                            problems.Add(new("visual-duplicate-binding",
                                $"visual {index}, {registry}: use only one {HudProfile} binding"));
                            index++;
                            continue;
                        }
                    }
                    var target = visual.TryGetProperty("target", out var t) ? t.GetString() ?? "" : "";
                    var kind = visual.GetProperty("kind").GetString()!;
                    if (!VisualKinds.TryGetValue(kind, out var kindRule))
                    {
                        problems.Add(new PackProblem("manifest-invalid", $"visual {index}: unknown kind {kind}"));
                        index++;
                        continue;
                    }
                    bool targetIsWellFormed = TargetIsWellFormed(target);
                    if (!targetIsWellFormed)
                    {
                        problems.Add(new PackProblem("visual-target-invalid", $"visual {index}: {target}"));
                    }

                    if (visual.TryGetProperty("needs_gameplay", out var ng) && ng.ValueKind == JsonValueKind.True && !hasGameplay)
                    {
                        problems.Add(new PackProblem("visual-needs-gameplay", $"visual {index} needs a gameplay payload this pack does not have"));
                    }

                    // A malformed target already has its own problem; its prefix
                    // cannot establish a kind/target mismatch.
                    if (targetIsWellFormed && !kindRule.AllowedTargetKinds.Contains(target.Split(':')[0]))
                    {
                        problems.Add(new PackProblem("visual-kind-target-mismatch",
                            $"visual {index}: a {kind} cannot dress {target}"));
                    }

                    var visualFiles = visual.GetProperty("files");
                    foreach (var role in kindRule.RequiredRoles.OrderBy(role => role, StringComparer.Ordinal))
                    {
                        if (!visualFiles.TryGetProperty(role, out _))
                        {
                            problems.Add(new PackProblem("visual-role-missing",
                                $"visual {index}: a {kind} needs a {role} file"));
                        }
                    }

                    foreach (var role in visualFiles.EnumerateObject().OrderBy(role => role.Name, StringComparer.Ordinal))
                    {
                        if (!kindRule.RequiredRoles.Contains(role.Name) && !kindRule.OptionalRoles.Contains(role.Name))
                        {
                            problems.Add(new PackProblem("visual-role-unknown",
                                $"visual {index}: {role.Name} is not a file role of a {kind}"));
                        }
                    }

                    foreach (var field in kindRule.RequiredFields.OrderBy(field => field, StringComparer.Ordinal))
                    {
                        if (!visual.TryGetProperty(field, out _))
                        {
                            problems.Add(new PackProblem("visual-field-missing",
                                $"visual {index}: a {kind} needs a {field}"));
                        }
                    }

                    foreach (var field in kindRule.ForbiddenFields.OrderBy(field => field, StringComparer.Ordinal))
                    {
                        if (visual.TryGetProperty(field, out _))
                        {
                            problems.Add(new PackProblem("visual-field-forbidden",
                                $"visual {index}: remove {field}; a {kind} does not use it"));
                        }
                    }

                    // Missing lod/name still participates in duplicate detection,
                    // matching Python's (target, None) key after schema validation.
                    if (kind == "model")
                    {
                        int? lod = visual.TryGetProperty("lod", out var lodValue) ? lodValue.GetInt32() : null;
                        if (!seenModelKeys.Add((target, lod)))
                        {
                            problems.Add(new PackProblem("visual-duplicate-binding",
                                $"visual {index}: {target} already has a model with lod {lod}"));
                        }
                    }
                    else if (kind == "skin")
                    {
                        var name = visual.TryGetProperty("name", out var nameValue) ? nameValue.GetString() : null;
                        // The schema has already fixed a present lod to 0 or 1. A missing
                        // lod occupies both LODs, so it overlaps any other binding of the
                        // same target and name, whatever the array order; one repeated
                        // binding is reported exactly once.
                        int lod = -1;
                        if (visual.TryGetProperty("lod", out var lodValue) &&
                            lodValue.ValueKind == JsonValueKind.Number)
                            lod = lodValue.GetInt32();
                        var occupied = lod >= 0 ? new[] { lod } : new[] { 0, 1 };
                        bool repeated = false;
                        foreach (var item in occupied)
                            repeated |= !seenSkinKeys.Add((target, name, item));
                        if (repeated)
                        {
                            problems.Add(new PackProblem("visual-duplicate-binding",
                                $"visual {index}: {target} already has a skin named {name} " +
                                "on an overlapping LOD"));
                        }
                    }
                    else if (kind == "cockpit")
                    {
                        hasCockpitBinding = true;
                        if (!seenCockpitTargets.Add(target))
                        {
                            problems.Add(new PackProblem("visual-duplicate-binding",
                                $"visual {index}: {target} already has a cockpit"));
                        }
                    }

                    if (visualFiles.ValueKind == JsonValueKind.Object)
                    {
                        foreach (var prop in visualFiles.EnumerateObject().OrderBy(p => p.Name, StringComparer.Ordinal))
                        {
                            var visualFilePath = prop.Value.GetString() ?? "";
                            if (!fileTable.ContainsKey(visualFilePath))
                            {
                                problems.Add(new PackProblem("visual-file-undeclared", $"visual {index}, {prop.Name}: {visualFilePath} is not listed in files"));
                            }
                        }
                    }

                    if (typedHud)
                        problems.AddRange(HudRegistryProblems(packFolder, visual, index, fileTable,
                            registryLimit, decodedLimit));
                    if (kind == "cockpit")
                        problems.AddRange(CockpitMarksProblems(packFolder, visual, index, fileTable));
                    index++;
                }
            }

            // Older runtimes and launchers reject the cockpit kind outright, so a pack
            // that uses it must say which release it needs (contract 4, Cockpits).
            if (hasCockpitBinding && !root.TryGetProperty("min_engine_version", out _))
            {
                problems.Add(new PackProblem("cockpit-min-engine-missing",
                    "set min_engine_version to the first release that supports cockpit visuals"));
            }

            return problems;
        }

        internal static List<PackProblem> CheckManifest(JsonElement manifest,
            LocalModStudioDevelopment context = default)
        {
            using var schema = LoadSchemaDocument();
            var typedPaths = new List<string>();
            if (manifest.ValueKind == JsonValueKind.Object &&
                !manifest.EnumerateObject().Any(property =>
                    property.Name.StartsWith("visuals/", StringComparison.Ordinal)) &&
                manifest.TryGetProperty("visuals", out var visuals) &&
                visuals.ValueKind == JsonValueKind.Array)
            {
                int index = 0;
                foreach (var visual in visuals.EnumerateArray())
                {
                    if (IsTypedHud(visual)) typedPaths.Add($"/visuals/{index}");
                    index++;
                }
            }
            // Both folder checks and pre-extraction install checks use this filter. Paths
            // do not escape slashes in field names, hence the top-level guard above.
            var problems = JsonSchemaSubset.FindViolations(manifest, schema.RootElement)
                .Where(violation => !typedPaths.Any(path => violation.Path == path ||
                    violation.Path.StartsWith(path + "/", StringComparison.Ordinal)))
                .Select(violation => new PackProblem(
                    violation.Keyword == "additionalProperties" ? "manifest-unknown-field" : "manifest-invalid",
                    $"{(violation.Path.Length == 0 ? "/" : violation.Path)}: {violation.Message}"))
                .ToList();
            if (problems.Count > 0) return problems;
            // The closed schema runs first, so a malformed version is manifest-invalid and
            // never the reserved-value code; the reserved development value follows.
            return ReservedEngineVersionProblems(manifest, context);
        }

        private static HashSet<string> GetFilesOnDisk(string packFolder)
        {
            var found = new HashSet<string>(StringComparer.Ordinal);
            if (!Directory.Exists(packFolder)) return found;

            var dirInfo = new DirectoryInfo(packFolder);
            foreach (var file in dirInfo.EnumerateFiles("*", SearchOption.AllDirectories))
            {
                var relative = Path.GetRelativePath(packFolder, file.FullName).Replace('\\', '/');
                if (!string.Equals(relative, ManifestName, StringComparison.Ordinal))
                {
                    found.Add(relative);
                }
            }

            return found;
        }
    }
}
