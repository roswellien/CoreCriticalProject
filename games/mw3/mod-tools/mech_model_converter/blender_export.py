"""Blender-only scene extraction; no MW3 format, fitting or binding rules here.

Run by convert_mech_model.py with auto-execution disabled. Never saves the scene.
The intermediate contains world-space rest corners and the original influences,
so the standalone core can refuse blended weights rather than selecting one.
The selector is a LOD index, "cockpit" (the project's cockpit section, plus the
cockpit_eye marker) or "cockpit-base" (an authored cockpit base selection).
"""

import json
import sys
from pathlib import Path

import bpy
from mathutils import Matrix


def main():
    project_path, lod, destination = sys.argv[sys.argv.index("--") + 1 :]
    project = json.loads(Path(project_path).read_text(encoding="utf-8"))
    if lod == "cockpit":
        config = project["cockpit"]
    elif lod == "cockpit-base":
        config = project["cockpit"]["base"]
    else:
        config = project["lods"][int(lod)]
    label = f"LOD {lod}" if lod.isdigit() else lod
    for obj in bpy.data.objects:
        if obj.type == "ARMATURE":
            obj.animation_data_clear()
            obj.data.pose_position = "REST"
            for bone in obj.pose.bones:
                bone.matrix_basis = Matrix.Identity(4)
    if "armature_world" in config:
        values = config["armature_world"]
        bpy.data.objects[config["armature"]].matrix_world = Matrix(
            [values[i : i + 4] for i in range(0, 16, 4)]
        )
    bpy.context.view_layer.update()
    objects = bpy.context.scene.objects
    if "collection" in config:
        collection = bpy.data.collections.get(config["collection"])
        if collection is None:
            raise ValueError(f"{label}: missing collection {config['collection']}")
        objects = collection.all_objects
    requested = config.get("objects")
    if requested is not None:
        available = {obj.name for obj in objects if obj.type == "MESH"}
        if set(requested) - available:
            raise ValueError(f"{label}: missing objects {sorted(set(requested) - available)}")
    result = []
    for obj in sorted(objects, key=lambda obj: obj.name):
        if obj.type != "MESH" or (requested is not None and obj.name not in requested):
            continue
        # Only export explicit geometry. An evaluated Armature would bake a pose
        # into corners which the runtime then animates a second time.
        unsupported = [
            mod.name for mod in obj.modifiers if mod.show_viewport and mod.type != "ARMATURE"
        ]
        if unsupported:
            raise ValueError(
                f"{label}, object {obj.name}: apply geometry modifiers first: {unsupported}"
            )
        mesh = obj.data
        if mesh.shape_keys is not None:
            raise ValueError(f"{label}, object {obj.name}: bake shape keys first")
        if mesh.uv_layers.active is None:
            raise ValueError(f"{label}, object {obj.name}: missing UV layer")
        mesh.calc_loop_triangles()
        normal_matrix = obj.matrix_world.to_3x3().inverted().transposed()
        batches = {}
        for triangle in mesh.loop_triangles:
            if (
                triangle.material_index >= len(mesh.materials)
                or mesh.materials[triangle.material_index] is None
            ):
                raise ValueError(
                    f"{label}, object {obj.name}: missing material {triangle.material_index}"
                )
            material = mesh.materials[triangle.material_index].name
            corners = batches.setdefault(material, [])
            loops = list(triangle.loops)
            if obj.matrix_world.to_3x3().determinant() < 0:
                loops[1], loops[2] = loops[2], loops[1]
            for loop_index in loops:
                loop = mesh.loops[loop_index]
                vertex = mesh.vertices[loop.vertex_index]
                corners.append(
                    {
                        "position": list(obj.matrix_world @ vertex.co),
                        "normal": list((normal_matrix @ loop.normal).normalized()),
                        "uv": list(mesh.uv_layers.active.data[loop_index].uv),
                        "weights": [
                            [obj.vertex_groups[g.group].name, g.weight] for g in vertex.groups
                        ],
                    }
                )
        for material, corners in sorted(batches.items()):
            result.append({"name": obj.name, "material": material, "vertices": corners})
    scene = {"version": 1, "objects": result}
    if lod == "cockpit":
        # The eye marker is an empty named exactly cockpit_eye anywhere in the file
        # (Blender names are unique), read in the rest pose set above, so parenting it
        # under the torso bone resolves to the rest position.
        marker = bpy.data.objects.get("cockpit_eye")
        if marker is not None:
            if marker.type != "EMPTY":
                raise ValueError(
                    f"cockpit: cockpit-eye-ambiguous: cockpit_eye is a {marker.type}, not an empty"
                )
            scene["markers"] = {"cockpit_eye": list(marker.matrix_world.translation)}
    Path(destination).write_text(json.dumps(scene, allow_nan=False), encoding="utf-8")


if __name__ == "__main__":
    main()
