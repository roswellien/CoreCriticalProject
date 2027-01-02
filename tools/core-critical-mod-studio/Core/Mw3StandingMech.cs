using System.IO;
using System.Numerics;
using System.Text.Json.Nodes;
using System.Windows.Media.Media3D;
using MeshGeometry3D = HelixToolkit.SharpDX.MeshGeometry3D;
using Quaternion = System.Windows.Media.Media3D.Quaternion;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Puts a decoded MW3 mech in its standing pose, for showing beside a fitted model. It follows
/// controller_standing in donor_fit.py, which measures the fit against the same pose.
/// Points come out in the viewport's frame: Y up, facing +X.
/// </summary>
internal static class Mw3StandingMech
{
    private const int MaximumNodes = 4096;

    public static MeshGeometry3D Build(JsonObject controller, JsonObject standMotion)
    {
        var nodes = ReadArray(controller["nodes"], "nodes");
        var models = ReadArray(controller["models"], "models");
        if (nodes.Count > MaximumNodes) throw Damaged("too many nodes");
        var locals = nodes.Select(node => ReadLocalTransform(node!)).ToArray();
        ApplyStandingFrames(nodes, standMotion, locals);

        var geometry = new MeshGeometry3D { Positions = new(), Normals = new(), Indices = new() };
        var worlds = new Matrix3D?[nodes.Count];
        for (int index = 0; index < nodes.Count; index++)
        {
            if (nodes[index]!["model_index"] is not JsonValue modelValue) continue;
            int model = modelValue.GetValue<int>();
            if (model < 0 || model >= models.Count) throw Damaged("an unknown model number");
            AddModel(geometry, models[model]!, WorldOf(index, nodes, locals, worlds, depth: 0));
        }
        if (geometry.Positions.Count == 0) throw Damaged("no geometry");
        return geometry;
    }

    public static float HeightOf(MeshGeometry3D geometry)
    {
        float lowest = geometry.Positions!.Min(position => position.Y);
        float highest = geometry.Positions!.Max(position => position.Y);
        return highest - lowest;
    }

    private static Matrix3D WorldOf(
        int index, JsonArray nodes, Matrix3D[] locals, Matrix3D?[] worlds, int depth)
    {
        if (worlds[index] is { } known) return known;
        if (depth > nodes.Count) throw Damaged("nodes that contain each other");
        var parents = ReadArray(nodes[index]!["parent_indices"], "parent_indices");
        if (parents.Count > 1) throw Damaged("a node with two parents");
        var world = locals[index];
        if (parents.Count == 1)
        {
            int parent = parents[0]!.GetValue<int>();
            if (parent < 0 || parent >= nodes.Count) throw Damaged("an unknown parent node");
            // WPF multiplies row vectors, so the node's own transform comes first.
            world *= WorldOf(parent, nodes, locals, worlds, depth + 1);
        }
        worlds[index] = world;
        return world;
    }

    private static Matrix3D ReadLocalTransform(JsonNode node)
    {
        var transform = node["data"]?["Object3d"]?["transform"];
        // "Initial" is the game's word for a node that was never moved.
        if (transform is not JsonObject kinds) return Matrix3D.Identity;
        if (kinds["Matrix"] is JsonObject matrix) return ReadMatrix(matrix);
        if (kinds["RotateTranslateScale"] is not JsonObject parts)
            throw Damaged("an unknown transform");
        if (parts["original"] is JsonObject original) return ReadMatrix(original);

        var scale = ReadVector(parts["scale"]);
        var turn = ReadVector(parts["rotate"]);
        var result = Matrix3D.Identity;
        result.Scale(scale);
        result.Rotate(new Quaternion(new Vector3D(1, 0, 0), Degrees(turn.X)));
        result.Rotate(new Quaternion(new Vector3D(0, 1, 0), Degrees(turn.Y)));
        result.Rotate(new Quaternion(new Vector3D(0, 0, 1), Degrees(turn.Z)));
        result.Translate(ReadVector(parts["translate"]));
        return result;
    }

    private static Matrix3D ReadMatrix(JsonObject values)
    {
        double At(string name) => ReadNumber(values[name]);
        return new Matrix3D(
            At("r00"), At("r01"), At("r02"), 0,
            At("r10"), At("r11"), At("r12"), 0,
            At("r20"), At("r21"), At("r22"), 0,
            At("r30"), At("r31"), At("r32"), 1);
    }

    private static void ApplyStandingFrames(JsonArray nodes, JsonObject motion, Matrix3D[] locals)
    {
        var indexByName = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
        for (int index = 0; index < nodes.Count; index++)
        {
            if (!indexByName.TryAdd(nodes[index]!["name"]!.GetValue<string>(), index))
                throw Damaged("two nodes with one name");
        }
        foreach (var part in ReadArray(motion["parts"], "parts"))
        {
            if (!indexByName.TryGetValue(part!["name"]!.GetValue<string>(), out int node)) continue;
            var frame = ReadArray(part["frames"], "frames").FirstOrDefault()
                ?? throw Damaged("a standing pose without a frame");
            // The game stores a rotation with its scalar first, whatever the decoded labels say.
            var stored = frame["rotation"]!;
            var rotation = new Quaternion(ReadNumber(stored["y"]), ReadNumber(stored["z"]),
                ReadNumber(stored["w"]), ReadNumber(stored["x"]));
            rotation.Normalize();
            var local = Matrix3D.Identity;
            local.Rotate(rotation);
            local.Translate(ReadVector(frame["translation"]));
            locals[node] = local;
        }
    }

    private static void AddModel(MeshGeometry3D geometry, JsonNode model, Matrix3D world)
    {
        var corners = ReadArray(model["vertices"], "vertices")
            .Select(vertex => ToViewport(world.Transform((Point3D)ReadVector(vertex)))).ToArray();
        foreach (var polygon in ReadArray(model["polygons"], "polygons"))
        {
            var indices = ReadArray(polygon!["vertex_indices"], "vertex_indices")
                .Select(value => value!.GetValue<int>()).ToArray();
            if (indices.Any(index => index < 0 || index >= corners.Length))
                throw Damaged("an unknown corner");
            for (int corner = 2; corner < indices.Length; corner++)
                AddTriangle(geometry, corners[indices[0]], corners[indices[corner - 1]],
                    corners[indices[corner]]);
        }
    }

    // Many MW3 polygons have no stored normals, and the old models are faceted anyway.
    private static void AddTriangle(
        MeshGeometry3D geometry, Vector3 first, Vector3 second, Vector3 third)
    {
        var normal = Vector3.Cross(second - first, third - first);
        if (normal.LengthSquared() == 0) return;
        normal = Vector3.Normalize(normal);
        foreach (var corner in new[] { first, second, third })
        {
            geometry.Indices!.Add(geometry.Positions!.Count);
            geometry.Positions.Add(corner);
            geometry.Normals!.Add(normal);
        }
    }

    // MW3 is Y up and faces -Z. The viewport is Y up, and fitted mechs face +X in it.
    private static Vector3 ToViewport(Point3D native) =>
        new((float)-native.Z, (float)native.Y, (float)native.X);

    private static double Degrees(double radians) => radians * 180 / Math.PI;

    private static JsonArray ReadArray(JsonNode? node, string name) =>
        node as JsonArray ?? throw Damaged($"no {name} list");

    private static Vector3D ReadVector(JsonNode? node) => node is null
        ? throw Damaged("a missing position")
        : new Vector3D(ReadNumber(node["x"]), ReadNumber(node["y"]), ReadNumber(node["z"]));

    private static double ReadNumber(JsonNode? node) =>
        node is JsonValue value && value.TryGetValue<double>(out double number)
            && double.IsFinite(number)
            ? number
            : throw Damaged("a missing number");

    private static InvalidDataException Damaged(string problem) =>
        new($"The decoded MW3 mech has {problem}. Press Fit to read it from the game again.");
}
