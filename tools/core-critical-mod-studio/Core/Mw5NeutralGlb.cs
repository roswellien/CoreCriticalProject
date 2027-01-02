using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Numerics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

internal sealed record Mw5TextureBinding(int Image, string Material, string Role);

// A material-instance scalar/vector/switch parameter carried out of the donor's
// skin asset or material instance. Kind is "vector" (RGBA, four values), "scalar"
// (one value) or "switch" (one 0/1 value). The albedo bake reads these so a mech
// gets the game's own colours instead of the neutral grey fallback.
internal sealed record Mw5MaterialParameter(string Name, string Kind, IReadOnlyList<double> Value);

internal sealed record Mw5NeutralImage(
    string Name,
    string MaterialName,
    string Role,
    string ParameterName,
    byte[] PngBytes);

internal sealed record Mw5NeutralMaterial(
    string Name,
    string SlotName,
    string? SourceMaterialName,
    int? BaseColorImageIndex,
    int? NormalImageIndex,
    IReadOnlyList<(string ParameterName, int ImageIndex, string Role)> TextureParameters,
    string? Note,
    IReadOnlyList<Mw5MaterialParameter> Parameters,
    IReadOnlyList<string>? OmittedParameters = null);

internal sealed record Mw5NeutralJoint(
    string Name,
    int ParentIndex,
    Vector3 LocalPosition,
    Quaternion LocalRotation,
    Vector3 LocalScale,
    string? SocketKind = null);

internal sealed record Mw5NeutralSocket(
    string Name,
    int ParentJointIndex,
    Vector3 LocalPosition,
    Quaternion LocalRotation,
    Vector3 LocalScale,
    string Kind = "other");

internal sealed record Mw5NeutralVertex(
    Vector3 Position,
    Vector3 Normal,
    Vector2 Uv0,
    ushort J0,
    ushort J1,
    ushort J2,
    ushort J3,
    float W0,
    float W1,
    float W2,
    float W3);

internal sealed record Mw5NeutralPrimitive(
    string Name,
    int MaterialIndex,
    IReadOnlyList<Mw5NeutralVertex> Vertices,
    IReadOnlyList<uint> Indices);

internal sealed record Mw5RigidMeshAttachment(
    string Name,
    int ParentJointIndex,
    Vector3 LocalPosition,
    Quaternion LocalRotation,
    Vector3 LocalScale,
    IReadOnlyList<Mw5NeutralPrimitive> Primitives);

internal sealed record Mw5NeutralScene(
    string RootName,
    IReadOnlyList<Mw5NeutralJoint> Joints,
    IReadOnlyList<Mw5NeutralSocket> Sockets,
    IReadOnlyList<Mw5NeutralMaterial> Materials,
    IReadOnlyList<Mw5NeutralImage> Images,
    IReadOnlyList<Mw5NeutralPrimitive> SkinnedPrimitives,
    IReadOnlyList<Mw5RigidMeshAttachment> RigidAttachments);

internal sealed record Mw5GlbWriteResult(
    string Sha256,
    long Bytes,
    IReadOnlyList<Mw5TextureBinding> TextureBindings);

internal static class Mw5NeutralGlb
{
    internal const int MaxTriangles = 139_810;
    internal const int MaxJoints = 4096;
    internal const int MaxSockets = 1024;
    internal const int MaxImages = 256;
    internal const int MaxMaterials = 256;
    // Per-material scalar/vector/switch parameter budget for the neutral inventory.
    internal const int MaxMaterialParameters = 128;
    // Parameter values are colours/scalars; keep them finite and far inside double range.
    internal const double MaxParameterMagnitude = 1e6;
    internal const long MaxGlbBytes = 512L * 1024 * 1024;

    private const uint GlbMagic = 0x46546C67; // "glTF"
    private const uint GlbVersion = 2;
    private const uint ChunkTypeJson = 0x4E4F534A; // "JSON"
    private const uint ChunkTypeBin = 0x004E4942; // "BIN\0"

    internal static Vector3 ConvertUePoint(float x, float y, float z) =>
        new(x * 0.01f, z * 0.01f, y * 0.01f);

    internal static Vector3 ConvertUeScale(float x, float y, float z)
    {
        var scale = new Vector3(x, z, y);
        RequireFinite(scale, "source scale");
        if (x == 0 || y == 0 || z == 0)
            throw new InvalidDataException("Source scale is singular.");
        return scale;
    }

    internal static Vector3 ConvertUeNormal(float x, float y, float z)
    {
        var v = new Vector3(x, z, y);
        var len = v.Length();
        if (!float.IsFinite(len) || len <= 1e-7f)
            throw new InvalidDataException("Source normal is zero or non-finite.");
        return v / len;
    }

    internal static Quaternion ConvertUeQuat(float x, float y, float z, float w)
    {
        // For the reflected basis S(x,y,z)=(x,z,y), rotations become S*R*S.
        // Quaternion vector components are axial: det(S)*S*q.xyz, not S*q.xyz.
        var q = new Quaternion(-x, -z, -y, w);
        var len = q.Length();
        if (!float.IsFinite(len) || len <= 1e-7f)
            throw new InvalidDataException("Source rotation is zero or non-finite.");
        return Quaternion.Normalize(q);
    }

    internal static Matrix4x4 ComposeLocalMatrix(Vector3 pos, Quaternion rot, Vector3 scale)
    {
        var q = ValidateTransform(pos, rot, scale);
        return Matrix4x4.CreateScale(scale) *
               Matrix4x4.CreateFromQuaternion(q) *
               Matrix4x4.CreateTranslation(pos);
    }

    private static Quaternion ValidateTransform(Vector3 pos, Quaternion rot, Vector3 scale)
    {
        RequireFinite(pos, "transform position");
        RequireFinite(rot, "transform rotation");
        RequireFinite(scale, "transform scale");
        var length = rot.Length();
        if (!float.IsFinite(length) || length <= 1e-7f)
            throw new InvalidDataException("Transform rotation is zero or non-finite.");
        if (scale.X == 0 || scale.Y == 0 || scale.Z == 0)
            throw new InvalidDataException("Transform scale is singular.");
        return Quaternion.Normalize(rot);
    }

    internal static Matrix4x4[] ComputeJointWorldMatrices(IReadOnlyList<Mw5NeutralJoint> joints)
    {
        if (joints.Count > MaxJoints)
            throw new InvalidDataException($"Joint count {joints.Count} exceeds limit of {MaxJoints}.");

        var world = new Matrix4x4[joints.Count];
        var state = new byte[joints.Count]; // 0 = unvisited, 1 = visiting, 2 = done

        Matrix4x4 Resolve(int idx)
        {
            if (state[idx] == 2)
                return world[idx];
            if (state[idx] == 1)
                throw new InvalidDataException($"Cyclic joint hierarchy detected at joint '{joints[idx].Name}'.");

            state[idx] = 1;
            var j = joints[idx];
            RequireFinite(j.LocalPosition, $"joint[{idx}].position");
            RequireFinite(j.LocalRotation, $"joint[{idx}].rotation");
            RequireFinite(j.LocalScale, $"joint[{idx}].scale");

            var local = ComposeLocalMatrix(j.LocalPosition, j.LocalRotation, j.LocalScale);
            if (j.ParentIndex < -1 || j.ParentIndex >= joints.Count || j.ParentIndex == idx)
                throw new InvalidDataException($"Invalid parent index {j.ParentIndex} for joint '{j.Name}'.");

            var result = j.ParentIndex < 0 ? local : local * Resolve(j.ParentIndex);
            RequireFinite(result, $"joint[{idx}].world");
            world[idx] = result;
            state[idx] = 2;
            return result;
        }

        for (var i = 0; i < joints.Count; i++)
            Resolve(i);

        return world;
    }

    internal static Matrix4x4 InvertAffineRest(Matrix4x4 world)
    {
        if (!Matrix4x4.Invert(world, out var inverse))
            throw new InvalidDataException("Joint rest matrix is not invertible.");
        RequireFinite(inverse, "inverse bind");
        if (Math.Abs(inverse.M14) > 1e-5f || Math.Abs(inverse.M24) > 1e-5f
            || Math.Abs(inverse.M34) > 1e-5f || Math.Abs(inverse.M44 - 1) > 1e-5f)
            throw new InvalidDataException("Joint inverse bind is not affine.");
        // TRS world matrices are analytically affine. General float inversion can
        // round the fixed homogeneous coordinate; keep the neutral contract exact.
        inverse.M14 = inverse.M24 = inverse.M34 = 0;
        inverse.M44 = 1;
        return inverse;
    }

    internal static string SanitizeStableId(string raw, string fallbackPrefix, HashSet<string> usedCaseInsensitive)
    {
        var sb = new StringBuilder(raw.Length);
        foreach (var ch in raw)
        {
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                ch == '_' || ch == '-' || ch == '.')
            {
                sb.Append(ch);
            }
            else
            {
                sb.Append('_');
            }
        }

        var candidate = sb.ToString().Trim('.');
        if (candidate.Length == 0 || !IsValidStableIdStart(candidate[0]))
            candidate = $"{fallbackPrefix}_{candidate}";
        if (candidate.Length > 110)
            candidate = candidate[..110];

        var unique = candidate;
        var suffix = 1;
        while (!usedCaseInsensitive.Add(unique))
        {
            unique = $"{candidate}_{suffix++}";
        }

        return unique;
    }

    private static bool IsValidStableIdStart(char c) =>
        (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';

    internal static Mw5GlbWriteResult Write(Mw5NeutralScene scene, string outputPath)
    {
        ArgumentNullException.ThrowIfNull(scene);
        ValidateSceneBounds(scene);

        var jointWorld = ComputeJointWorldMatrices(scene.Joints);
        var bin = new MemoryStream();
        var bufferViews = new JsonArray();
        var accessors = new JsonArray();
        var images = new JsonArray();
        var textures = new JsonArray();
        var materials = new JsonArray();
        var meshes = new JsonArray();
        var nodes = new JsonArray();
        var skins = new JsonArray();
        var bindings = new List<Mw5TextureBinding>(scene.Images.Count);
        var imageViews = new Dictionary<string, int>(StringComparer.Ordinal);

        // 1. Images & texture bindings
        for (var i = 0; i < scene.Images.Count; i++)
        {
            var img = scene.Images[i];
            if (img.PngBytes is null || img.PngBytes.Length == 0)
                throw new InvalidDataException($"Image '{img.Name}' has empty PNG payload.");

            // Keep a distinct image/ownership record for every material parameter,
            // while storing identical encoded pixels only once in the neutral BIN.
            var digest = Convert.ToHexString(SHA256.HashData(img.PngBytes));
            if (!imageViews.TryGetValue(digest, out var bvIndex))
            {
                bvIndex = AppendBufferView(bin, bufferViews, img.PngBytes, target: null);
                imageViews.Add(digest, bvIndex);
            }
            images.Add(new JsonObject
            {
                ["name"] = img.Name,
                ["bufferView"] = bvIndex,
                ["mimeType"] = "image/png"
            });
            bindings.Add(new Mw5TextureBinding(i, img.MaterialName, img.Role));
        }

        // 2. Materials (and glTF texture wrappers only for genuine base-color / normal binds)
        var imageToTextureIndex = new Dictionary<int, int>();
        int GetOrCreateGltfTexture(int imageIndex)
        {
            if (imageToTextureIndex.TryGetValue(imageIndex, out var existing))
                return existing;
            var texIdx = textures.Count;
            textures.Add(new JsonObject { ["source"] = imageIndex });
            imageToTextureIndex[imageIndex] = texIdx;
            return texIdx;
        }

        for (var i = 0; i < scene.Materials.Count; i++)
        {
            var mat = scene.Materials[i];
            var pbr = new JsonObject
            {
                ["baseColorFactor"] = mat.BaseColorImageIndex.HasValue
                    ? new JsonArray(1.0, 1.0, 1.0, 1.0)
                    : new JsonArray(0.65, 0.65, 0.65, 1.0),
                ["metallicFactor"] = 0.0,
                ["roughnessFactor"] = 0.7
            };

            if (mat.BaseColorImageIndex.HasValue)
            {
                pbr["baseColorTexture"] = new JsonObject
                {
                    ["index"] = GetOrCreateGltfTexture(mat.BaseColorImageIndex.Value)
                };
            }

            var matObj = new JsonObject
            {
                ["name"] = mat.Name,
                ["pbrMetallicRoughness"] = pbr
            };

            if (mat.NormalImageIndex.HasValue)
            {
                matObj["normalTexture"] = new JsonObject
                {
                    ["index"] = GetOrCreateGltfTexture(mat.NormalImageIndex.Value)
                };
            }

            var texParamsArr = new JsonArray();
            foreach (var tp in mat.TextureParameters)
            {
                texParamsArr.Add(new JsonObject
                {
                    ["parameter"] = tp.ParameterName,
                    ["image"] = tp.ImageIndex,
                    ["role"] = tp.Role
                });
            }

            // Scalar/vector/switch parameters ride in extras beside the raw maps.
            // Bounds are enforced here so a hostile or corrupt source cannot make
            // the neutral GLB grow unbounded through parameter names or values.
            var vectorParams = new JsonArray();
            var scalarParams = new JsonArray();
            var switchParams = new JsonArray();
            foreach (var parameter in RequireValidParameters(mat))
            {
                var entry = new JsonObject
                {
                    ["name"] = parameter.Name,
                    ["value"] = new JsonArray(parameter.Value.Select(v => (JsonNode)JsonValue.Create(v)).ToArray())
                };
                switch (parameter.Kind)
                {
                    case "vector": vectorParams.Add(entry); break;
                    case "scalar": scalarParams.Add(entry); break;
                    default: switchParams.Add(entry); break;
                }
            }

            var extras = new JsonObject
            {
                ["slotName"] = mat.SlotName,
                ["textureParameters"] = texParamsArr,
                ["vectorParameters"] = vectorParams,
                ["scalarParameters"] = scalarParams,
                ["switchParameters"] = switchParams
            };
            if (!string.IsNullOrWhiteSpace(mat.SourceMaterialName))
                extras["sourceMaterial"] = mat.SourceMaterialName;
            if (!string.IsNullOrWhiteSpace(mat.Note))
                extras["note"] = mat.Note;
            if (mat.OmittedParameters is { Count: > 0 })
                extras["omittedParameters"] = new JsonArray(mat.OmittedParameters
                    .Select(note => (JsonNode)JsonValue.Create(note)!).ToArray());
            matObj["extras"] = extras;

            materials.Add(matObj);
        }

        // 3. Build node tree: joints first (0 .. J-1)
        var sceneRootNodes = new JsonArray();
        var nodeChildren = new Dictionary<int, List<int>>();

        for (var i = 0; i < scene.Joints.Count; i++)
        {
            var j = scene.Joints[i];
            var nodeObj = CreateTransformNode(j.Name, j.LocalPosition, j.LocalRotation, j.LocalScale);
            if (j.SocketKind is not null)
                nodeObj["extras"] = new JsonObject { ["donorSocketKind"] = j.SocketKind };
            nodes.Add(nodeObj);

            if (j.ParentIndex < 0)
                sceneRootNodes.Add(i);
            else
                AddChild(nodeChildren, j.ParentIndex, i);
        }

        // 4. Sockets as empty child nodes
        for (var i = 0; i < scene.Sockets.Count; i++)
        {
            var s = scene.Sockets[i];
            RequireFinite(s.LocalPosition, $"socket[{i}].position");
            RequireFinite(s.LocalRotation, $"socket[{i}].rotation");
            RequireFinite(s.LocalScale, $"socket[{i}].scale");

            var nodeIdx = nodes.Count;
            var socketNode = CreateTransformNode(s.Name, s.LocalPosition, s.LocalRotation, s.LocalScale);
            socketNode["extras"] = new JsonObject { ["donorSocketKind"] = s.Kind };
            nodes.Add(socketNode);

            if (s.ParentJointIndex < 0)
                sceneRootNodes.Add(nodeIdx);
            else if (s.ParentJointIndex < scene.Joints.Count)
                AddChild(nodeChildren, s.ParentJointIndex, nodeIdx);
            else
                throw new InvalidDataException($"Socket '{s.Name}' references invalid parent joint {s.ParentJointIndex}.");
        }

        // 5. Combined skin (if skinned primitives exist)
        var hasSkin = scene.SkinnedPrimitives.Count > 0 && scene.Joints.Count > 0;
        if (hasSkin)
        {
            var invBindBytes = new byte[scene.Joints.Count * 16 * sizeof(float)];
            var span = invBindBytes.AsSpan();
            for (var i = 0; i < scene.Joints.Count; i++)
            {
                var invBind = InvertAffineRest(jointWorld[i]);
                WriteMatrix4x4Gltf(span.Slice(i * 64, 64), invBind);
            }

            var invBindBv = AppendBufferView(bin, bufferViews, invBindBytes, target: null);
            var invBindAccessor = accessors.Count;
            accessors.Add(new JsonObject
            {
                ["bufferView"] = invBindBv,
                ["componentType"] = 5126, // FLOAT
                ["count"] = scene.Joints.Count,
                ["type"] = "MAT4"
            });

            var jointIndices = new JsonArray();
            for (var i = 0; i < scene.Joints.Count; i++)
                jointIndices.Add(i);

            skins.Add(new JsonObject
            {
                ["name"] = $"{scene.RootName}_skin",
                ["inverseBindMatrices"] = invBindAccessor,
                ["joints"] = jointIndices
            });
        }

        // 6. Skinned primitives (one mesh node per primitive or grouped; per-primitive preserves clean object names)
        for (var i = 0; i < scene.SkinnedPrimitives.Count; i++)
        {
            var prim = scene.SkinnedPrimitives[i];
            var meshIdx = AppendMesh(
                prim.Name,
                [prim],
                skinned: hasSkin,
                scene.Joints.Count,
                scene.Materials.Count,
                bin,
                bufferViews,
                accessors,
                meshes);

            var nodeIdx = nodes.Count;
            var meshNode = new JsonObject
            {
                ["name"] = prim.Name,
                ["mesh"] = meshIdx
            };
            if (hasSkin)
                meshNode["skin"] = 0;
            nodes.Add(meshNode);
            sceneRootNodes.Add(nodeIdx);
        }

        // 7. Rigid attachments (no skin, attached to parent joint or scene root)
        for (var i = 0; i < scene.RigidAttachments.Count; i++)
        {
            var rigid = scene.RigidAttachments[i];
            if (rigid.Primitives.Count == 0)
                continue;

            RequireFinite(rigid.LocalPosition, $"rigid[{i}].position");
            RequireFinite(rigid.LocalRotation, $"rigid[{i}].rotation");
            RequireFinite(rigid.LocalScale, $"rigid[{i}].scale");

            var meshIdx = AppendMesh(
                rigid.Name,
                rigid.Primitives,
                skinned: false,
                scene.Joints.Count,
                scene.Materials.Count,
                bin,
                bufferViews,
                accessors,
                meshes);

            var nodeIdx = nodes.Count;
            var nodeObj = CreateTransformNode(rigid.Name, rigid.LocalPosition, rigid.LocalRotation, rigid.LocalScale);
            nodeObj["mesh"] = meshIdx;
            nodes.Add(nodeObj);

            if (rigid.ParentJointIndex < 0)
                sceneRootNodes.Add(nodeIdx);
            else if (rigid.ParentJointIndex < scene.Joints.Count)
                AddChild(nodeChildren, rigid.ParentJointIndex, nodeIdx);
            else
                throw new InvalidDataException($"Rigid attachment '{rigid.Name}' references invalid parent joint {rigid.ParentJointIndex}.");
        }

        // Attach children arrays to parent nodes
        foreach (var (parentIdx, children) in nodeChildren)
        {
            var arr = new JsonArray();
            foreach (var c in children)
                arr.Add(c);
            nodes[parentIdx]!.AsObject()["children"] = arr;
        }

        PadStream(bin, 0x00);
        var binBytes = bin.ToArray();

        var root = new JsonObject
        {
            ["asset"] = new JsonObject
            {
                ["version"] = "2.0",
                ["generator"] = "CoreCriticalModStudio.Mw5NeutralGlb"
            },
            ["scene"] = 0,
            ["scenes"] = new JsonArray
            {
                new JsonObject
                {
                    ["name"] = scene.RootName,
                    ["nodes"] = sceneRootNodes
                }
            },
            ["nodes"] = nodes,
            ["meshes"] = meshes,
            ["materials"] = materials,
            ["accessors"] = accessors,
            ["bufferViews"] = bufferViews,
            ["buffers"] = new JsonArray
            {
                new JsonObject { ["byteLength"] = binBytes.Length }
            }
        };

        if (images.Count > 0)
            root["images"] = images;
        if (textures.Count > 0)
            root["textures"] = textures;
        if (skins.Count > 0)
            root["skins"] = skins;

        var jsonBytes = JsonSerializer.SerializeToUtf8Bytes(root, new JsonSerializerOptions { WriteIndented = false });
        var paddedJsonLen = Align4(jsonBytes.Length);
        var totalLength = 12L + 8L + paddedJsonLen + 8L + binBytes.Length;
        if (totalLength > MaxGlbBytes)
            throw new InvalidDataException($"GLB output size {totalLength} exceeds 512 MiB limit.");

        using var outStream = new FileStream(outputPath, FileMode.CreateNew, FileAccess.Write, FileShare.None);
        Span<byte> header = stackalloc byte[12];
        BinaryPrimitives.WriteUInt32LittleEndian(header[0..4], GlbMagic);
        BinaryPrimitives.WriteUInt32LittleEndian(header[4..8], GlbVersion);
        BinaryPrimitives.WriteUInt32LittleEndian(header[8..12], (uint)totalLength);
        outStream.Write(header);

        Span<byte> chunkHeader = stackalloc byte[8];
        BinaryPrimitives.WriteUInt32LittleEndian(chunkHeader[0..4], (uint)paddedJsonLen);
        BinaryPrimitives.WriteUInt32LittleEndian(chunkHeader[4..8], ChunkTypeJson);
        outStream.Write(chunkHeader);
        outStream.Write(jsonBytes);
        for (var p = jsonBytes.Length; p < paddedJsonLen; p++)
            outStream.WriteByte(0x20);

        BinaryPrimitives.WriteUInt32LittleEndian(chunkHeader[0..4], (uint)binBytes.Length);
        BinaryPrimitives.WriteUInt32LittleEndian(chunkHeader[4..8], ChunkTypeBin);
        outStream.Write(chunkHeader);
        outStream.Write(binBytes);
        outStream.Flush();
        // Release the exclusive writer before opening the immutable result for hashing.
        outStream.Dispose();

        using var readBack = new FileStream(outputPath, FileMode.Open, FileAccess.Read, FileShare.Read);
        var sha = Convert.ToHexString(SHA256.HashData(readBack)).ToLowerInvariant();
        return new Mw5GlbWriteResult(sha, totalLength, bindings);
    }

    // Validate one material's carried parameters and return them in stable order.
    // Unknown kinds, wrong arity, non-finite or oversized values and over-budget
    // counts all refuse here, naming the parameter, so nothing is invented later.
    internal static IReadOnlyList<Mw5MaterialParameter> RequireValidParameters(Mw5NeutralMaterial mat)
    {
        if (mat.Parameters.Count > MaxMaterialParameters)
            throw new InvalidDataException(
                $"Material '{mat.Name}' carries {mat.Parameters.Count} parameters, above the limit of {MaxMaterialParameters}.");
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var ordered = new List<Mw5MaterialParameter>(mat.Parameters.Count);
        foreach (var parameter in mat.Parameters.OrderBy(p => p.Name, StringComparer.Ordinal))
        {
            if (!seen.Add(parameter.Name))
                throw new InvalidDataException($"Material '{mat.Name}' has duplicate parameter name '{parameter.Name}'.");
            var expectedCount = parameter.Kind switch
            {
                "vector" => 4,
                "scalar" => 1,
                "switch" => 1,
                _ => throw new InvalidDataException(
                    $"Material '{mat.Name}' parameter '{parameter.Name}' has unknown kind '{parameter.Kind}'.")
            };
            if (parameter.Value.Count != expectedCount)
                throw new InvalidDataException(
                    $"Material '{mat.Name}' parameter '{parameter.Name}' of kind '{parameter.Kind}' must carry {expectedCount} value(s), got {parameter.Value.Count}.");
            foreach (var value in parameter.Value)
            {
                if (!double.IsFinite(value) || Math.Abs(value) > MaxParameterMagnitude)
                    throw new InvalidDataException(
                        $"Material '{mat.Name}' parameter '{parameter.Name}' has a non-finite or oversized value.");
            }
            if (parameter.Kind == "switch" && parameter.Value[0] != 0.0 && parameter.Value[0] != 1.0)
                throw new InvalidDataException(
                    $"Material '{mat.Name}' switch parameter '{parameter.Name}' must be 0 or 1.");
            ordered.Add(parameter);
        }
        return ordered;
    }

    private static void ValidateSceneBounds(Mw5NeutralScene scene)
    {
        if (scene.Joints.Count > MaxJoints)
            throw new InvalidDataException($"Joint count {scene.Joints.Count} exceeds {MaxJoints}.");
        if (scene.Sockets.Count > MaxSockets)
            throw new InvalidDataException($"Socket count {scene.Sockets.Count} exceeds {MaxSockets}.");
        if (scene.Images.Count > MaxImages)
            throw new InvalidDataException($"Image count {scene.Images.Count} exceeds {MaxImages}.");
        if (scene.Materials.Count > MaxMaterials)
            throw new InvalidDataException($"Material count {scene.Materials.Count} exceeds {MaxMaterials}.");

        long totalTriangles = 0;
        long estimatedBufferBytes = 0;

        foreach (var p in scene.SkinnedPrimitives)
            AccumulatePrimitiveBudget(p, skinned: scene.Joints.Count > 0, ref totalTriangles, ref estimatedBufferBytes);
        foreach (var r in scene.RigidAttachments)
            foreach (var p in r.Primitives)
                AccumulatePrimitiveBudget(p, skinned: false, ref totalTriangles, ref estimatedBufferBytes);

        foreach (var img in scene.Images)
            estimatedBufferBytes = checked(estimatedBufferBytes + (img.PngBytes?.LongLength ?? 0));

        if (totalTriangles <= 0)
            throw new InvalidDataException($"Scene '{scene.RootName}' contains no triangles.");
        if (totalTriangles > MaxTriangles)
            throw new InvalidDataException($"Triangle count {totalTriangles} exceeds limit of {MaxTriangles}.");
        if (estimatedBufferBytes > MaxGlbBytes)
            throw new InvalidDataException($"Estimated GLB buffer size {estimatedBufferBytes} exceeds 512 MiB budget.");
    }

    private static void AccumulatePrimitiveBudget(
        Mw5NeutralPrimitive prim,
        bool skinned,
        ref long totalTriangles,
        ref long estimatedBytes)
    {
        if (prim.Indices.Count == 0 || prim.Indices.Count % 3 != 0)
            throw new InvalidDataException($"Primitive '{prim.Name}' has invalid index count {prim.Indices.Count}.");
        if (prim.Vertices.Count == 0)
            throw new InvalidDataException($"Primitive '{prim.Name}' has no vertices.");

        totalTriangles = checked(totalTriangles + prim.Indices.Count / 3);
        var bytesPerVert = skinned ? (12 + 12 + 8 + 8 + 16) : (12 + 12 + 8);
        estimatedBytes = checked(estimatedBytes + (long)prim.Vertices.Count * bytesPerVert + (long)prim.Indices.Count * 4);
    }

    private static int AppendMesh(
        string meshName,
        IReadOnlyList<Mw5NeutralPrimitive> primitives,
        bool skinned,
        int jointCount,
        int materialCount,
        MemoryStream bin,
        JsonArray bufferViews,
        JsonArray accessors,
        JsonArray meshes)
    {
        var primsArray = new JsonArray();
        foreach (var prim in primitives)
        {
            if (prim.MaterialIndex < 0 || prim.MaterialIndex >= materialCount)
                throw new InvalidDataException($"Primitive '{prim.Name}' references invalid material {prim.MaterialIndex}.");

            var vertCount = prim.Vertices.Count;
            var posBytes = new byte[vertCount * 12];
            var normBytes = new byte[vertCount * 12];
            var uvBytes = new byte[vertCount * 8];
            byte[]? jointBytes = skinned ? new byte[vertCount * 8] : null;
            byte[]? weightBytes = skinned ? new byte[vertCount * 16] : null;

            var min = new Vector3(float.PositiveInfinity);
            var max = new Vector3(float.NegativeInfinity);

            for (var i = 0; i < vertCount; i++)
            {
                var v = prim.Vertices[i];
                RequireFinite(v.Position, $"{prim.Name}.pos[{i}]");
                RequireFinite(v.Normal, $"{prim.Name}.norm[{i}]");
                RequireFinite(v.Uv0, $"{prim.Name}.uv[{i}]");

                min = Vector3.Min(min, v.Position);
                max = Vector3.Max(max, v.Position);

                WriteVec3(posBytes.AsSpan(i * 12, 12), v.Position);
                WriteVec3(normBytes.AsSpan(i * 12, 12), v.Normal);
                WriteVec2(uvBytes.AsSpan(i * 8, 8), v.Uv0);

                if (skinned && jointBytes is not null && weightBytes is not null)
                {
                    if (v.J0 >= jointCount || v.J1 >= jointCount || v.J2 >= jointCount || v.J3 >= jointCount)
                        throw new InvalidDataException($"Vertex {i} in '{prim.Name}' references out-of-range joint.");
                    if (!float.IsFinite(v.W0) || !float.IsFinite(v.W1) || !float.IsFinite(v.W2) || !float.IsFinite(v.W3))
                        throw new InvalidDataException($"Vertex {i} in '{prim.Name}' has non-finite skin weight.");

                    var jSpan = jointBytes.AsSpan(i * 8, 8);
                    BinaryPrimitives.WriteUInt16LittleEndian(jSpan[0..2], v.J0);
                    BinaryPrimitives.WriteUInt16LittleEndian(jSpan[2..4], v.J1);
                    BinaryPrimitives.WriteUInt16LittleEndian(jSpan[4..6], v.J2);
                    BinaryPrimitives.WriteUInt16LittleEndian(jSpan[6..8], v.J3);

                    var wSpan = weightBytes.AsSpan(i * 16, 16);
                    BinaryPrimitives.WriteSingleLittleEndian(wSpan[0..4], v.W0);
                    BinaryPrimitives.WriteSingleLittleEndian(wSpan[4..8], v.W1);
                    BinaryPrimitives.WriteSingleLittleEndian(wSpan[8..12], v.W2);
                    BinaryPrimitives.WriteSingleLittleEndian(wSpan[12..16], v.W3);
                }
            }

            var posBv = AppendBufferView(bin, bufferViews, posBytes, target: 34962);
            var normBv = AppendBufferView(bin, bufferViews, normBytes, target: 34962);
            var uvBv = AppendBufferView(bin, bufferViews, uvBytes, target: 34962);

            var posAcc = accessors.Count;
            accessors.Add(new JsonObject
            {
                ["bufferView"] = posBv,
                ["componentType"] = 5126,
                ["count"] = vertCount,
                ["type"] = "VEC3",
                ["min"] = new JsonArray((double)min.X, (double)min.Y, (double)min.Z),
                ["max"] = new JsonArray((double)max.X, (double)max.Y, (double)max.Z)
            });

            var normAcc = accessors.Count;
            accessors.Add(new JsonObject
            {
                ["bufferView"] = normBv,
                ["componentType"] = 5126,
                ["count"] = vertCount,
                ["type"] = "VEC3"
            });

            var uvAcc = accessors.Count;
            accessors.Add(new JsonObject
            {
                ["bufferView"] = uvBv,
                ["componentType"] = 5126,
                ["count"] = vertCount,
                ["type"] = "VEC2"
            });

            var attrs = new JsonObject
            {
                ["POSITION"] = posAcc,
                ["NORMAL"] = normAcc,
                ["TEXCOORD_0"] = uvAcc
            };

            if (skinned && jointBytes is not null && weightBytes is not null)
            {
                var jointBv = AppendBufferView(bin, bufferViews, jointBytes, target: 34962);
                var weightBv = AppendBufferView(bin, bufferViews, weightBytes, target: 34962);

                var jointAcc = accessors.Count;
                accessors.Add(new JsonObject
                {
                    ["bufferView"] = jointBv,
                    ["componentType"] = 5123, // UNSIGNED_SHORT
                    ["count"] = vertCount,
                    ["type"] = "VEC4"
                });

                var weightAcc = accessors.Count;
                accessors.Add(new JsonObject
                {
                    ["bufferView"] = weightBv,
                    ["componentType"] = 5126, // FLOAT
                    ["count"] = vertCount,
                    ["type"] = "VEC4"
                });

                attrs["JOINTS_0"] = jointAcc;
                attrs["WEIGHTS_0"] = weightAcc;
            }

            // Indices
            var useShort = vertCount <= ushort.MaxValue;
            byte[] idxBytes;
            if (useShort)
            {
                idxBytes = new byte[prim.Indices.Count * 2];
                for (var i = 0; i < prim.Indices.Count; i++)
                {
                    var idx = prim.Indices[i];
                    if (idx >= (uint)vertCount)
                        throw new InvalidDataException($"Index {idx} out of range in '{prim.Name}'.");
                    BinaryPrimitives.WriteUInt16LittleEndian(idxBytes.AsSpan(i * 2, 2), (ushort)idx);
                }
            }
            else
            {
                idxBytes = new byte[prim.Indices.Count * 4];
                for (var i = 0; i < prim.Indices.Count; i++)
                {
                    var idx = prim.Indices[i];
                    if (idx >= (uint)vertCount)
                        throw new InvalidDataException($"Index {idx} out of range in '{prim.Name}'.");
                    BinaryPrimitives.WriteUInt32LittleEndian(idxBytes.AsSpan(i * 4, 4), idx);
                }
            }

            var idxBv = AppendBufferView(bin, bufferViews, idxBytes, target: 34963);
            var idxAcc = accessors.Count;
            accessors.Add(new JsonObject
            {
                ["bufferView"] = idxBv,
                ["componentType"] = useShort ? 5123 : 5125,
                ["count"] = prim.Indices.Count,
                ["type"] = "SCALAR"
            });

            primsArray.Add(new JsonObject
            {
                ["attributes"] = attrs,
                ["indices"] = idxAcc,
                ["material"] = prim.MaterialIndex
            });
        }

        var meshIdx = meshes.Count;
        meshes.Add(new JsonObject
        {
            ["name"] = meshName,
            ["primitives"] = primsArray
        });
        return meshIdx;
    }

    private static JsonObject CreateTransformNode(string name, Vector3 pos, Quaternion rot, Vector3 scale)
    {
        var q = ValidateTransform(pos, rot, scale);
        var obj = new JsonObject { ["name"] = name };

        if (pos != Vector3.Zero)
            obj["translation"] = new JsonArray((double)pos.X, (double)pos.Y, (double)pos.Z);
        if (MathF.Abs(q.X) > 1e-6f || MathF.Abs(q.Y) > 1e-6f || MathF.Abs(q.Z) > 1e-6f || MathF.Abs(q.W - 1f) > 1e-6f)
            obj["rotation"] = new JsonArray((double)q.X, (double)q.Y, (double)q.Z, (double)q.W);
        if (MathF.Abs(scale.X - 1f) > 1e-5f || MathF.Abs(scale.Y - 1f) > 1e-5f || MathF.Abs(scale.Z - 1f) > 1e-5f)
            obj["scale"] = new JsonArray((double)scale.X, (double)scale.Y, (double)scale.Z);

        return obj;
    }

    private static void AddChild(Dictionary<int, List<int>> map, int parent, int child)
    {
        if (!map.TryGetValue(parent, out var list))
        {
            list = new List<int>();
            map[parent] = list;
        }
        list.Add(child);
    }

    private static int AppendBufferView(MemoryStream bin, JsonArray bufferViews, byte[] data, int? target)
    {
        PadStream(bin, 0x00);
        var offset = (int)bin.Position;
        if (bin.Position + data.Length > MaxGlbBytes)
            throw new InvalidDataException("GLB binary buffer exceeded 512 MiB limit.");

        bin.Write(data, 0, data.Length);
        var bv = new JsonObject
        {
            ["buffer"] = 0,
            ["byteOffset"] = offset,
            ["byteLength"] = data.Length
        };
        if (target.HasValue)
            bv["target"] = target.Value;

        var idx = bufferViews.Count;
        bufferViews.Add(bv);
        return idx;
    }

    private static void PadStream(MemoryStream stream, byte padByte)
    {
        var rem = (int)(stream.Position % 4);
        if (rem == 0)
            return;
        for (var i = rem; i < 4; i++)
            stream.WriteByte(padByte);
    }

    private static int Align4(int length) => (length + 3) & ~3;

    private static void WriteVec2(Span<byte> dst, Vector2 v)
    {
        BinaryPrimitives.WriteSingleLittleEndian(dst[0..4], v.X);
        BinaryPrimitives.WriteSingleLittleEndian(dst[4..8], v.Y);
    }

    private static void WriteVec3(Span<byte> dst, Vector3 v)
    {
        BinaryPrimitives.WriteSingleLittleEndian(dst[0..4], v.X);
        BinaryPrimitives.WriteSingleLittleEndian(dst[4..8], v.Y);
        BinaryPrimitives.WriteSingleLittleEndian(dst[8..12], v.Z);
    }

    private static void WriteMatrix4x4Gltf(Span<byte> dst, Matrix4x4 m)
    {
        // System.Numerics row-major (row-vector) layout is identical to glTF column-major (column-vector) layout.
        BinaryPrimitives.WriteSingleLittleEndian(dst[0..4], m.M11);
        BinaryPrimitives.WriteSingleLittleEndian(dst[4..8], m.M12);
        BinaryPrimitives.WriteSingleLittleEndian(dst[8..12], m.M13);
        BinaryPrimitives.WriteSingleLittleEndian(dst[12..16], m.M14);
        BinaryPrimitives.WriteSingleLittleEndian(dst[16..20], m.M21);
        BinaryPrimitives.WriteSingleLittleEndian(dst[20..24], m.M22);
        BinaryPrimitives.WriteSingleLittleEndian(dst[24..28], m.M23);
        BinaryPrimitives.WriteSingleLittleEndian(dst[28..32], m.M24);
        BinaryPrimitives.WriteSingleLittleEndian(dst[32..36], m.M31);
        BinaryPrimitives.WriteSingleLittleEndian(dst[36..40], m.M32);
        BinaryPrimitives.WriteSingleLittleEndian(dst[40..44], m.M33);
        BinaryPrimitives.WriteSingleLittleEndian(dst[44..48], m.M34);
        BinaryPrimitives.WriteSingleLittleEndian(dst[48..52], m.M41);
        BinaryPrimitives.WriteSingleLittleEndian(dst[52..56], m.M42);
        BinaryPrimitives.WriteSingleLittleEndian(dst[56..60], m.M43);
        BinaryPrimitives.WriteSingleLittleEndian(dst[60..64], m.M44);
    }

    private static void RequireFinite(Vector2 v, string ctx)
    {
        if (!float.IsFinite(v.X) || !float.IsFinite(v.Y))
            throw new InvalidDataException($"Non-finite Vector2 in {ctx}.");
    }

    private static void RequireFinite(Vector3 v, string ctx)
    {
        if (!float.IsFinite(v.X) || !float.IsFinite(v.Y) || !float.IsFinite(v.Z))
            throw new InvalidDataException($"Non-finite Vector3 in {ctx}.");
    }

    private static void RequireFinite(Quaternion q, string ctx)
    {
        if (!float.IsFinite(q.X) || !float.IsFinite(q.Y) || !float.IsFinite(q.Z) || !float.IsFinite(q.W))
            throw new InvalidDataException($"Non-finite Quaternion in {ctx}.");
    }

    private static void RequireFinite(Matrix4x4 m, string ctx)
    {
        if (!float.IsFinite(m.M11) || !float.IsFinite(m.M12) || !float.IsFinite(m.M13) || !float.IsFinite(m.M14) ||
            !float.IsFinite(m.M21) || !float.IsFinite(m.M22) || !float.IsFinite(m.M23) || !float.IsFinite(m.M24) ||
            !float.IsFinite(m.M31) || !float.IsFinite(m.M32) || !float.IsFinite(m.M33) || !float.IsFinite(m.M34) ||
            !float.IsFinite(m.M41) || !float.IsFinite(m.M42) || !float.IsFinite(m.M43) || !float.IsFinite(m.M44))
        {
            throw new InvalidDataException($"Non-finite Matrix4x4 in {ctx}.");
        }
    }
}
