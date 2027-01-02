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
from bisect import bisect_left, bisect_right
from collections import defaultdict
from pathlib import Path

import numpy as np

from mech_model_converter.data import ConversionError, require


# How far, as a share of the mech's height, a simplified surface may leave the old one.
SURFACE_MARGIN = 0.01
# How much of its own thickness a piece may lose. Measured on three imported mechs: tubes that
# collapsed into an hourglass lost 26% to 46%, pieces that only became coarser 24% or less.
THICKNESS_MARGIN = 0.25
# A loss below this share of the mech's height cannot be seen on a far-away model.
INVISIBLE_LOSS = 0.005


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


def _directed_edges(faces):
    """Count each edge in its drawing direction, so a reversed face shows up."""
    edges = defaultdict(int)
    for face in faces:
        for i in range(3):
            edges[face[i], face[(i + 1) % 3]] += 1
    return edges


class LeftSourceArea(ConversionError):
    """A simplified piece is intact, but a vertex moved too far from the old surface."""


def _signed_volume(part):
    """Six times the enclosed volume; its sign says whether faces point outward."""
    total = 0.0
    for face in part["faces"]:
        (ax, ay, az), (bx, by, bz), (cx, cy, cz) = [part["vertices"][i]["position"] for i in face]
        total += ax * (by*cz - bz*cy) + ay * (bz*cx - bx*cz) + az * (bx*cy - by*cx)
    return total


def _check_surface(before, after, matches, height):
    """Check the faces themselves; the writer's own boundary list is not evidence."""
    context = before["id"]
    directed, source = _directed_edges(after["faces"]), _directed_edges(before["faces"])
    totals = defaultdict(int)
    for (first, second), count in directed.items():
        totals[tuple(sorted((first, second)))] += count
    require(max(totals.values()) <= 2, context, "More than two faces share an edge.")
    claimed = {tuple(sorted(edge)) for edge in after["boundary"]}
    require({edge for edge, count in totals.items() if count == 1} == claimed, context,
            "The surface has a hole or edge that its boundary list does not name.")
    for first, second in before["boundary"]:
        if not source.get((first, second)):
            first, second = second, first
        require(directed.get((matches[first], matches[second])), context, "A face was turned inside out.")
    if all(count == 1 for count in source.values()):
        require(all(count == 1 for count in directed.values()), context, "A face was turned inside out.")
    if not before["boundary"]:
        # A nearly flat piece has no clear inside, and rounding can flip its sign.
        size = max(_distance(vertex["position"], before["vertices"][0]["position"]) for vertex in before["vertices"])
        clear_volume = 1e-3 * size ** 3
        old_volume, new_volume = _signed_volume(before), _signed_volume(after)
        turned = old_volume * new_volume < 0 and min(abs(old_volume), abs(new_volume)) > clear_volume
        require(not turned, context, "The closed surface was turned inside out.")
    # Collapse may place a new vertex slightly outside the old surface, never far from it.
    margin = SURFACE_MARGIN * height
    for axis in range(3):
        values = [vertex["position"][axis] for vertex in before["vertices"]]
        if not all(min(values) - margin <= vertex["position"][axis] <= max(values) + margin
                   for vertex in after["vertices"]):
            raise LeftSourceArea(f"{context}: A vertex of {before['name']} is more than {SURFACE_MARGIN:.0%} of the "
                                 "mech's height outside its source part. Keep the simplified surface closer to the original.")


def validate_authored_scene(source, authored, height):
    """Pair a hand-made distance model's pieces with the source, then check each pair.

    Face numbers shift once an earlier piece loses faces, so pieces are paired by
    name, material, owner and protected border instead.
    """
    before_parts, unclaimed = partitions(source), defaultdict(list)
    after_parts = partitions(authored)
    require(len(before_parts) == len(after_parts), "LOD 1", "Authored LOD changes boundary partitions.")

    def identity(part):
        return part["name"], part["material"], part["owner"], len(part["boundary"])

    def box(part):
        corners = {index for edge in part["boundary"] for index in edge} or range(len(part["vertices"]))
        points = [part["vertices"][index]["position"] for index in corners]
        return [function(point[axis] for point in points) for function in (min, max) for axis in range(3)]

    for index, part in enumerate(after_parts):
        unclaimed[identity(part)].append((box(part), index))
    for choices in unclaimed.values():
        choices.sort()
    claimed, tolerance = set(), 1e-6 * height
    for before in before_parts:
        wanted, choices = box(before), unclaimed[identity(before)]
        # Only compare pieces that start in the right place, so that models with
        # thousands of pieces stay fast. A protected border may not move at all; a
        # closed piece may shrink, but it stays inside the old one and its margin.
        if before["boundary"]:
            lowest, highest = wanted[0] - tolerance, wanted[0] + tolerance
        else:
            lowest, highest = wanted[0] - SURFACE_MARGIN * height, wanted[3] + SURFACE_MARGIN * height
        first = bisect_left(choices, lowest, key=lambda choice: choice[0][0])
        last = bisect_right(choices, highest, key=lambda choice: choice[0][0])
        choices = choices[first:last]
        refusal = None
        for _, index in sorted(choices, key=lambda choice: _distance(choice[0], wanted)):
            if index in claimed:
                continue
            try:
                validate_partition(before, dict(after_parts[index], id=before["id"]), height)
            except ConversionError as error:
                refusal = refusal or error
                continue
            claimed.add(index)
            break
        else:
            raise refusal or ConversionError(
                f"{before['id']}: The authored LOD has no matching piece for {before['name']}.")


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
    _check_surface(before, after, matches, height)


def _corners(part):
    """Return the corner positions of every face, as an array of faces x 3 corners x 3 axes."""
    positions = np.array([vertex["position"] for vertex in part["vertices"]], dtype=float)
    return positions[np.array(part["faces"])]


def _allowed_loss(points, height):
    """How far the new surface may be from the old one; thin pieces are allowed less."""
    centred = points - points.mean(axis=0)
    # Measured along the piece's own axes: a diagonal tube fills a far bigger upright box.
    axes = np.linalg.svd(centred, full_matrices=False)[2]
    extents = sorted(np.ptp(centred @ axes.T, axis=0))
    # The middle extent is the width of a tube. The smallest would be zero for a flat plate.
    thickness_limit = THICKNESS_MARGIN * extents[1]
    return min(SURFACE_MARGIN * height, max(INVISIBLE_LOSS * height, thickness_limit))


def _distances_to_faces(points, corners):
    """Return the distance from each point to the nearest of the given faces."""
    from_point = points[:, None]
    edges = [(corners[:, i], corners[:, (i + 1) % 3]) for i in range(3)]
    nearest = np.full(len(points), np.inf)
    for start, end in edges:
        along = end - start
        offset = from_point - start
        length_squared = np.maximum((along * along).sum(axis=1), 1e-30)
        share = np.clip((offset * along).sum(axis=2) / length_squared, 0, 1)
        to_edge = np.linalg.norm(offset - share[..., None] * along, axis=2)
        nearest = np.minimum(nearest, to_edge.min(axis=1))
    # A point above the inside of a face is nearer to its plane than to any edge.
    normals = np.cross(corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0])
    lengths = np.linalg.norm(normals, axis=1)
    normals = normals / np.maximum(lengths, 1e-30)[:, None]
    above = np.broadcast_to(lengths > 1e-20, (len(points), len(corners))).copy()
    for start, end in edges:
        above &= (np.cross(end - start, from_point - start) * normals).sum(axis=2) >= 0
    to_plane = np.abs(((from_point - corners[:, 0]) * normals).sum(axis=2))
    return np.minimum(nearest, np.where(above, to_plane, np.inf).min(axis=1))


def covers_source(before, after, height):
    """Say whether the simplified piece still has a surface wherever the old piece had one.

    validate_partition only asks whether the new corners stay near the old piece. A tube that
    collapses onto one point in its middle passes that, although most of it is gone.
    """
    old_faces, new_faces = _corners(before), _corners(after)
    # Face centres count too. The corners of a big face can stay while its middle moves away.
    points = np.concatenate([np.unique(old_faces.reshape(-1, 3), axis=0), old_faces.mean(axis=1)])
    limit = _allowed_loss(old_faces.reshape(-1, 3), height)
    # Look at neighbouring points together and only at the new faces around them. Otherwise a
    # model that is one big piece would need billions of comparisons.
    cells = np.floor(points / (8 * limit))
    points = points[np.lexsort(cells.T)]
    lowest, highest = new_faces.min(axis=1) - limit, new_faces.max(axis=1) + limit
    for first in range(0, len(points), 64):
        group = points[first : first + 64]
        reaches = (lowest <= group.max(axis=0)) & (highest >= group.min(axis=0))
        nearby = new_faces[reaches.all(axis=1)]
        if not len(nearby) or _distances_to_faces(group, nearby).max() > limit:
            return False
    return True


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


def _face_count(scene):
    return sum(len(obj["vertices"]) // 3 for obj in scene["objects"])


def _run_blender(parts, blender, temporary_root):
    """Ask Blender for one simplified proposal per entry; nothing is admitted here."""
    script = Path(__file__).with_name("donor_lod_blender.py")
    with tempfile.TemporaryDirectory(prefix="donor-lod-",dir=temporary_root) as temporary:
        input_path, output_path = Path(temporary)/"input.json", Path(temporary)/"output.json"
        input_path.write_text(json.dumps({"version": 1, "partitions": parts}, allow_nan=False), encoding="utf-8")
        command = [str(blender), "--factory-startup", "--disable-autoexec", "--offline-mode", "--background",
                   "--threads", "2", "--python-exit-code", "3", "--python", str(script), "--", str(input_path), str(output_path)]
        result = subprocess.run(command, capture_output=True, timeout=600,
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        require(result.returncode == 0 and output_path.is_file(), "blender",
                "Distance reduction failed: " + result.stderr.decode(errors="replace")[-1000:])
        from mech_model_converter.data import read_json
        output = read_json(output_path, 512 * 1024 * 1024)
    require(output.get("version") == 1 and len(output.get("partitions", [])) == len(parts), "LOD", "Incomplete partition output.")
    return output


def _share_target(parts, minimums, target):
    """Split one triangle target over the pieces, in proportion to what each can lose."""
    weights = [len(part["faces"]) - minimum for part, minimum in zip(parts, minimums)]
    # Collapse removes interior triangles in pairs, and its ratio is a float.
    # Leave rounding room per reducible partition instead of spending the entire
    # global cap before Blender has proposed its discrete face counts.
    available = max(0, target - sum(minimums) - 2 * sum(weight > 0 for weight in weights))
    allocation_target = sum(minimums) + available
    denominator = sum(weights)
    allocations = [minimum + math.floor(available * weight / denominator)
                   for minimum, weight in zip(minimums, weights)]
    for index in sorted(range(len(parts)), key=lambda i: (-(available * weights[i] / denominator % 1), i))[:allocation_target-sum(allocations)]:
        allocations[index] += 1
    return [dict(part, target=min(len(part["faces"]), allocation))
            for part, allocation in zip(parts, allocations)]


def _ground(parts):
    """Return the lowest point of the source, where a fitted mech stands."""
    return min(vertex["position"][2] for part in parts for vertex in part["vertices"])


def _top(parts):
    """Return the highest point of the source."""
    return max(vertex["position"][2] for part in parts for vertex in part["vertices"])


def _reduce_to_target(parts, minimums, target, height, blender, temporary_root):
    """Simplify every piece by its share of the target."""
    output = _run_blender(_share_target(parts, minimums, target), blender, temporary_root)
    ground = _ground(parts)
    highest = _top(parts)
    accepted, kept, lost_surface = [], 0, 0
    for before, after in zip(parts, output["partitions"]):
        require("refused" not in after, before["id"], str(after.get("refused")))
        try:
            validate_partition(before, after, height)
            # A flattened top would make the whole mech shorter and refuse the fit later.
            keeps_height = _keeps_standing_height(before, after, ground, highest, height)
            keeps_surface = after["faces"] == before["faces"] or covers_source(before, after, height)
            lost_surface += not keeps_surface
            after = lift_to_ground(after, ground) if keeps_height and keeps_surface else None
        except LeftSourceArea:
            after = None
        if after is None:
            # Collapse overshoots on a few small, sharp pieces and pinches some tubes.
            # Their original faces cost little and look right, so use those instead.
            after, kept = before, kept + 1
        accepted.append(after)
    return accepted, kept, lost_surface, output["blender"]


def _keeps_standing_height(before, after, lowest, highest, height):
    """A piece that touches the ground or the very top must still reach it."""
    old = [vertex["position"][2] for vertex in before["vertices"]]
    new = [after["vertices"][index]["position"][2] for face in after["faces"] for index in face]
    margin = SURFACE_MARGIN * height
    keeps_bottom = min(old) > lowest or min(new) <= lowest + margin
    keeps_top = max(old) < highest or max(new) >= highest - margin
    return keeps_bottom and keeps_top


def _reduce_as_far_as_possible(parts, minimums, height, blender, temporary_root):
    """Find the fewest faces each piece can really reach while it passes every check.

    The counted minimum is only a lower limit: Blender often stops above it, or makes
    a piece that fails a check. Each piece is therefore tried at several sizes, and
    keeps its own faces when none of them is good.
    """
    proposals, sources = [], []
    for index, (part, minimum) in enumerate(zip(parts, minimums)):
        removable = len(part["faces"]) - minimum
        for size in sorted({minimum + removable * step // 4 for step in range(4)}):
            if size < len(part["faces"]):
                proposals.append(dict(part, target=size))
                sources.append(index)
    accepted, lost_surface, version = list(parts), set(), None
    lowest = _ground(parts)
    highest = _top(parts)
    if proposals:
        output = _run_blender(proposals, blender, temporary_root)
        version = output["blender"]
        for index, after in zip(sources, output["partitions"]):
            if "refused" in after or len(after["faces"]) >= len(accepted[index]["faces"]):
                continue
            try:
                validate_partition(parts[index], after, height)
            except ConversionError:
                continue
            if not _keeps_standing_height(parts[index], after, lowest, highest, height):
                continue
            if not covers_source(parts[index], after, height):
                lost_surface.add(index)
                continue
            lifted = lift_to_ground(after, lowest)
            if lifted is not None:
                accepted[index] = lifted
    kept = sum(accepted[index] is parts[index] for index in set(sources))
    return accepted, kept, len(lost_surface), version


def _face_direction(vertices, face):
    """Return the face's normal; its length is twice the face's area."""
    first, second, third = (vertices[index]["position"] for index in face)
    one = [b - a for a, b in zip(first, second)]
    two = [b - a for a, b in zip(first, third)]
    return [one[1]*two[2] - one[2]*two[1], one[2]*two[0] - one[0]*two[2], one[0]*two[1] - one[1]*two[0]]


def lift_to_ground(part, ground):
    """Return the part with its corners lifted to the ground, or None if that damages a face.

    Simplifying can push a corner below the lowest point of the source. A fitted mech
    stands on that point, so one such corner would put a foot into the ground.
    """
    low = {index for index, vertex in enumerate(part["vertices"]) if vertex["position"][2] < ground}
    if not low:
        return part
    vertices = [dict(vertex, position=[*vertex["position"][:2], max(vertex["position"][2], ground)])
                for vertex in part["vertices"]]
    for face in part["faces"]:
        if low.isdisjoint(face):
            continue
        old, new = _face_direction(part["vertices"], face), _face_direction(vertices, face)
        old_length, new_length = math.hypot(*old), math.hypot(*new)
        # Under a thousandth of its area the face is as good as gone.
        flattened = new_length <= 1e-3 * old_length
        flipped = sum(a * b for a, b in zip(old, new)) < 0
        if flattened or flipped:
            return None
    return dict(part, vertices=vertices)


def reduce_scene(scene, target, height, *, blender=None, temporary_root=None, automatic=False):
    """Simplify each protected piece, and refuse a target the model cannot reach.

    automatic means that nobody asked for this target. Where it is out of reach, the
    lowest count the model can reach is used instead of a refusal. A target that a
    person set is never changed: the refusal names the lowest one that works.
    """
    count = _face_count(scene)
    require(type(target) is int and target > 0, "lod target", "Expected a positive triangle target.")
    if count <= target:
        return scene, {"source_triangles": count, "target_triangles": target, "triangles": count,
                       "partitions": 0, "pieces_kept_whole": 0, "pieces_kept_fuller": 0, "blender": None}
    require(blender is not None, "blender", "Set Blender to generate the distance LOD, or select an authored LOD 1.")
    from mw3_donor import local_path
    blender = local_path(Path(blender))
    require(blender.is_file(), "blender", "Configured Blender executable is missing.")
    parts = partitions(scene)
    minimums = [minimum_triangles(part) for part in parts]
    reduced = None
    if target >= sum(minimums):
        try:
            accepted, kept, lost_surface, version = _reduce_to_target(
                parts, minimums, target, height, blender, temporary_root)
            reduced = _scene(accepted)
        except ConversionError as error:
            # A failed run of Blender itself would only fail again.
            if str(error).startswith("blender:"):
                raise
    if reduced is None or _face_count(reduced) > target:
        accepted, kept, lost_surface, version = _reduce_as_far_as_possible(
            parts, minimums, height, blender, temporary_root)
        reduced = _scene(accepted)
        lowest = _face_count(reduced)
        if automatic:
            target = max(target, lowest)
        require(lowest <= target, "lod target",
                f"This model of {count} triangles cannot go down to {target}: its {len(parts)} protected pieces need "
                f"{lowest}. Set the target to {lowest} or more, or select an authored LOD 1.")
    actual = _face_count(reduced)
    script = Path(__file__).with_name("donor_lod_blender.py")
    return reduced, {"source_triangles": count, "target_triangles": target, "triangles": actual,
                     "partitions": len(parts), "pieces_kept_whole": kept, "blender": version,
                     # Pieces that got more faces than asked for, because fewer lost their shape.
                     "pieces_kept_fuller": lost_surface,
                     "protected_junction_faces": sum(part["protected_junction_faces"] for part in parts),
                     "script_sha256": hashlib.sha256(script.read_bytes()).hexdigest()}
