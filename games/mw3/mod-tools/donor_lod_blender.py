"""Blender-only Collapse worker. Never imports a scene or executes embedded code."""

import json
import sys
from collections import Counter
from pathlib import Path

import bpy


def reduce_partition(part):
    if len(part["faces"]) <= part["target"]:
        return part
    mesh = bpy.data.meshes.new(part["id"])
    mesh.from_pydata([v["position"] for v in part["vertices"]], [], part["faces"])
    mesh.update()
    uv = mesh.uv_layers.new(name="UVMap")
    for loop in mesh.loops:
        uv.data[loop.index].uv = part["vertices"][loop.vertex_index]["uv"]
    # Flat shading ignores supplied smooth corner normals on curved surfaces.
    # Hard-normal boundaries have already been split into separate partitions.
    for polygon in mesh.polygons:
        polygon.use_smooth = True
    mesh.normals_split_custom_set_from_vertices([v["normal"] for v in part["vertices"]])
    # Blender's display normals are quantized. A float attribute lets Collapse
    # carry the supplied normals without losing the required boundary precision.
    source_normals = mesh.attributes.new(name="DonorSourceNormal", type="FLOAT_VECTOR", domain="POINT")
    for attribute, vertex in zip(source_normals.data, part["vertices"]):
        attribute.vector = vertex["normal"]
    obj = bpy.data.objects.new(part["id"], mesh)
    bpy.context.collection.objects.link(obj)
    bpy.context.view_layer.objects.active = obj
    obj.select_set(True)
    group = obj.vertex_groups.new(name="ProtectedBoundary")
    protected = sorted({index for edge in part["boundary"] for index in edge})
    if protected:
        group.add(protected, 1.0, "REPLACE")
    modifier = obj.modifiers.new(name="RigidDistance", type="DECIMATE")
    modifier.decimate_type = "COLLAPSE"
    modifier.ratio = part["target"] / len(part["faces"])
    modifier.vertex_group = group.name
    modifier.invert_vertex_group = True
    modifier.vertex_group_factor = 1.0
    modifier.use_collapse_triangulate = True
    bpy.ops.object.modifier_apply(modifier=modifier.name)
    mesh = obj.data
    mesh.calc_loop_triangles()
    vertices, faces, lookup = [], [], {}
    # Keep UV/hard-normal corner identity after modifier application. A new
    # discontinuity becomes a boundary and fails the host's independent check.
    normals = mesh.attributes.get("DonorSourceNormal")
    if normals is None or normals.domain != "POINT" or len(normals.data) != len(mesh.vertices):
        raise ValueError("Decimate discarded the supplied normal attribute.")
    uv = mesh.uv_layers.active
    for triangle in mesh.loop_triangles:
        face = []
        for loop_index in triangle.loops:
            loop = mesh.loops[loop_index]
            position = list(mesh.vertices[loop.vertex_index].co)
            normal_value = normals.data[loop.vertex_index].vector
            if normal_value.length_squared <= 1e-20:
                raise ValueError("Decimate produced a degenerate supplied normal.")
            normal = list(normal_value.normalized())
            texcoord = list(uv.data[loop_index].uv)
            key = tuple(position + normal + texcoord)
            if key not in lookup:
                lookup[key] = len(vertices)
                vertices.append({"position": position, "normal": normal, "uv": texcoord,
                                 "weights": [[part["owner"], 1.0]]})
            face.append(lookup[key])
        faces.append(face)
    edges = Counter(tuple(sorted((face[i], face[(i+1)%3]))) for face in faces for i in range(3))
    if any(count > 2 for count in edges.values()):
        raise ValueError("Decimate produced a non-manifold edge.")
    result = dict(part, vertices=vertices, faces=faces,
                  boundary=[list(edge) for edge,count in sorted(edges.items()) if count == 1])
    bpy.data.objects.remove(obj, do_unlink=True)
    return result


def propose(part):
    """One unusable piece must not stop the others; the host decides what to do about it."""
    try:
        return reduce_partition(part)
    except ValueError as error:
        for obj in list(bpy.data.objects):
            bpy.data.objects.remove(obj, do_unlink=True)
        return {"id": part["id"], "refused": str(error)}


def main():
    arguments = sys.argv[sys.argv.index("--") + 1:]
    source, target = map(Path, arguments)
    data = json.loads(source.read_text(encoding="utf-8"))
    if data["version"] != 1 or bpy.app.version != (5, 2, 2):
        raise ValueError("Unsupported request or Blender version.")
    result = {"version": 1, "blender": bpy.app.version_string,
              "partitions": [propose(part) for part in data["partitions"]]}
    target.write_text(json.dumps(result, allow_nan=False, separators=(",", ":")), encoding="utf-8")


if __name__ == "__main__":
    main()
