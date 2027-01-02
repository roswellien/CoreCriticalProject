"""Deterministic, part-local Garland/Heckbert quadric edge collapse.

Only existing edges may collapse. No vertices, quadrics or paint cross a rigid
part boundary. Plane quadrics measure squared distance; endpoint/midpoint
candidates handle singular systems (flat panels). Stable indices break ties.
This is an offline fallback; authored low-poly geometry gives better art control.
"""

import heapq
import math

import numpy as np


def allocate_triangles(counts, areas, target, minimum, *, relax_minimum=False):
    """Reserve each part's minimum, then distribute remaining triangles by area.

    The native builder relaxes its preferred reserve when needed. Other callers can
    keep an explicit minimum strict by leaving relax_minimum disabled.
    """
    if type(target) is not int or target <= 0 or type(minimum) is not int or minimum <= 0:
        raise ValueError("Triangle budget and part minimum must be positive integers")
    budgets = [min(count, minimum) for count in counts]
    if relax_minimum:
        # Keep every nonempty part, but do not let the preferred reserve consume the LOD.
        while sum(budgets) > target and minimum > 1:
            minimum -= 1
            budgets = [min(count, minimum) for count in counts]
    if sum(budgets) > target:
        raise ValueError("Triangle budget cannot cover the per-part minimum")
    remaining = min(target, sum(counts)) - sum(budgets)
    while remaining:
        active = [i for i, count in enumerate(counts) if budgets[i] < count]
        weights = [max(float(areas[i]), 1e-12) for i in active]
        total = sum(weights)
        shares = [remaining * weight / total for weight in weights]
        increments = [min(counts[i] - budgets[i], math.floor(s)) for i, s in zip(active, shares)]
        if not any(increments):
            # Largest remainder, then original part order, is reproducible.
            best = max(range(len(active)), key=lambda j: (shares[j], -active[j]))
            increments[best] = 1
        for i, amount in zip(active, increments):
            budgets[i] += amount
            remaining -= amount
    return budgets


def simplify(corners, target, *, minimum=1, accept_closest=False):
    """Collapse edges down to `target` triangles.

    Some shapes stop a little above it, because every further collapse would tear or flip
    a face. `accept_closest` returns that result instead of refusing it.
    """
    if len(corners) // 3 <= target:
        return corners
    positions, lookup, indices = [], {}, []
    for point, _ in corners:
        # Independent float32 source bones can bake a shared position a few
        # micrometres apart. Weld at 0.1 mm before collapse to avoid opening
        # cracks along every source hard-normal/material seam.
        key = tuple(round(float(value), 4) for value in point)
        if key not in lookup:
            lookup[key] = len(positions)
            positions.append(key)
        indices.append(lookup[key])
    positions = np.array(positions, dtype=float)
    faces = np.array(indices, dtype=int).reshape(-1, 3)
    quadrics = np.zeros((len(positions), 4, 4))
    colours = np.zeros((len(positions), 3))
    weights = np.zeros(len(positions))
    neighbours = [set() for _ in positions]
    alive = np.ones(len(faces), dtype=bool)
    for index, face in enumerate(faces):
        a, b, c = positions[face]
        normal = np.cross(b - a, c - a)
        area = float(np.linalg.norm(normal))
        if area <= 1e-15:
            alive[index] = False
            continue
        normal /= area
        plane = np.r_[normal, -np.dot(normal, a)]
        quadric = np.outer(plane, plane)
        for corner, vertex in enumerate(face):
            neighbours[vertex].add(index)
            quadrics[vertex] += quadric
            colour = corners[index * 3 + corner][1]
            colours[vertex] += area * np.array([colour[channel] for channel in "rgb"])
            weights[vertex] += area
    heap, versions = [], [0] * len(positions)

    def offer(a, b):
        a, b = sorted((int(a), int(b)))
        if a == b:
            return
        quadric = quadrics[a] + quadrics[b]
        candidates = [positions[a], positions[b], (positions[a] + positions[b]) / 2]
        try:
            optimum = np.linalg.solve(quadric[:3, :3], -quadric[:3, 3])
            # Avoid an ill-conditioned solve throwing a distant spike.
            length = np.linalg.norm(positions[a] - positions[b])
            if np.linalg.norm(optimum - candidates[2]) <= length:
                candidates.append(optimum)
        except np.linalg.LinAlgError:
            pass
        costs = [float(np.r_[p, 1] @ quadric @ np.r_[p, 1]) for p in candidates]
        best = min(range(len(costs)), key=lambda i: (costs[i], i))
        heapq.heappush(
            heap, (max(0.0, costs[best]), a, b, versions[a], versions[b], tuple(candidates[best]))
        )

    edges = set()
    for face in faces[alive]:
        for a, b in ((face[0], face[1]), (face[1], face[2]), (face[2], face[0])):
            edges.add(tuple(sorted((int(a), int(b)))))
    # Open surface borders need perpendicular constraint planes. Without these
    # standard QEM boundary quadrics, planar armour panels have zero collapse
    # cost and can shrink away while leaving a shredded silhouette.
    for a, b in sorted(edges):
        shared = sorted(neighbours[a] & neighbours[b])
        if len(shared) == 1:
            points = positions[faces[shared[0]]]
            face_normal = np.cross(points[1] - points[0], points[2] - points[0])
            boundary_normal = np.cross(positions[b] - positions[a], face_normal)
            length = np.linalg.norm(boundary_normal)
            if length > 1e-15:
                boundary_normal /= length
                plane = np.r_[boundary_normal, -np.dot(boundary_normal, positions[a])]
                constraint = 10 * np.outer(plane, plane)
                quadrics[a] += constraint
                quadrics[b] += constraint
    for a, b in sorted(edges):
        offer(a, b)
    count = int(alive.sum())
    minimum = min(minimum, count)
    while count > target and heap:
        _, a, b, va, vb, point = heapq.heappop(heap)
        if va != versions[a] or vb != versions[b] or not (neighbours[a] & neighbours[b]):
            continue
        shared = neighbours[a] & neighbours[b]
        adjacent_a = {int(v) for i in neighbours[a] for v in faces[i]} - {a, b}
        adjacent_b = {int(v) for i in neighbours[b] for v in faces[i]} - {a, b}
        opposite = {int(v) for i in shared for v in faces[i]} - {a, b}
        # The link condition preserves manifold connectivity. Collapsing a
        # nonmanifold edge or joining unrelated fans can tear the armour open.
        if len(shared) > 2 or adjacent_a & adjacent_b != opposite:
            continue
        touched = sorted(neighbours[a] | neighbours[b])
        point = np.array(point)
        replacements, removed = {}, []
        valid = True
        for index in touched:
            face = faces[index].copy()
            face[face == b] = a
            if len(set(face)) != 3:
                removed.append(index)
                continue
            old = positions[faces[index]]
            new = positions[face].copy()
            new[face == a] = point
            old_normal = np.cross(old[1] - old[0], old[2] - old[0])
            new_normal = np.cross(new[1] - new[0], new[2] - new[0])
            if np.dot(old_normal, new_normal) <= 1e-20:
                valid = False
                break
            replacements[index] = face
        if not valid or count - len(removed) < max(minimum, target - 1):
            continue
        for index in touched:
            for vertex in faces[index]:
                neighbours[vertex].discard(index)
        for index in removed:
            alive[index] = False
        count -= len(removed)
        for index, face in replacements.items():
            faces[index] = face
            for vertex in face:
                neighbours[vertex].add(index)
        positions[a] = point
        quadrics[a] += quadrics[b]
        colours[a] += colours[b]
        weights[a] += weights[b]
        versions[a] += 1
        versions[b] += 1
        for vertex in sorted({int(v) for i in neighbours[a] for v in faces[i]} - {a}):
            offer(a, vertex)
    missed_target = count > target and not accept_closest
    if missed_target or count < minimum:
        raise ValueError(
            f"Cannot reach triangle budget {target}: {count} remain; author a base mesh"
        )
    output = []
    for face in faces[alive]:
        for vertex in face:
            colour = np.rint(colours[vertex] / max(weights[vertex], 1e-30)).clip(0, 255)
            output.append((positions[vertex].copy(), dict(zip("rgb", map(int, colour)))))
    return output
