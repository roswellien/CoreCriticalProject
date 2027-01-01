"""Reduce rigid surfaces without crossing an authored material, UV or normal seam.

Blender is an optional machine setting, never a path supplied by a project. The
modifier is only a proposal: the independent boundary check decides admission.
"""

from __future__ import annotations

import hashlib
import json
import math
import subprocess
import tempfile
from collections import defaultdict
from pathlib import Path

from mech_model_converter.data import require


def _key(vertex):
    return tuple(vertex["position"] + vertex["uv"] + vertex["normal"])


def partitions(scene):
    """Weld identical corners only; connected components cannot bridge a seam."""
    result = []
    for object_index, obj in enumerate(scene["objects"]):
        vertices, lookup, faces = [], {}, []
        for offset in range(0, len(obj["vertices"]), 3):
            face = []
            for vertex in obj["vertices"][offset : offset + 3]:
                key = _key(vertex)
                if key not in lookup:
                    lookup[key] = len(vertices)
                    vertices.append(vertex)
                face.append(lookup[key])
            require(len(set(face)) == 3, obj["name"], "Degenerate source triangle.")
            faces.append(face)
        edges = defaultdict(list)
        for face_index, face in enumerate(faces):
            for i in range(3):
                edges[tuple(sorted((face[i], face[(i + 1) % 3])))].append(face_index)
        adjacent = defaultdict(set)
        junction_faces = {face for owners in edges.values() if len(owners) > 2 for face in owners}
        for owners in edges.values():
            # Coincident sheets have no unambiguous weld across a shared edge.
            # Keep every incident face as its own protected island instead.
            if len(owners) == 2 and not junction_faces.intersection(owners):
                adjacent[owners[0]].add(owners[1])
                adjacent[owners[1]].add(owners[0])
        remaining = set(range(len(faces)))
        while remaining:
            stack = [min(remaining)]
            component = []
            while stack:
                index = stack.pop()
                if index not in remaining:
                    continue
                remaining.remove(index)
                component.append(index)
                stack.extend(adjacent[index])
            component.sort()
            used = sorted({index for face in component for index in faces[face]})
            remap = {old: new for new, old in enumerate(used)}
            local_faces = [[remap[index] for index in faces[face]] for face in component]
            local_edges = defaultdict(int)
            for face in local_faces:
                for i in range(3):
                    local_edges[tuple(sorted((face[i], face[(i + 1) % 3]))) ] += 1
            boundary = [list(edge) for edge, count in sorted(local_edges.items()) if count == 1]
            result.append({
                "id": f"partition_{object_index}_{component[0]}",
                "name": obj["name"], "material": obj["material"],
                "owner": vertices[used[0]]["weights"][0][0],
                "vertices": [vertices[index] for index in used], "faces": local_faces,
                "boundary": boundary,
                "protected_junction_faces": len(junction_faces.intersection(component)),
            })
    require(sum(len(part["faces"]) for part in result) == sum(len(obj["vertices"])//3 for obj in scene["objects"]),
            "partitions", "Partitioning must retain every source face.")
    return result


def _distance(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


def validate_partition(before, after, height):
    """Require exact boundary topology and one-to-one protected vertex matches."""
    context = before["id"]
    for key in ("id", "name", "material", "owner"):
        require(after.get(key) == before[key], context, f"Changed {key} identity.")
    protected = sorted({index for edge in before["boundary"] for index in edge})
    output_boundary = sorted({index for edge in after["boundary"] for index in edge})
    require(len(protected) == len(output_boundary), context, "Protected boundary vertex loss or new boundary.")
    # Quantized spatial buckets avoid a quadratic search on large UV boundaries.
    tolerance = 1e-6 * height
    require(tolerance > 0, context, "Invalid output height.")
    buckets = defaultdict(list)
    for index in output_boundary:
        position = after["vertices"][index]["position"]
        buckets[tuple(math.floor(v / tolerance) for v in position)].append(index)
    matches, claimed = {}, set()
    for index in protected:
        vertex = before["vertices"][index]
        cell = tuple(math.floor(v / tolerance) for v in vertex["position"])
        candidates = []
        for x in (-1, 0, 1):
            for y in (-1, 0, 1):
                for z in (-1, 0, 1):
                    for candidate in buckets.get((cell[0] + x, cell[1] + y, cell[2] + z), []):
                        other = after["vertices"][candidate]
                        if (_distance(vertex["position"], other["position"]) <= tolerance
                                and max(abs(a-b) for a,b in zip(vertex["uv"], other["uv"])) <= 1e-6):
                            first_length = math.sqrt(sum(a*a for a in vertex["normal"]))
                            second_length = math.sqrt(sum(a*a for a in other["normal"]))
                            require(first_length > 1e-10 and second_length > 1e-10,context,"Degenerate boundary normal.")
                            dot = sum(a*b for a,b in zip(vertex["normal"], other["normal"])) / (first_length*second_length)
                            if math.acos(max(-1.0, min(1.0, dot))) <= 1e-4:
                                candidates.append(candidate)
        require(len(candidates) == 1 and candidates[0] not in claimed, context,
                f"Protected vertex {index}: position, UV or hard normal changed or ambiguous.")
        matches[index] = candidates[0]
        claimed.add(candidates[0])
    expected = {tuple(sorted(matches[index] for index in edge)) for edge in before["boundary"]}
    actual = {tuple(sorted(edge)) for edge in after["boundary"]}
    require(expected == actual, context, "Protected boundary edge loss or new connection.")
    require(len(after["faces"]) > 0, context, "Reduction removed the entire partition.")
    for face in after["faces"]:
        require(len(face) == 3 and len(set(face)) == 3, context, "Non-triangle or degenerate output.")
        require(all(type(i) is int and 0 <= i < len(after["vertices"]) for i in face), context,
                "Output index out of bounds.")
        for index in face:
            require(after["vertices"][index]["weights"] == [[before["owner"], 1.0]], context,
                    "Reduction changed rigid ownership.")


def _scene(parts):
    grouped = {}
    for part in parts:
        key = part["name"], part["material"]
        obj = grouped.setdefault(key, {"name": key[0], "material": key[1], "vertices": []})
        for face in part["faces"]:
            obj["vertices"].extend(part["vertices"][index] for index in face)
    return {"version": 1, "objects": list(grouped.values())}


def minimum_triangles(part):
    """Reserve the faces that cannot disappear while the boundary stays intact."""
    protected = {index for edge in part["boundary"] for index in edge}
    interior_count = len(part["vertices"]) - len(protected)
    # A manifold interior vertex collapse removes two triangles. Counting only
    # removable interior vertices keeps tiny, boundary-only details intact.
    topology_floor = len(part["faces"]) - 2 * interior_count
    closed_floor = min(4, len(part["faces"])) if not protected else 1
    return max(closed_floor, topology_floor)


def reduce_scene(scene, target, height, *, blender=None, temporary_root=None):
    """Apply Collapse per boundary partition, then refuse an unreachable target."""
    count = sum(len(obj["vertices"]) // 3 for obj in scene["objects"])
    require(type(target) is int and target > 0, "lod target", "Expected a positive triangle target.")
    if count <= target:
        return scene, {"source_triangles": count, "target_triangles": target, "triangles": count,
                       "partitions": 0, "blender": None}
    require(blender is not None, "blender", "Set Blender to generate the distance LOD, or select an authored LOD 1.")
    from mw3_donor import local_path
    blender = local_path(Path(blender))
    require(blender.is_file(), "blender", "Configured Blender executable is missing.")
    parts = partitions(scene)
    minimums = [minimum_triangles(part) for part in parts]
    minimum_total = sum(minimums)
    require(target >= minimum_total, "lod target",
            f"{count} source triangles need at least {minimum_total} triangles in {len(parts)} protected partitions, above target {target}; choose a higher target or authored LOD 1.")
    weights = [len(part["faces"]) - minimum for part, minimum in zip(parts, minimums)]
    # Collapse removes interior triangles in pairs, and its ratio is a float.
    # Leave rounding room per reducible partition instead of spending the entire
    # global cap before Blender has proposed its discrete face counts.
    available = max(0, target - minimum_total - 2 * sum(weight > 0 for weight in weights))
    allocation_target = minimum_total + available
    denominator = sum(weights)
    allocations = [minimum + math.floor(available * weight / denominator)
                   for minimum, weight in zip(minimums, weights)]
    for index in sorted(range(len(parts)), key=lambda i: (-(available * weights[i] / denominator % 1), i))[:allocation_target-sum(allocations)]:
        allocations[index] += 1
    for part, allocation in zip(parts, allocations):
        part["target"] = min(len(part["faces"]), allocation)
    script = Path(__file__).with_name("donor_lod_blender.py")
    with tempfile.TemporaryDirectory(prefix="donor-lod-",dir=temporary_root) as temporary:
        input_path, output_path = Path(temporary)/"input.json", Path(temporary)/"output.json"
        input_path.write_text(json.dumps({"version": 1, "partitions": parts}, allow_nan=False), encoding="utf-8")
        command = [str(blender), "--factory-startup", "--disable-autoexec", "--offline-mode", "--background",
                   "--threads", "4", "--python-exit-code", "3", "--python", str(script), "--", str(input_path), str(output_path)]
        result = subprocess.run(command, capture_output=True, timeout=600,
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        require(result.returncode == 0 and output_path.is_file(), "blender",
                "Distance reduction failed: " + result.stderr.decode(errors="replace")[-1000:])
        from mech_model_converter.data import read_json
        output = read_json(output_path, 512 * 1024 * 1024)
    require(output.get("version") == 1 and len(output.get("partitions", [])) == len(parts), "LOD", "Incomplete partition output.")
    for before, after in zip(parts, output["partitions"]):
        validate_partition(before, after, height)
    reduced = _scene(output["partitions"])
    actual = sum(len(obj["vertices"]) // 3 for obj in reduced["objects"])
    require(actual <= target, "lod target", f"Protected boundaries retain {actual} of {count} triangles, above target {target}; choose a higher target or authored LOD 1.")
    return reduced, {"source_triangles": count, "target_triangles": target, "triangles": actual,
                     "partitions": len(parts), "blender": output["blender"],
                     "protected_junction_faces": sum(part["protected_junction_faces"] for part in parts),
                     "script_sha256": hashlib.sha256(script.read_bytes()).hexdigest()}
