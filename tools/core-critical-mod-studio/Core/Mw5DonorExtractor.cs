using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Numerics;
using System.Reflection;
using System.Security.Cryptography;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading;
using CUE4Parse.UE4.Assets.Exports.Animation;
using CUE4Parse.UE4.Assets.Exports.SkeletalMesh;
using CUE4Parse.UE4.Assets.Exports.StaticMesh;
using CUE4Parse.UE4.Assets.Exports.Texture;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse_Conversion.Meshes;
using CUE4Parse_Conversion.Meshes.PSK;
using CUE4Parse_Conversion.Textures;
using Newtonsoft.Json;
using SkiaSharp;

namespace CoreCriticalModStudio.Core;

public static class Mw5DonorExtractor
{
    internal static string ChassisNamespaceToken(string variantId)
    {
        var start = variantId.IndexOf("/Objects/Mechs/", StringComparison.OrdinalIgnoreCase);
        var end = variantId.LastIndexOf("/MDA/", StringComparison.OrdinalIgnoreCase);
        if (start < 0 || end <= start)
            throw new InvalidDataException("Variant has no qualified mech/MDA namespace.");
        // Keep category directories while allowing the same namespace across DLCs.
        return variantId[start..(end + 1)];
    }

    internal static string? EstablishForwardAxis(Mw5NeutralScene scene)
    {
        // Use paired front/rear armour geometry, not bone pivots (which can coincide),
        // a camera in a different asset, or a chassis-name table. Ambiguity stays unknown.
        var centroids = new Dictionary<string, (Vector3 Sum, float Mass)>(StringComparer.OrdinalIgnoreCase);
        foreach (var primitive in scene.SkinnedPrimitives)
        foreach (var vertex in primitive.Vertices)
        {
            foreach (var (index, weight) in new[] { (vertex.J0, vertex.W0), (vertex.J1, vertex.W1),
                (vertex.J2, vertex.W2), (vertex.J3, vertex.W3) })
            {
                if (weight <= 0.5f || index >= scene.Joints.Count) continue;
                var name = scene.Joints[index].Name;
                if (!name.Contains("_Front", StringComparison.OrdinalIgnoreCase)
                    && !name.Contains("_Rear", StringComparison.OrdinalIgnoreCase)) continue;
                centroids.TryGetValue(name, out var centroid);
                centroids[name] = (centroid.Sum + vertex.Position * weight, centroid.Mass + weight);
            }
        }
        string? forward = null;
        foreach (var (name, front) in centroids)
        {
            if (!name.Contains("_Front", StringComparison.OrdinalIgnoreCase)) continue;
            var rearName = name.Replace("_Front", "_Rear", StringComparison.OrdinalIgnoreCase);
            if (!centroids.TryGetValue(rearName, out var rear)) continue;
            var difference = front.Sum / front.Mass - rear.Sum / rear.Mass;
            if (difference.LengthSquared() < 1e-6f) return null;
            var direction = Vector3.Normalize(difference);
            var candidate = Vector3.Dot(direction, Vector3.UnitX) > 0.9f ? "+X"
                : Vector3.Dot(direction, -Vector3.UnitZ) > 0.9f ? "-Z" : null;
            if (candidate is null || (forward is not null && candidate != forward)) return null;
            forward = candidate;
        }
        return forward;
    }

    internal static T? ResolveOptionalCockpit<T>(bool requested, Func<T?> resolve) where T : class =>
        requested ? resolve() : null;

    internal static IReadOnlyList<(string Id, string Reason)> GeometryOmissions(
        int lodCount, int uvCount, bool colors, bool tangents)
    {
        var result = new List<(string, string)>();
        if (lodCount > 1) result.Add(("extra_lods", "Only source LOD0 is imported; lower detail LODs are excluded."));
        if (uvCount > 1) result.Add(("extra_uv_channels", "Only UV0 is preserved; extra UV channels are omitted."));
        if (colors) result.Add(("vertex_colors", "Vertex color channels are omitted by the neutral GLB contract."));
        if (tangents) result.Add(("vertex_tangents", "Vertex tangents are omitted by the neutral GLB contract."));
        return result;
    }
    internal static int[] ConvertFace(int first, int second, int third, Matrix4x4 bakedTransform)
    {
        // Unreal's clockwise front face becomes glTF's counterclockwise face after
        // the axis reflection. Only an additional baked reflection reverses it again.
        return bakedTransform.GetDeterminant() < 0
            ? [first, third, second] : [first, second, third];
    }

    internal static void RequireSourceLod0(bool present, bool skipped, string meshName)
    {
        if (!present || skipped)
            throw new InvalidDataException($"Source LOD0 is absent or skipped: {meshName}");
    }

    internal static string? MaterialFallbackNote(bool assigned, bool hasTextures, bool hasAlbedo)
    {
        if (hasAlbedo) return null;
        if (!assigned && !hasTextures) return "No source material assigned; neutral plain fallback emitted.";
        if (!hasTextures) return "Source material has no resolved texture parameters; neutral plain fallback emitted.";
        return "No genuine source albedo map; raw shader/paint masks preserved as role 'other'.";
    }

    internal static Matrix4x4 ResolveComponentWorld(JsonArray exports, JsonObject component,
        JsonObject sceneRoot, JsonObject mainMesh, IReadOnlyDictionary<string, Matrix4x4> meshAttachments,
        string packagePath)
    {
        var active = new HashSet<JsonObject>();
        JsonObject ResolveReference(JsonNode reference)
        {
            var path = reference["ObjectPath"]?.GetValue<string>();
            var dot = path?.LastIndexOf('.') ?? -1;
            if (dot < 0 || !string.Equals(path![..dot] + ".uasset", packagePath, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Cockpit parent belongs to an unresolved external package.");
            var suffix = path![(dot + 1)..];
            if (int.TryParse(suffix, out var index) && index >= 0 && index < exports.Count
                && exports[index] is JsonObject found)
                return found;
            throw new InvalidDataException("Unresolved cockpit component parent reference.");
        }
        bool MatchesReference(JsonNode reference, JsonObject target)
        {
            try { return ReferenceEquals(ResolveReference(reference), target); }
            catch (InvalidDataException) { return false; }
        }
        Matrix4x4 Visit(JsonObject current)
        {
            if (active.Count >= 32 || !active.Add(current))
                throw new InvalidDataException("Cyclic or excessive cockpit component parent chain.");
            try
            {
                var props = current["Properties"] as JsonObject;
                var (pos, rot, scale) = ExtractionContext.ReadRelativeTransform(props);
                var local = Mw5NeutralGlb.ComposeLocalMatrix(pos, rot, scale);
                if (ReferenceEquals(current, sceneRoot)) return local;
                JsonObject? parent = props?["AttachParent"] is JsonNode parentRef
                    ? ResolveReference(parentRef) : null;
                string? scsSocket = null;
                // Cooked SCS nodes can express the parent instead of AttachParent.
                if (parent is null)
                {
                    var scs = exports.OfType<JsonObject>().SingleOrDefault(node =>
                        node["Type"]?.GetValue<string>() == "SCS_Node"
                        && node["Properties"]?["ComponentTemplate"] is JsonNode template
                        && MatchesReference(template, current));
                    var parentName = scs?["Properties"]?["ParentComponentOrVariableName"]?.GetValue<string>();
                    scsSocket = scs?["Properties"]?["AttachToName"]?.GetValue<string>();
                    if (!string.IsNullOrWhiteSpace(parentName))
                        parent = exports.OfType<JsonObject>().SingleOrDefault(node =>
                            node["Name"]?.GetValue<string>() == parentName);
                    else if (scs is not null)
                    {
                        var parentScs = exports.OfType<JsonObject>().SingleOrDefault(node =>
                            node["Type"]?.GetValue<string>() == "SCS_Node"
                            && node["Properties"]?["ChildNodes"] is JsonArray children
                            && children.Any(child => child is not null && MatchesReference(child, scs)));
                        if (parentScs?["Properties"]?["ComponentTemplate"] is JsonNode template)
                            parent = ResolveReference(template);
                    }
                }
                if (parent is null)
                    throw new InvalidDataException($"Unresolved cockpit parent for '{current["Name"]}'.");
                var parentWorld = Visit(parent);
                var socket = props?["AttachSocketName"]?.GetValue<string>() ?? scsSocket;
                if (!string.IsNullOrWhiteSpace(socket) && !socket.Equals("None", StringComparison.OrdinalIgnoreCase))
                {
                    if (!ReferenceEquals(parent, mainMesh) || !meshAttachments.TryGetValue(socket, out var attachment))
                        throw new InvalidDataException($"Unresolved cockpit attachment socket '{socket}'.");
                    parentWorld = attachment * parentWorld;
                }
                return local * parentWorld;
            }
            finally { active.Remove(current); }
        }
        return Visit(component);
    }

    internal static void RequireAllocationBudget(long retainedBytes, long temporaryBytes)
    {
        if (retainedBytes < 0 || temporaryBytes < 0
            || retainedBytes > MaxAllocationBudgetBytes
            || temporaryBytes > MaxAllocationBudgetBytes - retainedBytes)
            throw new InvalidDataException(
                $"Extraction requires {retainedBytes} retained and {temporaryBytes} temporary bytes; the budget is {MaxAllocationBudgetBytes} bytes.");
    }

    internal static int SelectVisualTag(string weaponTag, IReadOnlyList<string> visualTags)
    {
        int selected = -1;
        int selectedLength = -1;
        for (int index = 0; index < visualTags.Count; index++)
        {
            var tag = visualTags[index];
            if (string.IsNullOrWhiteSpace(tag))
                throw new InvalidDataException("Hardpoint visual has an empty gameplay tag.");
            // Gameplay tags include their parents. Prefer the closest declared
            // parent rather than an unrelated sibling or the generic fallback.
            if (!weaponTag.Equals(tag, StringComparison.OrdinalIgnoreCase)
                && !weaponTag.StartsWith(tag + ".", StringComparison.OrdinalIgnoreCase))
                continue;
            if (tag.Length > selectedLength)
            {
                selected = index;
                selectedLength = tag.Length;
            }
            else if (tag.Length == selectedLength)
                throw new InvalidDataException("Ambiguous hardpoint visual gameplay tags.");
        }
        return selected;
    }

    private const int MaxMetadataPackages = 256;
    private const int MaxMetadataDepth = 32;
    private const long MaxSerializedMetadataBytes = 8L * 1024 * 1024;
    private const int MaxTextureDimension = 4096;
    private const int MaxSinglePngBytes = 64 * 1024 * 1024;
    // Nova NVA-PRIME with cockpit needs at least 504,105,379 retained plus
    // 50,331,648 temporary bytes. Allow the shipped mech within a bounded 1 GiB budget.
    private const long MaxAllocationBudgetBytes = 1024L * 1024 * 1024;
    private const int MaxOmissions = 256;

    private static readonly HashSet<EPixelFormat> SupportedTextureFormats =
    [
        EPixelFormat.PF_DXT1,
        EPixelFormat.PF_DXT3,
        EPixelFormat.PF_DXT5,
        EPixelFormat.PF_BC4,
        EPixelFormat.PF_BC5,
        EPixelFormat.PF_BC6H,
        EPixelFormat.PF_BC7,
        EPixelFormat.PF_B8G8R8A8,
        EPixelFormat.PF_R8G8B8A8,
        EPixelFormat.PF_A8R8G8B8,
        EPixelFormat.PF_G8
    ];

    public static string Extract(
        Mw5DonorSelection selection,
        string newOutputDirectory,
        CancellationToken cancellation = default)
    {
        DonorImportFeature.RequireEnabled();
        ArgumentNullException.ThrowIfNull(selection);
        cancellation.ThrowIfCancellationRequested();

        if (string.IsNullOrWhiteSpace(selection.InstallRoot) ||
            string.IsNullOrWhiteSpace(selection.VariantId) ||
            string.IsNullOrWhiteSpace(selection.BuildId))
        {
            throw new ArgumentException("Mw5DonorSelection requires InstallRoot, VariantId, and BuildId.", nameof(selection));
        }

        var install = DonorInstallDiscovery.Validate(selection.InstallRoot);
        var fullOutputDir = ValidateNewOutputDirectory(newOutputDirectory, install);

        using var catalog = Mw5DonorCatalog.Open(install, cancellation);
        Mw5DonorCatalog.RequireMatchingBuild(selection.BuildId, catalog.BuildId);

        var variant = Mw5DonorCatalog.RequireVariant(catalog.Variants, selection.VariantId);

        Directory.CreateDirectory(fullOutputDir);
        var createdOwnedDir = true;

        try
        {
            var neutralPath = catalog.Provider.RunOperation(cancellation, () =>
            {
                var ctx = new ExtractionContext(catalog.Provider, variant, selection.IncludeCockpit, cancellation);
                var exteriorPath = Path.Combine(fullOutputDir, "exterior.glb");
                var (exteriorGlb, forward, exteriorParams) = ctx.WriteExteriorScene(exteriorPath);

                Mw5GlbWriteResult? cockpitGlb = null;
                JsonObject? cockpitParams = null;
                if (selection.IncludeCockpit)
                {
                    var cockpitPath = Path.Combine(fullOutputDir, "cockpit.glb");
                    var (glb, parameters) = ctx.WriteCockpitScene(cockpitPath);
                    cockpitGlb = glb;
                    cockpitParams = parameters;
                }
                else
                {
                    ctx.AddOmission("cockpit_excluded", "Cockpit was not requested in selection.", "selection");
                }

                catalog.Provider.ThrowIfFailed();
                catalog.Provider.VerifyMountedFilesUnchanged();

                var inventoryPath = Path.Combine(fullOutputDir, "neutral.json");
                WriteNeutralInventory(inventoryPath, catalog.Provider, variant, exteriorGlb, exteriorParams,
                    cockpitGlb, cockpitParams, forward, ctx.Omissions);
                return inventoryPath;
            });

            createdOwnedDir = false;
            return neutralPath;
        }
        finally
        {
            if (createdOwnedDir && Directory.Exists(fullOutputDir))
            {
                try { Directory.Delete(fullOutputDir, recursive: true); }
                catch { /* best-effort cleanup of owned directory */ }
            }
        }
    }

    private static string ValidateNewOutputDirectory(string outputDirectory, DonorInstall install)
    {
        if (string.IsNullOrWhiteSpace(outputDirectory))
            throw new ArgumentException("Output directory must be non-empty.", nameof(outputDirectory));
        if (outputDirectory.Any(ch => ch < 32))
            throw new ArgumentException("Output directory contains control characters.", nameof(outputDirectory));
        if (outputDirectory.StartsWith(@"\\", StringComparison.Ordinal) ||
            outputDirectory.StartsWith("//", StringComparison.Ordinal))
        {
            throw new ArgumentException("UNC/network output paths are refused.", nameof(outputDirectory));
        }

        var fullOut = Path.TrimEndingDirectorySeparator(Path.GetFullPath(outputDirectory));
        if (!Path.IsPathRooted(fullOut))
            throw new ArgumentException("Output directory must be a fully rooted local path.", nameof(outputDirectory));
        if (Directory.Exists(fullOut) || File.Exists(fullOut))
            throw new IOException($"Output directory already exists: {fullOut}");

        // Ensure no existing ancestor is a symlink/junction/reparse point.
        var cursor = fullOut;
        while (!string.IsNullOrEmpty(cursor))
        {
            if (Directory.Exists(cursor) || File.Exists(cursor))
                ExportSource.RequireUnlinkedPath(cursor);
            var parent = Path.GetDirectoryName(cursor);
            if (string.Equals(parent, cursor, StringComparison.OrdinalIgnoreCase))
                break;
            cursor = parent;
        }

        // Refuse placing output under or aliasing the donor install root or pak directory.
        CheckDisjointPath(fullOut, install.Root, "donor install root");
        CheckDisjointPath(fullOut, install.PakDirectory, "donor pak directory");

        return fullOut;
    }

    private static void CheckDisjointPath(string outputFull, string forbiddenPath, string label)
    {
        var normForbidden = Path.TrimEndingDirectorySeparator(Path.GetFullPath(forbiddenPath));
        var outPrefix = outputFull + Path.DirectorySeparatorChar;
        var forbiddenPrefix = normForbidden + Path.DirectorySeparatorChar;
        if (string.Equals(outputFull, normForbidden, StringComparison.OrdinalIgnoreCase) ||
            outputFull.StartsWith(forbiddenPrefix, StringComparison.OrdinalIgnoreCase) ||
            normForbidden.StartsWith(outPrefix, StringComparison.OrdinalIgnoreCase))
        {
            throw new InvalidOperationException($"Output directory must not overlap {label}.");
        }
    }

    private static void WriteNeutralInventory(
        string inventoryPath,
        Mw5PackageProvider provider,
        Mw5DonorVariant variant,
        Mw5GlbWriteResult exterior,
        JsonObject? exteriorParams,
        Mw5GlbWriteResult? cockpit,
        JsonObject? cockpitParams,
        string? forward,
        IReadOnlyDictionary<string, (string Reason, string Context)> omissions)
    {
        var indicesObj = new JsonObject();
        foreach (var (key, idx) in provider.Indices.OrderBy(kv => kv.Key, StringComparer.Ordinal))
        {
            indicesObj[key] = new JsonObject
            {
                ["path"] = idx.Path,
                ["sha256"] = idx.Sha256,
                ["bytes"] = idx.Bytes
            };
        }

        indicesObj["build_receipt"] = new JsonObject
        {
            ["path"] = provider.Receipt.Path,
            ["sha256"] = provider.Receipt.Sha256,
            ["bytes"] = provider.Receipt.Bytes
        };

        var membersObj = new JsonObject();
        var members = provider.Members;
        for (var i = 0; i < members.Count; i++)
        {
            var m = members[i];
            membersObj[$"member_{i + 1:D4}"] = new JsonObject
            {
                ["path"] = m.Path,
                ["sha256"] = m.Sha256,
                ["bytes"] = m.Bytes,
                ["container"] = m.Container,
                ["index"] = m.Index
            };
        }

        var toolsArr = new JsonArray();
        AddAssemblyTool(toolsArr, "cue4parse", typeof(CUE4Parse.FileProvider.AbstractFileProvider).Assembly);
        AddAssemblyTool(toolsArr, "cue4parse_conversion", typeof(MeshConverter).Assembly);
        AddAssemblyTool(toolsArr, "core_critical_mod_studio", typeof(Mw5DonorExtractor).Assembly);

        var omissionsObj = new JsonObject();
        foreach (var (k, v) in omissions.OrderBy(kv => kv.Key, StringComparer.Ordinal))
        {
            omissionsObj[k] = new JsonObject
            {
                ["reason"] = TruncateBounded(v.Reason, 1024),
                ["context"] = TruncateBounded(v.Context, 1024)
            };
        }

        var buildText = TruncateBounded(
            $"{provider.Receipt.EngineVersion} | {variant.Chassis}/{variant.Variant} | {provider.BuildId}",
            1024);

        var root = new JsonObject
        {
            ["version"] = 1,
            ["basis"] = new JsonObject
            {
                ["forward"] = forward ?? "unverified", ["up"] = "+Y",
                ["storage"] = "row-major", ["vectors"] = "column", ["units"] = 1.0
            },
            ["identity"] = new JsonObject
            {
                ["game"] = "mw5",
                ["build"] = buildText,
                ["edition"] = null
            },
            ["exterior"] = new JsonObject
            {
                ["path"] = "exterior.glb",
                ["sha256"] = exterior.Sha256,
                ["bytes"] = exterior.Bytes
            },
            ["cockpit"] = cockpit is null
                ? null
                : new JsonObject
                {
                    ["path"] = "cockpit.glb",
                    ["sha256"] = cockpit.Sha256,
                    ["bytes"] = cockpit.Bytes
                },
            ["indices"] = indicesObj,
            ["members"] = membersObj,
            ["tools"] = toolsArr,
            ["omissions"] = omissionsObj
        };

        var extBindings = BuildBindingsArray(exterior.TextureBindings);
        var cockpitBindings = cockpit is null ? new JsonArray() : BuildBindingsArray(cockpit.TextureBindings);
        if (extBindings.Count > 0 || cockpitBindings.Count > 0)
        {
            var tbObj = new JsonObject { ["exterior"] = extBindings };
            if (cockpit is not null)
                tbObj["cockpit"] = cockpitBindings;
            root["texture_bindings"] = tbObj;
        }

        // Scalar/vector/switch material parameters (the game's own paint values)
        // travel in the inventory next to the GLBs, bounded and closed, so the
        // Python import can schema-check them and bake one albedo per material.
        if (exteriorParams is not null || cockpitParams is not null)
        {
            var mpObj = new JsonObject
            {
                ["exterior"] = exteriorParams ?? new JsonObject(),
                ["cockpit"] = cockpitParams ?? new JsonObject()
            };
            root["material_parameters"] = mpObj;
        }

        var bytes = System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(
            root,
            new JsonSerializerOptions { WriteIndented = true });
        File.WriteAllBytes(inventoryPath, bytes);
    }

    private static JsonArray BuildBindingsArray(IReadOnlyList<Mw5TextureBinding> bindings)
    {
        var arr = new JsonArray();
        foreach (var b in bindings)
        {
            arr.Add(new JsonObject
            {
                ["image"] = b.Image,
                ["material"] = b.Material,
                ["role"] = b.Role
            });
        }
        return arr;
    }

    // One bounded entry per material that carries parameters, keyed by the same
    // stable material name the GLB uses. Values are validated by
    // Mw5NeutralGlb.RequireValidParameters before they are serialized.
    private static JsonObject? BuildMaterialParameters(Mw5NeutralScene scene)
    {
        var obj = new JsonObject();
        foreach (var mat in scene.Materials)
        {
            var parameters = Mw5NeutralGlb.RequireValidParameters(mat);
            if (parameters.Count == 0)
                continue;
            var vector = new JsonArray();
            var scalar = new JsonArray();
            var switches = new JsonArray();
            foreach (var parameter in parameters)
            {
                var entry = new JsonObject
                {
                    ["name"] = parameter.Name,
                    ["value"] = new JsonArray(parameter.Value
                        .Select(v => (JsonNode)JsonValue.Create(v)).ToArray())
                };
                switch (parameter.Kind)
                {
                    case "vector": vector.Add(entry); break;
                    case "scalar": scalar.Add(entry); break;
                    default: switches.Add(entry); break;
                }
            }
            obj[mat.Name] = new JsonObject
            {
                ["vector"] = vector,
                ["scalar"] = scalar,
                ["switch"] = switches
            };
        }
        return obj.Count > 0 ? obj : null;
    }

    private static void AddAssemblyTool(JsonArray tools, string name, Assembly asm)
    {
        var loc = asm.Location;
        if (string.IsNullOrWhiteSpace(loc) || !File.Exists(loc))
            throw new InvalidOperationException($"Unable to locate assembly file on disk for tool '{name}'.");

        using var fs = new FileStream(loc, FileMode.Open, FileAccess.Read, FileShare.Read);
        var sha = Convert.ToHexString(SHA256.HashData(fs)).ToLowerInvariant();
        var ver = asm.GetName().Version?.ToString() ?? "0.0.0.0";
        tools.Add(new JsonObject
        {
            ["name"] = name,
            ["version"] = TruncateBounded(ver, 1024),
            ["sha256"] = sha
        });
    }

    private static string TruncateBounded(string text, int maxLen)
    {
        var clean = new string(text.Where(ch => ch >= 32).ToArray()).Trim();
        if (clean.Length == 0)
            return "unspecified";
        return clean.Length <= maxLen ? clean : clean[..maxLen];
    }

    // Material inheritance uses this bounded post-order walk. The loader supplies
    // references only; no Blueprint code or arbitrary property graph is evaluated.
    internal static IReadOnlyList<T> ResolveDependencyOrder<T>(
        T root, Func<T, string> identity, Func<T, IEnumerable<T>> dependencies,
        int maxDepth = MaxMetadataDepth)
    {
        if (maxDepth < 0 || maxDepth > MaxMetadataDepth)
            throw new InvalidDataException("Invalid dependency depth bound.");
        var states = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
        var order = new List<T>();
        int edges = 0;
        void Visit(T node, int depth)
        {
            if (depth > maxDepth)
                throw new InvalidDataException("Dependency depth limit exceeded.");
            var key = identity(node);
            if (states.TryGetValue(key, out var state))
            {
                if (state == 1)
                    throw new InvalidDataException($"Dependency cycle at '{key}'.");
                return;
            }
            if (states.Count >= MaxMetadataPackages)
                throw new InvalidDataException("Dependency count limit exceeded.");
            states[key] = 1;
            foreach (var child in dependencies(node))
            {
                if (++edges > 4096)
                    throw new InvalidDataException("Dependency edge limit exceeded.");
                Visit(child, depth + 1);
            }
            states[key] = 2;
            order.Add(node);
        }
        Visit(root, 0);
        return order;
    }

    internal static Mw5NeutralJoint ConvertRestJoint(string name, int parent,
        FVector position, FQuat rotation, FVector scale) => new(name, parent,
            Mw5NeutralGlb.ConvertUePoint(position.X, position.Y, position.Z),
            Mw5NeutralGlb.ConvertUeQuat(rotation.X, rotation.Y, rotation.Z, rotation.W),
            Mw5NeutralGlb.ConvertUeScale(scale.X, scale.Y, scale.Z));

    internal sealed record PackageRef(string PackagePath, int? ExportIndex, string? ExportName);

    internal sealed record SkinSlotOverride(
        string SlotName,
        PackageRef? MaterialInstance,
        Dictionary<string, PackageRef> TextureOverrides,
        Dictionary<string, Mw5MaterialParameter> ParameterOverrides,
        List<string> OmittedParameters);

    private sealed record ParsedWeaponAttachment(
        string HardpointSlotId,
        string BodySocketOrBoneName,
        string WeaponMeshPackage,
        IReadOnlyList<string> FireSockets);

    /// <summary>
    /// The normal map of the whole surface. MW5 materials also have small repeating ones for
    /// damage, dirt and bare metal, which would cover the mech in dents if used alone.
    /// </summary>
    internal static string? ChooseSurfaceNormal(IEnumerable<string> parameterNames)
    {
        string[] repeating = ["Damage", "Dirt", "Detail", "Scratch"];
        return parameterNames
            .Where(name => !repeating.Any(word => name.Contains(word, StringComparison.OrdinalIgnoreCase)))
            .OrderBy(name => name.Trim().Equals("NormalMap", StringComparison.OrdinalIgnoreCase) ? 0 : 1)
            .ThenBy(name => name, StringComparer.OrdinalIgnoreCase)
            .FirstOrDefault();
    }

    /// <summary>
    /// Unreal's normal maps have green pointing down the image and glTF's point up.
    /// </summary>
    internal static void PointGreenUp(SKBitmap bitmap)
    {
        if (bitmap.ColorType is not (SKColorType.Rgba8888 or SKColorType.Bgra8888 or SKColorType.Rgb888x))
            throw new NotSupportedException($"Unsupported normal map pixels: {bitmap.ColorType}.");
        // Changed in place: a second copy of a 4096 map isn't in the memory budget.
        var source = bitmap.GetPixelSpan();
        var pixels = MemoryMarshal.CreateSpan(
            ref MemoryMarshal.GetReference(source), source.Length);
        // Green is the second of the four bytes in all three layouts.
        for (int green = 1; green < pixels.Length; green += 4)
            pixels[green] = (byte)(255 - pixels[green]);
    }

    private sealed class ExtractionContext
    {
        private readonly Mw5PackageProvider _provider;
        private readonly Mw5DonorVariant _variant;
        private readonly bool _includeCockpit;
        private readonly CancellationToken _ct;

        private readonly Dictionary<string, List<string>> _uassetsByBasename = new(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, JsonArray> _metadataCache = new(StringComparer.OrdinalIgnoreCase);
        private readonly HashSet<string> _activeMetadata = new(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, byte[]> _decodedPngCache = new(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, (string Reason, string Context)> _omissions = new(StringComparer.Ordinal);
        private readonly HashSet<string> _omissionIds = new(StringComparer.OrdinalIgnoreCase);

        private long _serializedMetadataBytes;
        private long _allocatedBudgetBytes;
        private long _cornerReservationBytes;
        private PackageRef? _cockpitClassRef;

        public IReadOnlyDictionary<string, (string Reason, string Context)> Omissions => _omissions;

        public ExtractionContext(
            Mw5PackageProvider provider,
            Mw5DonorVariant variant,
            bool includeCockpit,
            CancellationToken ct)
        {
            _provider = provider;
            _variant = variant;
            _includeCockpit = includeCockpit;
            _ct = ct;

            foreach (var file in provider.Files.Values)
            {
                var norm = Mw5PackageProvider.NormalizeGamePath(file.Path);
                if (!norm.EndsWith(".uasset", StringComparison.OrdinalIgnoreCase))
                    continue;
                var baseName = Path.GetFileNameWithoutExtension(norm);
                if (!_uassetsByBasename.TryGetValue(baseName, out var list))
                {
                    list = new List<string>();
                    _uassetsByBasename[baseName] = list;
                }
                list.Add(norm);
            }
        }

        public void AddOmission(string rawId, string reason, string context)
        {
            if (_omissions.Count >= MaxOmissions)
                throw new InvalidDataException("MW5 omission report exceeds 256 entries.");
            var id = Mw5NeutralGlb.SanitizeStableId(rawId, "omission", _omissionIds);
            _omissions[id] = (reason, context);
        }

        public (Mw5GlbWriteResult Glb, string? Forward, JsonObject? MaterialParameters) WriteExteriorScene(string path)
        {
            try
            {
                // Keep the scene local to this frame. Only a small copy of the
                // material parameters leaves it, so no exterior geometry or PNG
                // buffers stay rooted in the caller while cockpit work runs.
                var scene = BuildExteriorScene();
                var forward = EstablishForwardAxis(scene);
                if (forward is null)
                    AddOmission("forward_axis_unverified",
                        "Exterior forward direction could not be established from paired front/rear geometry; fitting must establish it explicitly.",
                        "exterior_basis");
                var glb = WriteOwnedScene(scene, path);
                var parameters = BuildMaterialParameters(scene);
                return (glb, forward, parameters);
            }
            catch (InvalidDataException ex)
            {
                throw new InvalidDataException("MW5 exterior: " + ex.Message, ex);
            }
        }

        public (Mw5GlbWriteResult Glb, JsonObject? MaterialParameters) WriteCockpitScene(string path)
        {
            try
            {
                var scene = BuildCockpitScene();
                var glb = WriteOwnedScene(scene, path);
                // As above: the scene dies with this frame; only the small
                // parameter copy is returned to the caller.
                var parameters = BuildMaterialParameters(scene);
                return (glb, parameters);
            }
            catch (InvalidDataException ex)
            {
                throw new InvalidDataException("MW5 cockpit: " + ex.Message, ex);
            }
        }

        private Mw5GlbWriteResult WriteOwnedScene(Mw5NeutralScene scene, string path)
        {
            var result = Mw5NeutralGlb.Write(scene, path);
            // The result retains file descriptors and binding strings, not scene
            // buffers. These per-scene allocations die as the owning frame returns.
            // Metadata and provider read budgets remain cumulative and unchanged.
            _decodedPngCache.Clear();
            _allocatedBudgetBytes = 0;
            _cornerReservationBytes = 0;
            return result;
        }

        public string SceneLabel { get; private set; } = "exterior";

        public Mw5NeutralScene BuildExteriorScene()
        {
            SceneLabel = "exterior";
            AddOmission(
                "excluded_gameplay_fx",
                "Gameplay stats, animations, audio, particle effects, and equipment behavior are excluded from neutral geometry import.",
                "mw5_extraction");

            // 1. MDA
            var mdaExports = LoadMetadataPackage(_variant.Id, depth: 0);
            var mdaExport = SelectSingleExportWithProperty(mdaExports, "MechData", _variant.Id);
            var mechData = RequireObject(GetProp(mdaExport, "MechData"), $"{_variant.Id}.MechData");

            var modelRef = ParseSoftOrObjectRef(mechData["MechModel"], $"{_variant.Id}.MechModel")
                ?? throw new InvalidDataException($"MDA '{_variant.Id}' is missing MechModel reference.");

            var selectedHardpoints = ReadStringArray(mechData["SelectedWeaponHardPoints"]);
            var loadoutId = ParsePrimaryAssetId(mechData["DefaultMech"]);
            string? loadoutPackage = null;
            if (loadoutId is not null)
            {
                loadoutPackage = ResolveChassisPrimaryAsset(
                    loadoutId.Value.Name,
                    suffixFallback: "_Loadout",
                    context: "DefaultMech");
            }
            else
            {
                // Fallback to variant basename + _Loadout only if explicit DefaultMech is missing
                loadoutPackage = TryResolveChassisPrimaryAsset(_variant.Variant, "_Loadout");
                if (loadoutPackage is null)
                    throw new InvalidDataException($"MDA '{_variant.Id}' has no DefaultMech and no '{_variant.Variant}_Loadout' fallback.");
                AddOmission("loadout_fallback", "Resolved loadout by variant basename convention because DefaultMech was absent.", _variant.Variant);
            }

            // 2. Model package
            var modelExports = LoadMetadataPackage(modelRef.PackagePath, depth: 1);
            var modelExport = SelectSingleExportWithProperty(modelExports, "MechModelData", modelRef.PackagePath);
            var modelData = RequireObject(GetProp(modelExport, "MechModelData"), $"{modelRef.PackagePath}.MechModelData");

            var bodyMeshRef = ParseSoftOrObjectRef(modelData["Body"]?["SkeletalMesh"], $"{modelRef.PackagePath}.Body.SkeletalMesh")
                ?? throw new InvalidDataException($"Model '{modelRef.PackagePath}' is missing Body.SkeletalMesh.");

            _cockpitClassRef = ResolveOptionalCockpit(_includeCockpit, () =>
                ParseSoftOrObjectRef(modelData["FirstPersonCockpit"]?["MechCockpit"], $"{modelRef.PackagePath}.FirstPersonCockpit.MechCockpit"));

            var hardpointPrimaryId = ParsePrimaryAssetId(modelData["WeaponHardpointAsset"]);
            string? hardpointPackage = hardpointPrimaryId is null
                ? null
                : ResolveChassisPrimaryAsset(hardpointPrimaryId.Value.Name, suffixFallback: null, context: "WeaponHardpointAsset");

            // Optional third-person cockpit static mesh
            string? tpCockpitBone = null;
            PackageRef? tpCockpitStaticMesh = null;
            if (modelData["MechDestructibleState"]?["ThirdPersonCockpitData"] is JsonObject tpObj)
            {
                tpCockpitBone = tpObj["BoneName"]?.GetValue<string>();
                tpCockpitStaticMesh = ParseSoftOrObjectRef(tpObj["InitialStaticMesh"], $"{modelRef.PackagePath}.ThirdPersonCockpitData.InitialStaticMesh");
                if (tpObj["ReplacementStaticMesh"] is not null)
                {
                    AddOmission(
                        "damage_replacement_meshes",
                        "Damaged replacement meshes (ReplacementStaticMesh) are excluded; only initial undamaged geometry is imported.",
                        "ThirdPersonCockpitData");
                }
            }

            // 3. Loadout package
            var loadoutExports = LoadMetadataPackage(loadoutPackage, depth: 1);
            var loadoutExport = SelectSingleExportWithProperty(loadoutExports, "MechLoadout", loadoutPackage);
            var loadoutData = RequireObject(GetProp(loadoutExport, "MechLoadout"), $"{loadoutPackage}.MechLoadout");

            var skinOverrides = new Dictionary<string, SkinSlotOverride>(StringComparer.OrdinalIgnoreCase);
            var skinPrimaryId = ParsePrimaryAssetId(loadoutData["SkinCustomization"]?["MechSkinAssetId"]);
            if (skinPrimaryId is not null)
            {
                var skinPkg = ResolveChassisPrimaryAsset(skinPrimaryId.Value.Name, suffixFallback: null, context: "MechSkinAssetId");
                ParseSkinOverrides(skinPkg, skinOverrides);
            }

            // 4. Hardpoints & installed weapons
            var weaponAttachments = ResolveInstalledWeapons(loadoutData, selectedHardpoints, hardpointPackage);

            // 5. Build exterior geometry, rig, sockets, materials, and textures
            var matBuilder = new MaterialAndTextureBuilder(this);
            var joints = new List<Mw5NeutralJoint>();
            var sockets = new List<Mw5NeutralSocket>();
            var skinnedPrims = new List<Mw5NeutralPrimitive>();
            var rigidAttachments = new List<Mw5RigidMeshAttachment>();

            // Body skeletal mesh
            var bodyMesh = LoadSkeletalMesh(bodyMeshRef.PackagePath);
            var (bodyJointMap, bodySocketMap) = AppendSkeletalRig(
                bodyMesh,
                jointPrefix: null,
                attachParentJoint: -1,
                joints,
                sockets,
                out var bodyConverted);

            AppendSkeletalPrimitives(
                bodyMesh,
                bodyConverted,
                namePrefix: "body",
                jointOffset: 0,
                vertexTransform: Matrix4x4.Identity,
                normalTransform: Matrix4x4.Identity,
                skinOverrides: skinOverrides,
                overrideMaterials: null,
                matBuilder,
                skinnedPrims);

            // Compute body world matrices for weapon & rigid attachments
            var bodyWorld = Mw5NeutralGlb.ComputeJointWorldMatrices(joints);

            // Attach weapons
            var weaponCounter = 0;
            foreach (var wep in weaponAttachments)
            {
                _ct.ThrowIfCancellationRequested();
                weaponCounter++;
                var attachNodeTransform = ResolveBodyAttachmentTransform(
                    wep.BodySocketOrBoneName,
                    bodyJointMap,
                    bodySocketMap,
                    joints,
                    sockets,
                    bodyWorld,
                    out var attachParentJoint,
                    out var attachLocalPos,
                    out var attachLocalRot,
                    out var attachLocalScale);

                var wepMesh = LoadSkeletalMesh(wep.WeaponMeshPackage);
                var jointOffset = joints.Count;
                var wepPrefix = $"wep{weaponCounter}_{wep.HardpointSlotId}_";

                // Create an anchor joint for the weapon under the body joint/socket so weapon rig is cleanly rooted
                var anchorJointIdx = joints.Count;
                joints.Add(new Mw5NeutralJoint(
                    $"{wepPrefix}attach",
                    attachParentJoint,
                    attachLocalPos,
                    attachLocalRot,
                    attachLocalScale));
                sockets.Add(new Mw5NeutralSocket($"hardpoint_{wep.HardpointSlotId}",
                    anchorJointIdx, Vector3.Zero, Quaternion.Identity, Vector3.One, "weapon"));

                var (wepJointMap, wepSocketMap) = AppendSkeletalRig(
                    wepMesh,
                    jointPrefix: wepPrefix,
                    attachParentJoint: anchorJointIdx,
                    joints,
                    sockets,
                    out var wepConverted);

                // Validate declared FireSocketList markers exist on weapon rig
                foreach (var fireSocket in wep.FireSockets)
                {
                    if (!wepSocketMap.ContainsKey(fireSocket) && !wepJointMap.ContainsKey(fireSocket))
                    {
                        throw new InvalidDataException(
                            $"Weapon '{wep.WeaponMeshPackage}' is missing declared fire socket '{fireSocket}'.");
                    }
                    if (wepSocketMap.TryGetValue(fireSocket, out var socketIndex))
                        sockets[socketIndex] = sockets[socketIndex] with { Kind = "weapon" };
                    else if (wepJointMap.TryGetValue(fireSocket, out var boneIndex))
                        joints[boneIndex] = joints[boneIndex] with { SocketKind = "weapon" };
                }

                if (!Matrix4x4.Invert(attachNodeTransform, out var invAttach))
                    throw new InvalidDataException($"Non-invertible attachment matrix for weapon '{wep.HardpointSlotId}'.");
                var normalMatrix = Matrix4x4.Transpose(invAttach);

                AppendSkeletalPrimitives(
                    wepMesh,
                    wepConverted,
                    namePrefix: $"weapon_{weaponCounter}_{wep.HardpointSlotId}",
                    jointOffset: anchorJointIdx + 1,
                    vertexTransform: attachNodeTransform,
                    normalTransform: normalMatrix,
                    // Weapon meshes carry their own slot names (Variant, Weapons,
                    // MissileHead, ...); the default skin asset assigns those slots a
                    // material instance and paint parameters, so without this lookup
                    // weapon slots report "No source material assigned" and render grey.
                    skinOverrides: skinOverrides,
                    overrideMaterials: null,
                    matBuilder,
                    skinnedPrims);
            }

            // Attach initial third-person cockpit static mesh if declared
            if (tpCockpitStaticMesh is not null)
            {
                if (string.IsNullOrWhiteSpace(tpCockpitBone) || !bodyJointMap.TryGetValue(tpCockpitBone, out var tpParentJoint))
                    throw new InvalidDataException($"ThirdPersonCockpitData bone '{tpCockpitBone}' not found on body skeleton.");

                var staticMesh = LoadStaticMesh(tpCockpitStaticMesh.PackagePath);
                var rigidPrims = ConvertStaticMeshPrimitives(
                    staticMesh,
                    namePrefix: "third_person_cockpit",
                    skinOverrides: skinOverrides,
                    overrideMaterials: null,
                    matBuilder);

                rigidAttachments.Add(new Mw5RigidMeshAttachment(
                    "third_person_cockpit",
                    tpParentJoint,
                    Vector3.Zero,
                    Quaternion.Identity,
                    Vector3.One,
                    rigidPrims));
            }

            return new Mw5NeutralScene(
                $"{_variant.Chassis}_{_variant.Variant}",
                joints,
                sockets,
                matBuilder.Materials,
                matBuilder.Images,
                skinnedPrims,
                rigidAttachments);
        }

        public Mw5NeutralScene BuildCockpitScene()
        {
            SceneLabel = "cockpit";
            if (_cockpitClassRef is null)
                throw new InvalidDataException($"Cockpit requested for '{_variant.Id}', but FirstPersonCockpit.MechCockpit is absent.");

            var bpExports = LoadMetadataPackage(_cockpitClassRef.PackagePath, depth: 1);
            var cdo = FindCdoExport(bpExports, _cockpitClassRef.PackagePath);

            // Resolve cockpit camera component via CDO.Properties.CockpitCamera
            JsonObject? cameraComponent = null;
            var camRef = ParseSoftOrObjectRef(GetProp(cdo, "CockpitCamera"), $"{_cockpitClassRef.PackagePath}.CockpitCamera");
            if (camRef is not null)
                cameraComponent = ResolveInternalExport(bpExports, camRef, _cockpitClassRef.PackagePath);

            // Identify main cockpit SkeletalMeshComponent and optional glass StaticMeshComponent
            var skelComponents = new List<JsonObject>();
            var glassComponents = new List<JsonObject>();
            foreach (var node in bpExports)
            {
                if (node is not JsonObject exp)
                    continue;
                var type = exp["Type"]?.GetValue<string>() ?? string.Empty;
                var name = exp["Name"]?.GetValue<string>() ?? string.Empty;
                var props = exp["Properties"] as JsonObject;
                if (props is null)
                    continue;

                if (type.Contains("SkeletalMeshComponent", StringComparison.OrdinalIgnoreCase) &&
                    props["SkeletalMesh"] is not null &&
                    !name.Contains("Pilot", StringComparison.OrdinalIgnoreCase))
                {
                    skelComponents.Add(exp);
                }
                else if ((type.Contains("StaticMeshComponent", StringComparison.OrdinalIgnoreCase)
                          || type.Contains("CockpitGlassComponent", StringComparison.OrdinalIgnoreCase)) &&
                         props["StaticMesh"] is not null &&
                         (name.Contains("Glass", StringComparison.OrdinalIgnoreCase) ||
                          name.Contains("Canopy", StringComparison.OrdinalIgnoreCase) ||
                          name.Contains("Window", StringComparison.OrdinalIgnoreCase)))
                {
                    glassComponents.Add(exp);
                }
                else if (props["StaticMesh"] is not null)
                    AddOmission("cockpit_static_" + name,
                        "Cockpit static mesh component is excluded by the glass/canopy/window selection policy.", name);
            }

            if (skelComponents.Count == 0)
                throw new InvalidDataException($"Cockpit class '{_cockpitClassRef.PackagePath}' has no resolvable main SkeletalMeshComponent.");
            if (skelComponents.Count > 1)
                throw new InvalidDataException($"Cockpit class '{_cockpitClassRef.PackagePath}' has ambiguous SkeletalMeshComponents ({skelComponents.Count}).");

            var mainComp = skelComponents[0];
            var mainProps = RequireObject(mainComp["Properties"], "cockpit.mainComponent");
            var mainMeshRef = ParseSoftOrObjectRef(mainProps["SkeletalMesh"], "cockpit.SkeletalMesh")
                ?? throw new InvalidDataException("Cockpit SkeletalMeshComponent is missing SkeletalMesh reference.");

            var overrideMats = ParseOverrideMaterials(mainProps["OverrideMaterials"]);

            var rootRef = ParseSoftOrObjectRef(GetProp(cdo, "RootComponent"), "cockpit.RootComponent")
                ?? throw new InvalidDataException("Cockpit root component is unresolved.");
            var sceneRoot = ResolveInternalExport(bpExports, rootRef, _cockpitClassRef.PackagePath);
            var mainWorld = ResolveComponentWorld(bpExports, mainComp, sceneRoot, mainComp,
                new Dictionary<string, Matrix4x4>(), _cockpitClassRef.PackagePath);
            if (!Matrix4x4.Invert(mainWorld, out var inverseMain))
                throw new InvalidDataException("Cockpit main component transform is singular.");

            var matBuilder = new MaterialAndTextureBuilder(this);
            var joints = new List<Mw5NeutralJoint>();
            var sockets = new List<Mw5NeutralSocket>();
            var skinnedPrims = new List<Mw5NeutralPrimitive>();
            var rigidAttachments = new List<Mw5RigidMeshAttachment>();

            var mainMesh = LoadSkeletalMesh(mainMeshRef.PackagePath);
            if (!Matrix4x4.Decompose(mainWorld, out var mainScale, out var mainRotation, out var mainPosition))
                throw new InvalidDataException("Cockpit component transform cannot be represented as TRS.");
            joints.Add(new Mw5NeutralJoint("cockpit_component", -1, mainPosition, mainRotation, mainScale));
            var (cockpitJointMap, cockpitSocketMap) = AppendSkeletalRig(mainMesh, jointPrefix: null,
                attachParentJoint: 0, joints, sockets, out var converted);
            var jointWorld = Mw5NeutralGlb.ComputeJointWorldMatrices(joints);
            var attachmentTransforms = cockpitJointMap.ToDictionary(pair => pair.Key,
                pair => jointWorld[pair.Value] * inverseMain, StringComparer.OrdinalIgnoreCase);
            foreach (var (name, index) in cockpitSocketMap)
            {
                var socket = sockets[index];
                var world = Mw5NeutralGlb.ComposeLocalMatrix(socket.LocalPosition, socket.LocalRotation, socket.LocalScale)
                    * jointWorld[socket.ParentJointIndex];
                attachmentTransforms[name] = world * inverseMain;
            }
            AppendSkeletalPrimitives(
                mainMesh,
                converted,
                namePrefix: "cockpit_main",
                jointOffset: 1,
                vertexTransform: mainWorld,
                normalTransform: Matrix4x4.Transpose(inverseMain),
                skinOverrides: null,
                overrideMaterials: overrideMats,
                matBuilder,
                skinnedPrims);

            // Optional glass components
            var glassIdx = 0;
            foreach (var glassComp in glassComponents)
            {
                glassIdx++;
                var gProps = glassComp["Properties"] as JsonObject;
                var gMeshRef = ParseSoftOrObjectRef(gProps?["StaticMesh"], "cockpit.glass.StaticMesh");
                if (gMeshRef is null)
                    continue;

                Matrix4x4 glassWorld;
                try { glassWorld = ResolveComponentWorld(bpExports, glassComp, sceneRoot, mainComp, attachmentTransforms, _cockpitClassRef.PackagePath); }
                catch (InvalidDataException ex)
                {
                    AddOmission("cockpit_glass_transform_" + glassIdx, ex.Message, glassComp["Name"]!.GetValue<string>());
                    continue;
                }
                if (!Matrix4x4.Decompose(glassWorld, out var scale, out var rot, out var pos))
                    throw new InvalidDataException("Cockpit glass transform cannot be represented as TRS.");
                var gOverrides = ParseOverrideMaterials(gProps?["OverrideMaterials"]);
                var staticMesh = LoadStaticMesh(gMeshRef.PackagePath);
                var prims = ConvertStaticMeshPrimitives(
                    staticMesh,
                    namePrefix: $"cockpit_glass_{glassIdx}",
                    skinOverrides: null,
                    overrideMaterials: gOverrides,
                    matBuilder);

                rigidAttachments.Add(new Mw5RigidMeshAttachment(
                    $"cockpit_glass_{glassIdx}",
                    -1,
                    pos,
                    rot,
                    scale,
                    prims));
            }

            // Emit cockpit_eye node from CockpitCamera component if resolved
            if (cameraComponent is not null)
            {
                try
                {
                    var cameraWorld = ResolveComponentWorld(bpExports, cameraComponent, sceneRoot, mainComp, attachmentTransforms, _cockpitClassRef.PackagePath);
                    if (!Matrix4x4.Decompose(cameraWorld, out var camScale, out var camRot, out var camPos))
                        throw new InvalidDataException("Cockpit camera transform cannot be represented as TRS.");
                    sockets.Add(new Mw5NeutralSocket("cockpit_eye", -1, camPos, camRot, camScale, "cockpit-eye"));
                }
                catch (InvalidDataException ex)
                {
                    AddOmission("cockpit_camera_transform", ex.Message, "cockpit_eye");
                }
            }
            else
            {
                AddOmission("cockpit_camera_absent", "CockpitCamera component was not declared; cockpit_eye socket omitted.", _cockpitClassRef.PackagePath);
            }

            AddOmission(
                "cockpit_non_mesh_components",
                "Pilot meshes, lights, animations, and cockpit FX components are excluded.",
                "cockpit");

            return new Mw5NeutralScene(
                $"{_variant.Chassis}_{_variant.Variant}_cockpit",
                joints,
                sockets,
                matBuilder.Materials,
                matBuilder.Images,
                skinnedPrims,
                rigidAttachments);
        }

        private List<ParsedWeaponAttachment> ResolveInstalledWeapons(
            JsonObject loadoutData,
            HashSet<string> selectedHardpoints,
            string? hardpointPackage)
        {
            var result = new List<ParsedWeaponAttachment>();
            if (loadoutData["InstalledWeapons"] is not JsonArray installedArr || installedArr.Count == 0)
                return result;

            // Collect active installed weapons first
            var activeInstalled = new List<(string SlotId, string WeaponAssetName)>();
            foreach (var item in installedArr)
            {
                if (item is not JsonObject entry)
                    continue;
                var slotId = entry["HardpointSlotID"]?.GetValue<string>();
                if (string.IsNullOrWhiteSpace(slotId))
                    continue;
                if (selectedHardpoints.Count > 0 && !selectedHardpoints.Contains(slotId))
                    continue;

                var weaponId = ParsePrimaryAssetId(entry["WeaponData"]?["WeaponId"]);
                if (weaponId is null)
                    continue; // Empty slot (None) is valid

                activeInstalled.Add((slotId, weaponId.Value.Name));
            }

            if (activeInstalled.Count == 0)
                return result;

            if (string.IsNullOrWhiteSpace(hardpointPackage))
                throw new InvalidDataException("Installed weapons exist, but WeaponHardpointAsset is missing.");

            var hpExports = LoadMetadataPackage(hardpointPackage, depth: 1);
            var hpExport = SelectSingleExportWithProperty(hpExports, "MechHardpoints", hardpointPackage);
            var hpData = RequireObject(GetProp(hpExport, "MechHardpoints"), $"{hardpointPackage}.MechHardpoints");
            var slotsArr = hpData["WeaponSlots"] as JsonArray
                ?? throw new InvalidDataException($"Hardpoint asset '{hardpointPackage}' is missing WeaponSlots.");

            var slotsById = new Dictionary<string, JsonObject>(StringComparer.OrdinalIgnoreCase);
            foreach (var sNode in slotsArr)
            {
                if (sNode is not JsonObject sObj)
                    continue;
                var id = sObj["HardpointSlotID"]?.GetValue<string>();
                if (!string.IsNullOrWhiteSpace(id))
                    slotsById[id] = sObj;
            }

            foreach (var (slotId, weaponName) in activeInstalled)
            {
                if (!slotsById.TryGetValue(slotId, out var slotObj))
                    throw new InvalidDataException($"Installed weapon slot '{slotId}' not found in '{hardpointPackage}'.");

                var socketId = slotObj["MechSkeletonSocketID"]?.GetValue<string>();
                if (string.IsNullOrWhiteSpace(socketId))
                    throw new InvalidDataException($"Hardpoint slot '{slotId}' is missing MechSkeletonSocketID.");

                var weaponPkg = ResolveWeaponPrimaryAsset(weaponName);
                var weaponExports = LoadMetadataPackage(weaponPkg, depth: 2);
                var weaponExport = SelectSingleExportWithProperty(weaponExports, "WeaponType", weaponPkg);
                var tagName = GetProp(weaponExport, "WeaponType")?["TagName"]?.GetValue<string>();
                if (string.IsNullOrWhiteSpace(tagName))
                    throw new InvalidDataException($"Weapon asset '{weaponPkg}' is missing WeaponType.TagName.");

                var visualsArr = slotObj["HardpointVisuals"] as JsonArray
                    ?? throw new InvalidDataException($"Hardpoint slot '{slotId}' is missing HardpointVisuals.");

                var visualTags = visualsArr.Select(value =>
                    value?["Key"]?["TagName"]?.GetValue<string>()
                    ?? throw new InvalidDataException("Hardpoint visual is missing its gameplay tag.")).ToArray();
                int selectedVisual = SelectVisualTag(tagName, visualTags);
                var matchedVisual = selectedVisual < 0 ? null
                    : ParseSoftOrObjectRef(visualsArr[selectedVisual]?["Value"],
                        $"{hardpointPackage}.{slotId}.{tagName}");

                if (matchedVisual is null)
                    throw new InvalidDataException($"No HardpointVisual found for slot '{slotId}' and WeaponType '{tagName}'.");

                var visualExports = LoadMetadataPackage(matchedVisual.PackagePath, depth: 3);
                var visualCdo = FindCdoExport(visualExports, matchedVisual.PackagePath);
                var visualMeshRef = ParseSoftOrObjectRef(GetProp(visualCdo, "SkeletalMesh"), $"{matchedVisual.PackagePath}.SkeletalMesh")
                    ?? throw new InvalidDataException($"Weapon visual '{matchedVisual.PackagePath}' CDO is missing SkeletalMesh.");

                var fireSockets = ReadStringArray(GetProp(visualCdo, "FireSocketList")).ToArray();
                result.Add(new ParsedWeaponAttachment(slotId, socketId, visualMeshRef.PackagePath, fireSockets));
            }

            return result;
        }

        private void ParseSkinOverrides(string skinPackage, Dictionary<string, SkinSlotOverride> target)
        {
            var skinExports = LoadMetadataPackage(skinPackage, depth: 1);
            var skinExport = SelectSingleExportWithProperty(skinExports, "UnitSkin", skinPackage);
            var unitSkin = RequireObject(GetProp(skinExport, "UnitSkin"), $"{skinPackage}.UnitSkin");

            if (unitSkin["MechMaterialInstances"] is not JsonArray list)
                return;

            foreach (var node in list)
            {
                if (node is not JsonObject entry)
                    continue;
                var slotName = entry["MaterialSlotName"]?.GetValue<string>();
                if (string.IsNullOrWhiteSpace(slotName))
                    continue;

                var matInstRef = ParseSoftOrObjectRef(entry["MaterialInstance"], $"{skinPackage}.{slotName}.MaterialInstance");
                var texParams = new Dictionary<string, PackageRef>(StringComparer.OrdinalIgnoreCase);
                var parameters = new Dictionary<string, Mw5MaterialParameter>(StringComparer.OrdinalIgnoreCase);
                var omitted = new List<string>();

                // The default skin asset (.../Skins/<Chassis>_Default_SKN) is where the
                // game's own default look lives: per-slot material instances plus the
                // instance skin parameters that retint them. Texture, vector, scalar
                // and switch parameters are all carried so the albedo bake can use the
                // game's values; a missing one is reported by name, never invented.
                if (entry["InstanceSkinParameters"] is JsonObject skinParams)
                {
                    CollectTextureParameters(skinParams["TextureParameters"], texParams, $"{skinPackage}.{slotName}");
                    CollectParameterEntries(skinParams["VectorParameters"], parameters, ParseVectorParameter,
                        $"{skinPackage}.{slotName}", omitted);
                    CollectParameterEntries(skinParams["ScalarParameters"], parameters, ParseScalarParameter,
                        $"{skinPackage}.{slotName}", omitted);
                    CollectParameterEntries(skinParams["SwitchParameters"], parameters, ParseSwitchParameter,
                        $"{skinPackage}.{slotName}", omitted);
                }

                target[slotName] = new SkinSlotOverride(slotName, matInstRef, texParams, parameters, omitted);
            }

            AddOmission(
                "unbaked_skin_shader",
                "MW5 skin paint/camo/wear shader layers are not baked into a final albedo; raw source textures are preserved as role 'other'.",
                skinPackage);
        }

        private void CollectTextureParameters(
            JsonNode? array, Dictionary<string, PackageRef> target, string context) =>
            CollectTextureParameterArray(array, target, context, false, [], ParseSoftOrObjectRef);

        private static string? GlobalParameterName(
            JsonObject entry, bool instance, string context, List<string> omitted)
        {
            var rawName = instance
                ? entry["ParameterInfo"]?["Name"]?.GetValue<string>() ?? entry["ParameterName"]?.GetValue<string>()
                : entry["ParameterName"]?.GetValue<string>();
            if (string.IsNullOrWhiteSpace(rawName))
                return null;
            var name = RequireParameterName(rawName, context);
            var association = instance ? entry["ParameterInfo"]?["Association"] : null;
            if (association is not null)
            {
                var label = association.ToString();
                if (label != "0" && label != "GlobalParameter"
                    && label != "EMaterialParameterAssociation::GlobalParameter")
                {
                    omitted.Add($"Layer/blend parameter '{name}' at {context} "
                        + $"(Association={label}, Index={entry["ParameterInfo"]?["Index"]}) left out.");
                    return null;
                }
            }
            return name;
        }

        private static void CollectTextureParameterArray(
            JsonNode? array, Dictionary<string, PackageRef> target, string context,
            bool instance, List<string> omitted, Func<JsonNode?, string, PackageRef?> parseReference)
        {
            if (array is not JsonArray list)
                return;
            var seenInList = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var node in list)
            {
                if (node is not JsonObject entry)
                    continue;
                var name = GlobalParameterName(entry, instance, context, omitted);
                if (name is null)
                    continue;
                var reference = parseReference(entry[instance ? "ParameterValue" : "Value"], $"{context}.{name}");
                if (reference is null)
                    continue;
                if (!seenInList.Add(name))
                    throw new InvalidDataException(
                        $"Duplicate texture parameter '{name}' in one parameter list at {context}.");
                target[name] = reference;
            }
        }

        private delegate Mw5MaterialParameter? ParseParameterValue(string name, JsonNode? value, string context);

        private static void CollectParameterEntries(
            JsonNode? array, Dictionary<string, Mw5MaterialParameter> target,
            ParseParameterValue parse, string context, List<string> omitted) =>
            CollectParameterArray(array, target, parse, context, false, omitted);

        private static void CollectParameterArray(
            JsonNode? array, Dictionary<string, Mw5MaterialParameter> target,
            ParseParameterValue parse, string context, bool instance, List<string> omitted)
        {
            if (array is not JsonArray list)
                return;
            var seenInList = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var node in list)
            {
                if (node is not JsonObject entry)
                    continue;
                var name = GlobalParameterName(entry, instance, context, omitted);
                if (name is null)
                    continue;
                var value = entry[instance ? "ParameterValue" : "Value"];
                if (value is null || value is JsonValue literal
                    && literal.TryGetValue<string>(out var text) && text == "None")
                    continue;
                if (!seenInList.Add(name))
                    throw new InvalidDataException(
                        $"Duplicate parameter name '{name}' in one parameter list at {context}.");
                var parsed = parse(name, value, $"{context}.{name}")
                    ?? throw new InvalidDataException($"Parameter '{name}' in {context} has no usable value.");
                if (!target.ContainsKey(name) && target.Count >= Mw5NeutralGlb.MaxMaterialParameters)
                    throw new InvalidDataException(
                        $"Adding new parameter '{name}' at {context} exceeds the parameter limit of {Mw5NeutralGlb.MaxMaterialParameters}.");
                SetParameter(target, name, parsed, context, omitted);
            }
        }

        /// <summary>
        /// Colours, numbers and switches share one list, so one name can hold only one of them.
        /// A value that another kind of value replaces is reported.
        /// </summary>
        private static void SetParameter(Dictionary<string, Mw5MaterialParameter> target, string name,
            Mw5MaterialParameter value, string context, List<string> omitted)
        {
            if (target.TryGetValue(name, out var earlier) && earlier.Kind != value.Kind)
                omitted.Add($"Parameter '{name}' is both a {earlier.Kind} and a {value.Kind} at {context}; the {earlier.Kind} was left out.");
            target[name] = value;
        }

        // One rule on both sides of the bridge (the Python importer's
        // _validate_parameter_name does the same): trim the name, then allow
        // 1..128 UTF-16 code units with no Unicode control character. MW5's own names
        // contain spaces and brackets, so anything else readable passes.
        internal static string RequireParameterName(string rawName, string context)
        {
            var name = rawName.Trim();
            if (name.Length == 0 || name.Length > 128 || name.Any(char.IsControl))
                throw new InvalidDataException($"Unreadable parameter name at {context}.");
            return name;
        }

        private static double RequireFiniteValue(JsonNode? node, string context)
        {
            if (node is null || node.GetValueKind() != JsonValueKind.Number)
                throw new InvalidDataException($"Expected a numeric parameter value at {context}.");
            var value = node.GetValue<double>();
            if (!double.IsFinite(value) || Math.Abs(value) > Mw5NeutralGlb.MaxParameterMagnitude)
                throw new InvalidDataException($"Parameter value at {context} is non-finite or oversized.");
            return value;
        }

        // UE exports an FLinearColor parameter value as an object with R/G/B/A members.
        internal static Mw5MaterialParameter ParseVectorParameter(string name, JsonNode? value, string context)
        {
            if (value is not JsonObject color)
                throw new InvalidDataException($"Vector parameter '{name}' at {context} must be an R/G/B/A object.");
            var rgba = new[] { "R", "G", "B", "A" }.Select(component =>
                RequireFiniteValue(color[component], $"{context}.{component}")).ToArray();
            return new Mw5MaterialParameter(name, "vector", rgba);
        }

        internal static Mw5MaterialParameter ParseScalarParameter(string name, JsonNode? value, string context) =>
            new(name, "scalar", new[] { RequireFiniteValue(value, context) });

        internal static Mw5MaterialParameter ParseSwitchParameter(string name, JsonNode? value, string context)
        {
            if (value is null || value.GetValueKind() != JsonValueKind.True && value.GetValueKind() != JsonValueKind.False)
                throw new InvalidDataException($"Switch parameter '{name}' at {context} must be a boolean.");
            return new Mw5MaterialParameter(name, "switch", new[] { value.GetValue<bool>() ? 1.0 : 0.0 });
        }

        private (Dictionary<string, int> JointMap, Dictionary<string, int> SocketMap) AppendSkeletalRig(
            USkeletalMesh skelMesh,
            string? jointPrefix,
            int attachParentJoint,
            List<Mw5NeutralJoint> joints,
            List<Mw5NeutralSocket> sockets,
            out CSkeletalMesh converted)
        {
            RequireSourceLod0(skelMesh.LODModels is { Length: > 0 },
                skelMesh.LODModels is { Length: > 0 } && skelMesh.LODModels[0].SkipLod, skelMesh.Name);
            if (!MeshConverter.TryConvert(skelMesh, out converted) || converted is null)
                throw new InvalidDataException($"MeshConverter.TryConvert failed for skeletal mesh '{skelMesh.Name}'.");
            if (converted.LODs is null || converted.LODs.Count == 0 || converted.LODs[0] is null)
                throw new InvalidDataException($"Skeletal mesh '{skelMesh.Name}' has no LOD0.");
            if (converted.RefSkeleton is null || converted.RefSkeleton.Count == 0)
                throw new InvalidDataException($"Skeletal mesh '{skelMesh.Name}' has empty RefSkeleton.");

            var baseOffset = joints.Count;
            if (baseOffset + converted.RefSkeleton.Count > Mw5NeutralGlb.MaxJoints)
                throw new InvalidDataException($"Combined joint count exceeds {Mw5NeutralGlb.MaxJoints}.");

            var jointMap = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var sourceSkeleton = skelMesh.ReferenceSkeleton;
            if (sourceSkeleton.FinalRefBonePose.Length != converted.RefSkeleton.Count
                || sourceSkeleton.FinalRefBoneInfo.Length != converted.RefSkeleton.Count)
                throw new InvalidDataException("Converted/source reference skeleton counts disagree.");
            for (var i = 0; i < converted.RefSkeleton.Count; i++)
            {
                var bone = converted.RefSkeleton[i];
                var rawName = bone.Name.Text ?? $"bone_{i}";
                var fullName = string.IsNullOrEmpty(jointPrefix) ? rawName : $"{jointPrefix}{rawName}";
                var parent = bone.ParentIndex < 0 ? attachParentJoint : baseOffset + bone.ParentIndex;

                var sourceInfo = sourceSkeleton.FinalRefBoneInfo[i];
                if (sourceInfo.Name != bone.Name || sourceInfo.ParentIndex != bone.ParentIndex)
                    throw new InvalidDataException("Converted/source reference skeleton ordering disagrees.");
                var pose = sourceSkeleton.FinalRefBonePose[i];
                var idx = joints.Count;
                // CUE's converted bone record omits scale. Preserve the complete
                // original reference TRS instead of silently replacing scale by one.
                joints.Add(ConvertRestJoint(fullName, parent, pose.Translation, pose.Rotation, pose.Scale3D));

                if (!jointMap.ContainsKey(rawName))
                    jointMap[rawName] = idx;
            }

            // Collect sockets from both USkeletalMesh.Sockets and USkeleton.Sockets
            var socketMap = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var rawSockets = new List<(USkeletalMeshSocket Socket, bool Shared)>();
            CollectSockets(skelMesh, rawSockets);
            int unboundSharedSockets = 0;

            foreach (var (sock, shared) in rawSockets)
            {
                var sName = sock.SocketName.Text;
                var bName = sock.BoneName.Text;
                if (string.IsNullOrWhiteSpace(sName) || string.IsNullOrWhiteSpace(bName))
                    continue;
                if (!jointMap.TryGetValue(bName, out var parentJointIdx))
                {
                    if (!shared)
                        throw new InvalidDataException($"Mesh socket '{sName}' references unknown bone '{bName}' in '{skelMesh.Name}'.");
                    unboundSharedSockets++;
                    continue;
                }

                var pos = Mw5NeutralGlb.ConvertUePoint(sock.RelativeLocation.X, sock.RelativeLocation.Y, sock.RelativeLocation.Z);
                var q = sock.RelativeRotation.Quaternion();
                var rot = Mw5NeutralGlb.ConvertUeQuat(q.X, q.Y, q.Z, q.W);
                var scale = Mw5NeutralGlb.ConvertUeScale(sock.RelativeScale.X, sock.RelativeScale.Y, sock.RelativeScale.Z);

                if (socketMap.TryGetValue(sName, out var existingIdx))
                {
                    // UE mesh sockets take precedence over the shared skeleton's
                    // fallback sockets. Selected weapon bindings remain mandatory.
                    if (shared) continue;
                    var existing = sockets[existingIdx];
                    if (existing.ParentJointIndex != parentJointIdx ||
                        Vector3.DistanceSquared(existing.LocalPosition, pos) > 1e-6f ||
                        Math.Abs(Quaternion.Dot(existing.LocalRotation, rot)) < 0.999999f ||
                        Vector3.DistanceSquared(existing.LocalScale, scale) > 1e-6f)
                    {
                        throw new InvalidDataException($"Conflicting duplicate socket '{sName}' on '{skelMesh.Name}'.");
                    }
                    continue;
                }

                if (sockets.Count >= Mw5NeutralGlb.MaxSockets)
                    throw new InvalidDataException($"Socket count exceeds {Mw5NeutralGlb.MaxSockets}.");

                var fullSocketName = string.IsNullOrEmpty(jointPrefix) ? sName : $"{jointPrefix}{sName}";
                socketMap[sName] = sockets.Count;
                sockets.Add(new Mw5NeutralSocket(fullSocketName, parentJointIdx, pos, rot, scale));
            }
            if (unboundSharedSockets > 0)
                AddOmission("unbound_shared_sockets_" + skelMesh.Name,
                    $"{unboundSharedSockets} shared skeleton sockets have no parent bone in this selected mesh; required selected hardpoints and muzzles are still validated.",
                    skelMesh.Name);

            return (jointMap, socketMap);
        }

        private static void CollectSockets(USkeletalMesh mesh,
            List<(USkeletalMeshSocket Socket, bool Shared)> output)
        {
            if (mesh.Sockets is not null)
            {
                if (mesh.Sockets.Length > Mw5NeutralGlb.MaxSockets)
                    throw new InvalidDataException("Mesh socket table exceeds 1024 entries.");
                foreach (var pkgIdx in mesh.Sockets)
                {
                    if (pkgIdx?.Load<USkeletalMeshSocket>() is { } sock)
                        output.Add((sock, false));
                }
            }

            if (mesh.Skeleton?.Load<USkeleton>() is { Sockets: not null } skeleton)
            {
                if (skeleton.Sockets.Length > Mw5NeutralGlb.MaxSockets - output.Count)
                    throw new InvalidDataException("Combined source socket tables exceed 1024 entries.");
                foreach (var pkgIdx in skeleton.Sockets)
                {
                    if (pkgIdx?.Load<USkeletalMeshSocket>() is { } sock)
                        output.Add((sock, true));
                }
            }
        }

        private Matrix4x4 ResolveBodyAttachmentTransform(
            string socketOrBoneName,
            Dictionary<string, int> bodyJointMap,
            Dictionary<string, int> bodySocketMap,
            List<Mw5NeutralJoint> joints,
            List<Mw5NeutralSocket> sockets,
            Matrix4x4[] bodyWorld,
            out int parentJoint,
            out Vector3 localPos,
            out Quaternion localRot,
            out Vector3 localScale)
        {
            if (bodySocketMap.TryGetValue(socketOrBoneName, out var sockIdx))
            {
                var sock = sockets[sockIdx];
                parentJoint = sock.ParentJointIndex;
                localPos = sock.LocalPosition;
                localRot = sock.LocalRotation;
                localScale = sock.LocalScale;
                var localMat = Mw5NeutralGlb.ComposeLocalMatrix(localPos, localRot, localScale);
                return parentJoint < 0 ? localMat : localMat * bodyWorld[parentJoint];
            }

            if (bodyJointMap.TryGetValue(socketOrBoneName, out var boneIdx))
            {
                parentJoint = boneIdx;
                localPos = Vector3.Zero;
                localRot = Quaternion.Identity;
                localScale = Vector3.One;
                return bodyWorld[boneIdx];
            }

            throw new InvalidDataException($"Required body attachment socket/bone '{socketOrBoneName}' was not found.");
        }

        private void AppendSkeletalPrimitives(
            USkeletalMesh skelMesh,
            CSkeletalMesh converted,
            string namePrefix,
            int jointOffset,
            Matrix4x4 vertexTransform,
            Matrix4x4 normalTransform,
            Dictionary<string, SkinSlotOverride>? skinOverrides,
            IReadOnlyList<PackageRef?>? overrideMaterials,
            MaterialAndTextureBuilder matBuilder,
            List<Mw5NeutralPrimitive> output)
        {
            var lod0 = converted.LODs[0];
            foreach (var (id, reason) in GeometryOmissions(converted.LODs.Count, lod0.NumTexCoords,
                lod0.VertexColors is { Length: > 0 }, lod0.HasTangents))
                AddOmission(id, reason, namePrefix);

            var sections = lod0.Sections?.Value ?? throw new InvalidDataException($"LOD0 of '{namePrefix}' has no Sections.");
            var indices = lod0.Indices?.Value ?? throw new InvalidDataException($"LOD0 of '{namePrefix}' has no Indices.");
            var verts = lod0.Verts ?? throw new InvalidDataException($"LOD0 of '{namePrefix}' has no Verts.");
            var boneCount = converted.RefSkeleton.Count;

            for (var s = 0; s < sections.Length; s++)
            {
                var sec = sections[s];
                if (sec.NumFaces == 0)
                    continue;
                if (!sec.IsValid || sec.NumFaces < 0)
                    throw new InvalidDataException("Malformed mesh section triangle range.");
                RequireSectionCornersFit(sec.NumFaces);

                var slotName = ResolveSkeletalSlotName(skelMesh, sec);
                var nativeMatRef = ResolveSkeletalMaterialRef(skelMesh, sec, overrideMaterials);
                SkinSlotOverride? skinOverride = null;
                if (skinOverrides is not null && !string.IsNullOrWhiteSpace(slotName))
                    skinOverrides.TryGetValue(slotName, out skinOverride);

                var matIndex = matBuilder.GetOrBuildMaterial(slotName, nativeMatRef, skinOverride);

                // Material pixel temporaries are gone before this section's scene
                // vertices are allocated. Charge geometry at that actual lifetime.
                ReserveSectionCorners(sec.NumFaces);

                var localVerts = new List<Mw5NeutralVertex>();
                var localIndices = new List<uint>(sec.NumFaces * 3);
                var remap = new Dictionary<int, uint>();

                for (var f = 0; f < sec.NumFaces; f++)
                {
                    var baseIdx = sec.FirstIndex + f * 3;
                    if (baseIdx < 0 || baseIdx + 2 >= indices.Length)
                        throw new InvalidDataException($"Section {s} face {f} index out of bounds in '{namePrefix}'.");

                    var faceVerts = ConvertFace((int)indices[baseIdx], (int)indices[baseIdx + 1],
                        (int)indices[baseIdx + 2], vertexTransform);
                    foreach (var srcIdx in faceVerts)
                    {
                        if (srcIdx < 0 || srcIdx >= verts.Length)
                            throw new InvalidDataException($"Vertex index {srcIdx} out of range in '{namePrefix}'.");

                        if (!remap.TryGetValue(srcIdx, out var dstIdx))
                        {
                            var sv = verts[srcIdx];
                            var pos = Mw5NeutralGlb.ConvertUePoint(sv.Position.X, sv.Position.Y, sv.Position.Z);
                            var nVec = (FVector)sv.Normal;
                            var norm = Mw5NeutralGlb.ConvertUeNormal(nVec.X, nVec.Y, nVec.Z);

                            if (vertexTransform != Matrix4x4.Identity)
                            {
                                pos = Vector3.Transform(pos, vertexTransform);
                                norm = Vector3.TransformNormal(norm, normalTransform);
                                var nLen = norm.Length();
                                norm = float.IsFinite(nLen) && nLen > 1e-7f ? norm / nLen : Vector3.UnitY;
                            }

                            var uv = new Vector2(sv.UV.U, sv.UV.V);
                            ExtractSkinWeights(sv.Influences, boneCount, jointOffset, namePrefix, out var j, out var w);

                            dstIdx = (uint)localVerts.Count;
                            remap[srcIdx] = dstIdx;
                            localVerts.Add(new Mw5NeutralVertex(
                                pos, norm, uv,
                                j.j0, j.j1, j.j2, j.j3,
                                w.w0, w.w1, w.w2, w.w3));
                        }

                        localIndices.Add(dstIdx);
                    }
                }

                output.Add(new Mw5NeutralPrimitive($"{namePrefix}_sec{s}", matIndex, localVerts, localIndices));
            }
        }

        private List<Mw5NeutralPrimitive> ConvertStaticMeshPrimitives(
            UStaticMesh staticMesh,
            string namePrefix,
            Dictionary<string, SkinSlotOverride>? skinOverrides,
            IReadOnlyList<PackageRef?>? overrideMaterials,
            MaterialAndTextureBuilder matBuilder)
        {
            RequireSourceLod0(staticMesh.RenderData?.LODs is { Length: > 0 }
                    && staticMesh.RenderData.LODs[0].PositionVertexBuffer?.Verts is { Length: > 0 },
                staticMesh.RenderData?.LODs is { Length: > 0 } && staticMesh.RenderData.LODs[0].SkipLod,
                staticMesh.Name);
            if (!MeshConverter.TryConvert(staticMesh, out var converted) || converted is null)
                throw new InvalidDataException($"MeshConverter.TryConvert failed for static mesh '{staticMesh.Name}'.");
            if (converted.LODs is null || converted.LODs.Count == 0 || converted.LODs[0] is null)
                throw new InvalidDataException($"Static mesh '{staticMesh.Name}' has no LOD0.");

            return ConvertStaticLodPrimitives(converted, namePrefix, skinOverrides, overrideMaterials, matBuilder);
        }

        private List<Mw5NeutralPrimitive> ConvertStaticLodPrimitives(
            CStaticMesh converted, string namePrefix,
            Dictionary<string, SkinSlotOverride>? skinOverrides,
            IReadOnlyList<PackageRef?>? overrideMaterials,
            MaterialAndTextureBuilder matBuilder)
        {
            var lod0 = converted.LODs[0];
            foreach (var (id, reason) in GeometryOmissions(converted.LODs.Count, lod0.NumTexCoords,
                lod0.VertexColors is { Length: > 0 }, lod0.HasTangents))
                AddOmission("static_" + id, reason, namePrefix);
            var sections = lod0.Sections?.Value ?? throw new InvalidDataException($"Static mesh '{namePrefix}' has no Sections.");
            var indices = lod0.Indices?.Value ?? throw new InvalidDataException($"Static mesh '{namePrefix}' has no Indices.");
            var verts = lod0.Verts ?? throw new InvalidDataException($"Static mesh '{namePrefix}' has no Verts.");

            var output = new List<Mw5NeutralPrimitive>();
            for (var s = 0; s < sections.Length; s++)
            {
                var sec = sections[s];
                if (sec.NumFaces == 0)
                    continue;
                if (!sec.IsValid || sec.NumFaces < 0)
                    throw new InvalidDataException("Malformed mesh section triangle range.");
                RequireSectionCornersFit(sec.NumFaces);

                var slotName = !string.IsNullOrWhiteSpace(sec.MaterialName) ? sec.MaterialName : $"{namePrefix}_mat_{sec.MaterialIndex}";
                PackageRef? nativeMatRef = null;
                if (overrideMaterials is not null && sec.MaterialIndex >= 0 && sec.MaterialIndex < overrideMaterials.Count)
                    nativeMatRef = overrideMaterials[sec.MaterialIndex];
                if (nativeMatRef is null && sec.Material is not null)
                    nativeMatRef = ParseSoftOrObjectRef(sec.Material.GetPathName(), $"{namePrefix}.sec{s}");

                SkinSlotOverride? skinOverride = null;
                if (skinOverrides is not null)
                    skinOverrides.TryGetValue(slotName, out skinOverride);

                var matIndex = matBuilder.GetOrBuildMaterial(slotName, nativeMatRef, skinOverride);
                ReserveSectionCorners(sec.NumFaces);

                var localVerts = new List<Mw5NeutralVertex>();
                var localIndices = new List<uint>(sec.NumFaces * 3);
                var remap = new Dictionary<int, uint>();

                for (var f = 0; f < sec.NumFaces; f++)
                {
                    var baseIdx = sec.FirstIndex + f * 3;
                    if (baseIdx < 0 || baseIdx + 2 >= indices.Length)
                        throw new InvalidDataException($"Static section {s} face {f} index out of bounds in '{namePrefix}'.");

                    var faceVerts = ConvertFace((int)indices[baseIdx], (int)indices[baseIdx + 1],
                        (int)indices[baseIdx + 2], Matrix4x4.Identity);
                    foreach (var srcIdx in faceVerts)
                    {
                        if (srcIdx < 0 || srcIdx >= verts.Length)
                            throw new InvalidDataException($"Static vertex index {srcIdx} out of range in '{namePrefix}'.");

                        if (!remap.TryGetValue(srcIdx, out var dstIdx))
                        {
                            var sv = verts[srcIdx];
                            var pos = Mw5NeutralGlb.ConvertUePoint(sv.Position.X, sv.Position.Y, sv.Position.Z);
                            var nVec = (FVector)sv.Normal;
                            var norm = Mw5NeutralGlb.ConvertUeNormal(nVec.X, nVec.Y, nVec.Z);
                            var uv = new Vector2(sv.UV.U, sv.UV.V);

                            dstIdx = (uint)localVerts.Count;
                            remap[srcIdx] = dstIdx;
                            localVerts.Add(new Mw5NeutralVertex(pos, norm, uv, 0, 0, 0, 0, 0, 0, 0, 0));
                        }

                        localIndices.Add(dstIdx);
                    }
                }

                output.Add(new Mw5NeutralPrimitive($"{namePrefix}_sec{s}", matIndex, localVerts, localIndices));
            }

            return output;
        }

        private static void ExtractSkinWeights(
            IReadOnlyList<BoneInfluence>? influences,
            int boneCount,
            int jointOffset,
            string context,
            out (ushort j0, ushort j1, ushort j2, ushort j3) jointsOut,
            out (float w0, float w1, float w2, float w3) weightsOut)
        {
            if (influences is null || influences.Count == 0)
                throw new InvalidDataException($"Skinned vertex in '{context}' has no bone influences.");

            Span<ushort> j = stackalloc ushort[4];
            Span<float> w = stackalloc float[4];
            var count = 0;
            var sum = 0f;

            for (var i = 0; i < influences.Count; i++)
            {
                var inf = influences[i];
                var weight = inf.Weight;
                if (!float.IsFinite(weight) || weight < 0f)
                    throw new InvalidDataException($"Malformed negative/non-finite bone weight in '{context}'.");
                if (inf.RawWeight == 0 || weight == 0f)
                    continue;
                if (inf.Bone < 0 || inf.Bone >= boneCount)
                    throw new InvalidDataException($"Bone influence index {inf.Bone} out of range (0..{boneCount - 1}) in '{context}'.");
                if (count >= 4)
                    throw new InvalidDataException($"Vertex in '{context}' exceeds 4 bone influences; refusing to drop weights.");

                var combinedJoint = checked(jointOffset + inf.Bone);
                if (combinedJoint > ushort.MaxValue)
                    throw new InvalidDataException($"Combined joint index {combinedJoint} exceeds 16-bit limit.");

                j[count] = (ushort)combinedJoint;
                w[count] = weight;
                sum += weight;
                count++;
            }

            if (count == 0 || !float.IsFinite(sum) || sum <= 0f)
                throw new InvalidDataException($"Skinned vertex in '{context}' has zero total bone weight.");

            for (var i = 0; i < count; i++)
                w[i] /= sum;

            jointsOut = (j[0], j[1], j[2], j[3]);
            weightsOut = (w[0], w[1], w[2], w[3]);
        }

        private string ResolveSkeletalSlotName(USkeletalMesh mesh, CMeshSection sec)
        {
            if (mesh.SkeletalMaterials is not null && sec.MaterialIndex >= 0 && sec.MaterialIndex < mesh.SkeletalMaterials.Length)
            {
                var slot = mesh.SkeletalMaterials[sec.MaterialIndex].MaterialSlotName.Text;
                if (!string.IsNullOrWhiteSpace(slot))
                    return slot;
            }
            return !string.IsNullOrWhiteSpace(sec.MaterialName) ? sec.MaterialName : $"slot_{sec.MaterialIndex}";
        }

        private PackageRef? ResolveSkeletalMaterialRef(
            USkeletalMesh mesh,
            CMeshSection sec,
            IReadOnlyList<PackageRef?>? overrideMaterials)
        {
            if (overrideMaterials is not null && sec.MaterialIndex >= 0 && sec.MaterialIndex < overrideMaterials.Count)
            {
                if (overrideMaterials[sec.MaterialIndex] is { } ov)
                    return ov;
            }
            if (sec.Material is not null)
                return ParseSoftOrObjectRef(sec.Material.GetPathName(), $"section.{sec.MaterialIndex}");
            if (mesh.SkeletalMaterials is not null && sec.MaterialIndex >= 0 && sec.MaterialIndex < mesh.SkeletalMaterials.Length)
            {
                var m = mesh.SkeletalMaterials[sec.MaterialIndex].Material;
                if (m is not null)
                    return ParseSoftOrObjectRef(m.GetPathName(), $"material.{sec.MaterialIndex}");
            }
            return null;
        }

        internal sealed record MaterialInstanceParameters(
            Dictionary<string, PackageRef> Textures,
            Dictionary<string, Mw5MaterialParameter> Parameters, List<string> OmittedParameters);

        // Walk the material-instance parent chain (parent first, so child values win)
        // and collect texture, vector, scalar and switch parameter values. Only the
        // four known parameter arrays are read; no Blueprint or property graph runs.
        internal MaterialInstanceParameters ResolveMaterialInstanceParameters(PackageRef matRef, int depth)
        {
            var textures = new Dictionary<string, PackageRef>(StringComparer.OrdinalIgnoreCase);
            var parameters = new Dictionary<string, Mw5MaterialParameter>(StringComparer.OrdinalIgnoreCase);
            var properties = new Dictionary<PackageRef, JsonObject?>();
            var order = ResolveDependencyOrder(matRef,
                reference => $"{reference.PackagePath}|{reference.ExportIndex}|{reference.ExportName}",
                reference =>
                {
                    var exports = LoadMetadataPackage(reference.PackagePath, depth);
                    var props = ResolveMaterialExport(exports, reference)["Properties"] as JsonObject;
                    properties[reference] = props;
                    var parent = ParseSoftOrObjectRef(props?["Parent"], $"{reference.PackagePath}.Parent");
                    return parent is null ? Array.Empty<PackageRef>() : [parent];
                }, MaxMetadataDepth - depth);

            var omitted = new List<string>();
            // Parent-first order preserves overrides across separate lists.
            foreach (var reference in order)
            {
                var props = properties[reference];
                CollectTextureParameterArray(props?["TextureParameterValues"], textures,
                    reference.PackagePath, true, omitted, ParseSoftOrObjectRef);
                CollectMaterialParameterArray(props?["VectorParameterValues"], parameters,
                    ParseVectorParameter, reference.PackagePath, omitted);
                CollectMaterialParameterArray(props?["ScalarParameterValues"], parameters,
                    ParseScalarParameter, reference.PackagePath, omitted);
                CollectMaterialParameterArray(props?["SwitchParameterValues"], parameters,
                    ParseSwitchParameter, reference.PackagePath, omitted);
            }
            return new MaterialInstanceParameters(textures, parameters, omitted);
        }

        private static void CollectMaterialParameterArray(
            JsonNode? array, Dictionary<string, Mw5MaterialParameter> target,
            ParseParameterValue parse, string packagePath, List<string> omitted) =>
            CollectParameterArray(array, target, parse, packagePath, true, omitted);
        internal (byte[] PngBytes, bool IsNormalMap) DecodeTexturePng(string texturePackagePath)
        {
            _ct.ThrowIfCancellationRequested();
            var tex = _provider.LoadSingleExport<UTexture2D>(texturePackagePath);
            _provider.ThrowIfFailed();
            if (tex is null)
                throw new InvalidDataException($"Asset did not resolve to UTexture2D: {texturePackagePath}");

            if (_decodedPngCache.TryGetValue(texturePackagePath, out var cached))
                return (cached, tex.IsNormalMap);

            var firstMip = tex.GetFirstMip()
                ?? throw new InvalidDataException($"Texture has no readable mip: {texturePackagePath}");
            if (firstMip.SizeX <= 0 || firstMip.SizeY <= 0 ||
                firstMip.SizeX > MaxTextureDimension || firstMip.SizeY > MaxTextureDimension)
            {
                throw new InvalidDataException(
                    $"Texture dimensions {firstMip.SizeX}x{firstMip.SizeY} exceed {MaxTextureDimension}x{MaxTextureDimension}: {texturePackagePath}");
            }

            if (!SupportedTextureFormats.Contains(tex.Format))
                throw new NotSupportedException($"Unsupported texture pixel format '{tex.Format}': {texturePackagePath}");

            var decodeBytes = checked((long)firstMip.SizeX * firstMip.SizeY * 4L);
            // Pixels are temporary; only encoded source images remain in the scene.
            // Reserve source/decode/native pixel buffers at their peak lifetime.
            RequireAllocationBudget(checked(_allocatedBudgetBytes + _cornerReservationBytes),
                checked(decodeBytes * 3));

            using var bitmap = Mw5DonorCatalog.DecodeOrdinaryTexture(tex);
            _provider.ThrowIfFailed();
            if (bitmap is null)
                throw new InvalidDataException($"Failed to decode texture: {texturePackagePath}");
            if (bitmap.Width <= 0 || bitmap.Height <= 0 ||
                bitmap.Width > MaxTextureDimension || bitmap.Height > MaxTextureDimension)
            {
                throw new InvalidDataException($"Decoded texture dimensions {bitmap.Width}x{bitmap.Height} exceed limit: {texturePackagePath}");
            }

            if (tex.IsNormalMap) PointGreenUp(bitmap);
            using var encoded = bitmap.Encode(SKEncodedImageFormat.Png, 100);
            if (encoded is null || encoded.Size <= 0 || encoded.Size > MaxSinglePngBytes)
                throw new InvalidDataException($"Encoded PNG size invalid or exceeds 64 MiB: {texturePackagePath}");

            RequireAllocationBudget(checked(_allocatedBudgetBytes + _cornerReservationBytes),
                checked(decodeBytes * 3 + encoded.Size * 2));
            var pngBytes = encoded.ToArray();
            ReserveBudget(pngBytes.LongLength, texturePackagePath);
            _decodedPngCache[texturePackagePath] = pngBytes;
            return (pngBytes, tex.IsNormalMap);
        }

        private void ReserveBudget(long bytes, string context)
        {
            var next = checked(_allocatedBudgetBytes + bytes);
            RequireAllocationBudget(checked(next + _cornerReservationBytes), 0);
            _allocatedBudgetBytes = next;
        }

        private void ReserveSectionCorners(int faces)
        {
            _cornerReservationBytes = RequireSectionCornersFit(faces);
        }

        private long RequireSectionCornersFit(int faces)
        {
            var next = checked(_cornerReservationBytes + (long)faces * 3 * 1280);
            RequireAllocationBudget(checked(_allocatedBudgetBytes + next), 0);
            return next;
        }

        private USkeletalMesh LoadSkeletalMesh(string packagePath)
        {
            _ct.ThrowIfCancellationRequested();
            var mesh = _provider.LoadSingleExport<USkeletalMesh>(packagePath);
            _provider.ThrowIfFailed();
            return mesh ?? throw new InvalidDataException($"Asset did not resolve to USkeletalMesh: {packagePath}");
        }

        private UStaticMesh LoadStaticMesh(string packagePath)
        {
            _ct.ThrowIfCancellationRequested();
            var mesh = _provider.LoadSingleExport<UStaticMesh>(packagePath);
            _provider.ThrowIfFailed();
            return mesh ?? throw new InvalidDataException($"Asset did not resolve to UStaticMesh: {packagePath}");
        }

        private JsonArray LoadMetadataPackage(string packagePath, int depth)
        {
            _ct.ThrowIfCancellationRequested();
            if (depth > MaxMetadataDepth)
                throw new InvalidDataException($"Metadata resolution depth exceeded {MaxMetadataDepth} at '{packagePath}'.");

            var key = Mw5PackageProvider.NormalizeGamePath(packagePath);
            if (_metadataCache.TryGetValue(key, out var cached))
                return cached;
            if (!_activeMetadata.Add(key))
                throw new InvalidDataException($"Recursive metadata cycle detected at '{key}'.");
            if (_metadataCache.Count >= MaxMetadataPackages)
                throw new InvalidDataException($"Metadata package limit ({MaxMetadataPackages}) exceeded.");

            try
            {
                var pkg = _provider.LoadPackage(key);
                Mw5PackageProvider.RequireExportCount(pkg.ExportMapLength, key);
                _provider.ThrowIfFailed();
                var exports = pkg.GetExports();
                _provider.ThrowIfFailed();

                using var writer = new BoundedStringWriter(MaxSerializedMetadataBytes - _serializedMetadataBytes);
                var serializer = Newtonsoft.Json.JsonSerializer.CreateDefault();
                serializer.Serialize(writer, exports);
                _serializedMetadataBytes = checked(_serializedMetadataBytes + writer.BytesWritten);

                var parsed = JsonNode.Parse(writer.ToString()) as JsonArray
                    ?? throw new InvalidDataException($"Metadata package '{key}' did not serialize to a JSON export array.");
                _metadataCache[key] = parsed;
                return parsed;
            }
            finally
            {
                _activeMetadata.Remove(key);
            }
        }

        private string ResolveChassisPrimaryAsset(string primaryName, string? suffixFallback, string context)
        {
            var resolved = TryResolveChassisPrimaryAsset(primaryName, suffixFallback);
            if (resolved is null)
                throw new InvalidDataException($"Could not resolve chassis primary asset '{primaryName}' for {context}.");
            return resolved;
        }

        private string? TryResolveChassisPrimaryAsset(string primaryName, string? suffixFallback)
        {
            var chassisToken = ChassisNamespaceToken(_variant.Id);
            var candidates = FindPrimaryCandidates(primaryName, p => p.Contains(chassisToken, StringComparison.OrdinalIgnoreCase));
            if (candidates.Count == 0 && !string.IsNullOrEmpty(suffixFallback))
            {
                candidates = FindPrimaryCandidates(
                    primaryName + suffixFallback,
                    p => p.Contains(chassisToken, StringComparison.OrdinalIgnoreCase));
            }
            if (candidates.Count > 1)
                throw new InvalidDataException($"Ambiguous chassis primary asset '{primaryName}' ({candidates.Count} matches).");
            return candidates.Count == 1 ? candidates[0] : null;
        }

        private string ResolveWeaponPrimaryAsset(string primaryName)
        {
            var candidates = FindPrimaryCandidates(
                primaryName,
                p => p.Contains("/Objects/Weapons/", StringComparison.OrdinalIgnoreCase) &&
                     !p.Contains("/Audio/", StringComparison.OrdinalIgnoreCase));
            if (candidates.Count == 0)
                throw new InvalidDataException($"Weapon primary asset '{primaryName}' not found under /Objects/Weapons/.");
            if (candidates.Count > 1)
                throw new InvalidDataException($"Ambiguous weapon primary asset '{primaryName}' ({candidates.Count} matches).");
            return candidates[0];
        }

        private List<string> FindPrimaryCandidates(string baseName, Func<string, bool> predicate)
        {
            if (!_uassetsByBasename.TryGetValue(baseName, out var list))
                return [];
            return list.Where(predicate).Distinct(StringComparer.OrdinalIgnoreCase).ToList();
        }

        private PackageRef? ParseSoftOrObjectRef(JsonNode? node, string context)
        {
            if (node is null)
                return null;

            string? rawPath = null;
            if (node is JsonValue jv && jv.TryGetValue<string>(out var s))
                rawPath = s;
            else if (node is JsonObject obj)
            {
                rawPath = obj["ObjectPath"]?.GetValue<string>()
                    ?? obj["AssetPathName"]?.GetValue<string>()
                    ?? obj["AssetPath"]?["PackageName"]?.GetValue<string>();
            }

            if (string.IsNullOrWhiteSpace(rawPath) ||
                string.Equals(rawPath, "None", StringComparison.OrdinalIgnoreCase))
            {
                return null;
            }

            return NormalizePackageRef(rawPath, context);
        }

        private PackageRef NormalizePackageRef(string raw, string context)
        {
            if (raw.Any(ch => ch < 32) || raw.Contains("..", StringComparison.Ordinal) ||
                raw.Contains('\\') || raw.Contains(':') || raw.StartsWith("//", StringComparison.Ordinal))
            {
                throw new InvalidDataException($"Unsafe package reference '{raw}' in {context}.");
            }

            var trimmed = raw.Trim();
            int? exportIndex = null;
            string? exportName = null;
            string pkgPart = trimmed;

            var uassetIdx = trimmed.IndexOf(".uasset", StringComparison.OrdinalIgnoreCase);
            if (uassetIdx >= 0)
            {
                pkgPart = trimmed[..(uassetIdx + 7)];
                var suffix = trimmed[(uassetIdx + 7)..];
                if (suffix.StartsWith('.') && suffix.Length > 1)
                {
                    var tail = suffix[1..];
                    if (int.TryParse(tail, out var idx))
                        exportIndex = idx;
                    else
                        exportName = tail;
                }
            }
            else
            {
                var dotIdx = trimmed.LastIndexOf('.');
                var slashIdx = trimmed.LastIndexOf('/');
                if (dotIdx > slashIdx && dotIdx >= 0)
                {
                    pkgPart = trimmed[..dotIdx];
                    var tail = trimmed[(dotIdx + 1)..];
                    if (int.TryParse(tail, out var idx))
                        exportIndex = idx;
                    else
                        exportName = tail;
                }
            }

            if (!pkgPart.StartsWith("/Game/", StringComparison.OrdinalIgnoreCase) &&
                !pkgPart.StartsWith("MW5Mercs/Content/", StringComparison.OrdinalIgnoreCase) &&
                !pkgPart.StartsWith("/Engine/", StringComparison.OrdinalIgnoreCase) &&
                !pkgPart.StartsWith("Engine/Content/", StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidDataException($"Package reference outside archive content namespaces refused: '{raw}' in {context}.");
            }

            var fixedPath = Mw5PackageProvider.NormalizeGamePath(_provider.FixPath(pkgPart));
            if (!fixedPath.EndsWith(".uasset", StringComparison.OrdinalIgnoreCase))
                fixedPath += ".uasset";

            if (fixedPath.Contains("..", StringComparison.Ordinal) || fixedPath.Contains(':'))
                throw new InvalidDataException($"Normalized path failed safety check: '{fixedPath}' in {context}.");
            if (!_provider.Files.ContainsKey(fixedPath))
                throw new FileNotFoundException($"Referenced package '{fixedPath}' not found in mounted archives ({context}).");

            return new PackageRef(fixedPath, exportIndex, exportName);
        }

        private static (string TypeName, string Name)? ParsePrimaryAssetId(JsonNode? node)
        {
            if (node is not JsonObject obj)
                return null;
            var idObj = obj["Id"] as JsonObject ?? obj;
            var typeName = idObj["PrimaryAssetType"]?["Name"]?.GetValue<string>()
                ?? idObj["PrimaryAssetType"]?.GetValue<string>()
                ?? string.Empty;
            var assetName = idObj["PrimaryAssetName"]?.GetValue<string>();
            if (string.IsNullOrWhiteSpace(assetName) ||
                string.Equals(assetName, "None", StringComparison.OrdinalIgnoreCase))
            {
                return null;
            }
            return (typeName, assetName);
        }

        private static JsonObject SelectSingleExportWithProperty(JsonArray exports, string propName, string context)
        {
            JsonObject? match = null;
            foreach (var node in exports)
            {
                if (node is not JsonObject exp)
                    continue;
                if (exp["Properties"] is JsonObject props && props[propName] is not null)
                {
                    if (match is not null)
                        throw new InvalidDataException($"Ambiguous exports containing property '{propName}' in '{context}'.");
                    match = exp;
                }
            }
            return match ?? throw new InvalidDataException($"Missing required property '{propName}' in '{context}'.");
        }

        private static JsonObject FindCdoExport(JsonArray exports, string context)
        {
            JsonObject? match = null;
            foreach (var node in exports)
            {
                if (node is not JsonObject exp)
                    continue;
                var name = exp["Name"]?.GetValue<string>() ?? string.Empty;
                if (name.StartsWith("Default__", StringComparison.OrdinalIgnoreCase))
                {
                    if (match is not null)
                        throw new InvalidDataException($"Ambiguous CDO exports in '{context}'.");
                    match = exp;
                }
            }
            return match ?? throw new InvalidDataException($"Missing CDO export (Default__*) in '{context}'.");
        }

        private static JsonObject ResolveInternalExport(JsonArray exports, PackageRef reference, string context)
        {
            if (reference.ExportIndex.HasValue)
            {
                var idx = reference.ExportIndex.Value;
                if (idx >= 0 && idx < exports.Count && exports[idx] is JsonObject byIdx)
                    return byIdx;
                throw new InvalidDataException($"Export index {idx} out of range in '{context}'.");
            }
            if (!string.IsNullOrWhiteSpace(reference.ExportName))
            {
                JsonObject? found = null;
                foreach (var n in exports)
                {
                    if (n is JsonObject obj && string.Equals(obj["Name"]?.GetValue<string>(), reference.ExportName, StringComparison.OrdinalIgnoreCase))
                    {
                        if (found is not null)
                            throw new InvalidDataException($"Ambiguous export '{reference.ExportName}' in '{context}'.");
                        found = obj;
                    }
                }
                if (found is not null)
                    return found;
            }
            throw new InvalidDataException($"Could not resolve referenced internal export in '{context}'.");
        }

        private static JsonObject ResolveMaterialExport(JsonArray exports, PackageRef matRef)
        {
            if (matRef.ExportIndex.HasValue && matRef.ExportIndex.Value >= 0 && matRef.ExportIndex.Value < exports.Count &&
                exports[matRef.ExportIndex.Value] is JsonObject byIdx)
            {
                return byIdx;
            }
            JsonObject? baseMat = null;
            foreach (var n in exports)
            {
                if (n is JsonObject obj)
                {
                    var type = obj["Type"]?.GetValue<string>() ?? string.Empty;
                    if (type.Contains("MaterialInstance", StringComparison.OrdinalIgnoreCase))
                        return obj;
                    if (type.Equals("Material", StringComparison.OrdinalIgnoreCase))
                        baseMat ??= obj;
                }
            }
            if (baseMat is not null)
                return baseMat;
            return exports.Count == 1 && exports[0] is JsonObject single
                ? single
                : throw new InvalidDataException($"Unable to resolve Material/MaterialInstance export in '{matRef.PackagePath}'.");
        }

        private List<PackageRef?>? ParseOverrideMaterials(JsonNode? node)
        {
            if (node is not JsonArray arr || arr.Count == 0)
                return null;
            var list = new List<PackageRef?>(arr.Count);
            foreach (var item in arr)
                list.Add(ParseSoftOrObjectRef(item, "OverrideMaterials"));
            return list;
        }

        internal static (Vector3 Pos, Quaternion Rot, Vector3 Scale) ReadRelativeTransform(JsonObject? props)
        {
            var pos = Vector3.Zero;
            var rot = Quaternion.Identity;
            var scale = Vector3.One;
            if (props is null)
                return (pos, rot, scale);

            if (props["RelativeLocation"] is JsonObject loc)
                pos = Mw5NeutralGlb.ConvertUePoint(ReadFloat(loc["X"]), ReadFloat(loc["Y"]), ReadFloat(loc["Z"]));
            if (props["RelativeRotation"] is JsonObject r)
            {
                var q = new FRotator(ReadFloat(r["Pitch"]), ReadFloat(r["Yaw"]), ReadFloat(r["Roll"])).Quaternion();
                rot = Mw5NeutralGlb.ConvertUeQuat(q.X, q.Y, q.Z, q.W);
            }
            if (props["RelativeScale3D"] is JsonObject s)
                scale = Mw5NeutralGlb.ConvertUeScale(ReadFloat(s["X"], 1f), ReadFloat(s["Y"], 1f), ReadFloat(s["Z"], 1f));

            return (pos, rot, scale);
        }

        private static float ReadFloat(JsonNode? n, float fallback = 0f) =>
            n is JsonValue jv && jv.TryGetValue<double>(out var d) && double.IsFinite(d) ? (float)d : fallback;

        private static JsonNode? GetProp(JsonObject export, string propName) =>
            (export["Properties"] as JsonObject)?[propName];

        private static JsonObject RequireObject(JsonNode? node, string context) =>
            node as JsonObject ?? throw new InvalidDataException($"Expected JSON object at '{context}'.");

        private static HashSet<string> ReadStringArray(JsonNode? node)
        {
            var set = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            if (node is JsonArray arr)
            {
                foreach (var item in arr)
                {
                    var s = item?.GetValue<string>();
                    if (!string.IsNullOrWhiteSpace(s))
                        set.Add(s);
                }
            }
            return set;
        }
    }

    internal static string? ChooseFinishedColourMap(IReadOnlyList<string> names)
    {
        if (names.Count == 1)
            return names[0];
        var exact = names.Where(name => name.Equals("BaseColor", StringComparison.OrdinalIgnoreCase)).ToArray();
        return exact.Length == 1 ? exact[0] : null;
    }

    private sealed class MaterialAndTextureBuilder
    {
        private readonly ExtractionContext _ctx;
        private readonly List<Mw5NeutralMaterial> _materials = new();
        private readonly List<Mw5NeutralImage> _images = new();
        private readonly Dictionary<string, int> _slotToMatIndex = new(StringComparer.OrdinalIgnoreCase);
        private readonly HashSet<string> _usedMatNames = new(StringComparer.OrdinalIgnoreCase);
        private readonly HashSet<string> _usedImageNames = new(StringComparer.OrdinalIgnoreCase);

        public IReadOnlyList<Mw5NeutralMaterial> Materials => _materials;
        public IReadOnlyList<Mw5NeutralImage> Images => _images;

        public MaterialAndTextureBuilder(ExtractionContext ctx) => _ctx = ctx;

        public int GetOrBuildMaterial(string slotName, PackageRef? nativeMatRef, SkinSlotOverride? skinOverride)
        {
            var key = $"{slotName}|{nativeMatRef?.PackagePath ?? ""}|{skinOverride?.MaterialInstance?.PackagePath ?? ""}";
            if (_slotToMatIndex.TryGetValue(key, out var existing))
                return existing;

            if (_materials.Count >= Mw5NeutralGlb.MaxMaterials)
                throw new InvalidDataException($"Material count exceeded limit of {Mw5NeutralGlb.MaxMaterials}.");

            var matStableName = Mw5NeutralGlb.SanitizeStableId(slotName, "mat", _usedMatNames);
            var effectiveMatRef = skinOverride?.MaterialInstance ?? nativeMatRef;
            var texturesByParam = new Dictionary<string, PackageRef>(StringComparer.OrdinalIgnoreCase);
            // Scalar/vector/switch parameters resolved from the material instance
            // chain; the skin override (the game's default look) wins per name,
            // exactly like texture parameters.
            var parametersByName = new Dictionary<string, Mw5MaterialParameter>(StringComparer.OrdinalIgnoreCase);

            var omitted = new List<string>();
            if (effectiveMatRef is not null)
            {
                var resolved = _ctx.ResolveMaterialInstanceParameters(effectiveMatRef, depth: 2);
                omitted.AddRange(resolved.OmittedParameters);
                foreach (var (p, r) in resolved.Textures)
                    texturesByParam[p] = r;
                foreach (var (p, param) in resolved.Parameters)
                    parametersByName[p] = param;
            }
            if (skinOverride is not null)
            {
                foreach (var (p, r) in skinOverride.TextureOverrides)
                    texturesByParam[p] = r;
                omitted.AddRange(skinOverride.OmittedParameters);
                foreach (var (p, param) in skinOverride.ParameterOverrides)
                    SetParameter(parametersByName, p, param, $"skin slot {skinOverride.SlotName}", omitted);
            }

            int? baseColorIdx = null;
            var normalMaps = new Dictionary<string, int>();
            var paramEntries = new List<(string ParameterName, int ImageIndex, string Role)>();

            foreach (var (paramName, texRef) in texturesByParam.OrderBy(kv => kv.Key, StringComparer.OrdinalIgnoreCase))
            {
                if (_images.Count >= Mw5NeutralGlb.MaxImages)
                    throw new InvalidDataException($"Image count exceeded limit of {Mw5NeutralGlb.MaxImages}.");

                var (pngBytes, isNormalFlag) = _ctx.DecodeTexturePng(texRef.PackagePath);
                var role = ClassifyTextureRole(paramName, isNormalFlag);

                var imgIndex = _images.Count;
                var imgName = Mw5NeutralGlb.SanitizeStableId($"{matStableName}_{paramName}", "img", _usedImageNames);
                _images.Add(new Mw5NeutralImage(imgName, matStableName, role, paramName, pngBytes));
                paramEntries.Add((paramName, imgIndex, role));

                if (isNormalFlag)
                    normalMaps[paramName] = imgIndex;
            }
            var colourNames = paramEntries.Where(entry => entry.Role == "base-color")
                .Select(entry => entry.ParameterName).ToArray();
            var colourName = ChooseFinishedColourMap(colourNames);
            if (colourName is not null)
                baseColorIdx = paramEntries.Single(entry => entry.ParameterName == colourName).ImageIndex;
            else if (colourNames.Length > 1)
                omitted.Add("Ambiguous finished colour maps; no source albedo bound: "
                    + string.Join(", ", colourNames.Select(name => $"'{name}'")) + ".");
            int? normalIdx = ChooseSurfaceNormal(normalMaps.Keys) is { } chosen
                ? normalMaps[chosen] : null;

            var note = MaterialFallbackNote(effectiveMatRef is not null,
                paramEntries.Count > 0, baseColorIdx.HasValue);
            if (note is not null)
                _ctx.AddOmission($"material_fallback_{_ctx.SceneLabel}_{matStableName}", note, $"{_ctx.SceneLabel}.{matStableName}");

            var sourceMatName = effectiveMatRef is null ? null : Path.GetFileNameWithoutExtension(effectiveMatRef.PackagePath);
            var matIndex = _materials.Count;
            _materials.Add(new Mw5NeutralMaterial(
                matStableName,
                slotName,
                sourceMatName,
                baseColorIdx,
                normalIdx,
                paramEntries,
                note,
                parametersByName.Values.ToList(), omitted));
            _slotToMatIndex[key] = matIndex;
            return matIndex;
        }

        private static string ClassifyTextureRole(string paramName, bool isNormalFlag)
        {
            var p = paramName.Trim();
            if (isNormalFlag ||
                p.Equals("NormalMap", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("WindowNormal", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("Normal", StringComparison.OrdinalIgnoreCase) ||
                p.EndsWith("NormalMap", StringComparison.OrdinalIgnoreCase) ||
                p.EndsWith("Normal", StringComparison.OrdinalIgnoreCase))
            {
                return "normal";
            }

            // Never classify paint/camo/wear/metal/emissive/roughness masks as base-color
            if (p.Contains("Mask", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Paint", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Camo", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Wear", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Metal", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Emissive", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Rough", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Grunge", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Opacity", StringComparison.OrdinalIgnoreCase) ||
                p.Contains("Tint", StringComparison.OrdinalIgnoreCase))
            {
                return "other";
            }

            if (p.Equals("BaseColor", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("BaseColorMap", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("Albedo", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("AlbedoMap", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("Diffuse", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("DiffuseMap", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("ColorMap", StringComparison.OrdinalIgnoreCase) ||
                p.Equals("MainTex", StringComparison.OrdinalIgnoreCase))
            {
                return "base-color";
            }

            return "other";
        }
    }

    private sealed class BoundedStringWriter : TextWriter
    {
        private readonly long _maxBytes;
        private readonly StringBuilder _sb = new();
        public long BytesWritten { get; private set; }
        public override Encoding Encoding => Encoding.UTF8;

        public BoundedStringWriter(long maxBytes) => _maxBytes = maxBytes;

        public override void Write(char value)
        {
            BytesWritten += 2;
            if (BytesWritten > _maxBytes)
                throw new InvalidDataException("Metadata serialization exceeded 8 MiB budget.");
            _sb.Append(value);
        }

        public override void Write(string? value)
        {
            if (string.IsNullOrEmpty(value))
                return;
            BytesWritten += value.Length * 2L;
            if (BytesWritten > _maxBytes)
                throw new InvalidDataException("Metadata serialization exceeded 8 MiB budget.");
            _sb.Append(value);
        }

        public override string ToString() => _sb.ToString();
    }
}
