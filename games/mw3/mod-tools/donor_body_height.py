"""Measure how tall a mech's body is, without antennas and other thin parts on top.

An antenna can add a third to a mech's height. Matching full heights would then shrink the
body, so a fit matches the bodies instead. Only the shape decides what is thin, because part
names differ between games and a model without a skeleton has none.
"""

from __future__ import annotations

import numpy as np

# The mech is cut into this many level slices to find its widest one.
SLICES = 200

# A slice belongs to the body when it covers at least this share of the widest slice. Antennas
# and fins cover well under 1 %, and a roof weapon covers 10 % or more.
SMALLEST_BODY_SHARE = 0.03

# Halving the gap between two slices this often finds the edge to a millionth of the height.
REFINEMENTS = 14


def _covered_length(starts, ends):
    """Return how much of a line these intervals cover, counting overlaps once."""
    order = np.argsort(starts)
    starts, ends = starts[order], ends[order]
    covered_until = np.maximum.accumulate(ends)
    new_starts = starts.copy()
    new_starts[1:] = np.maximum(starts[1:], covered_until[:-1])
    return float(np.maximum(0, covered_until - new_starts).sum())


def _slice_area(triangles, height):
    """Return the covered width times the covered depth of a level cut.

    Covered lengths ignore the empty space between two antennas, and unlike a true area they
    also work for models with open surfaces.
    """
    above = triangles[:, :, 2] >= height
    corners_above = above.sum(axis=1)
    cut = (corners_above > 0) & (corners_above < 3)
    if not cut.any():
        return 0.0
    triangles, above = triangles[cut], above[cut]
    lowest = np.full((len(triangles), 2), np.inf)
    highest = np.full((len(triangles), 2), -np.inf)
    for first, second in ((0, 1), (1, 2), (2, 0)):
        crosses = above[:, first] != above[:, second]
        start, end = triangles[crosses, first], triangles[crosses, second]
        share = (height - start[:, 2]) / (end[:, 2] - start[:, 2])
        place = (start + (end - start) * share[:, None])[:, :2]
        lowest[crosses] = np.minimum(lowest[crosses], place)
        highest[crosses] = np.maximum(highest[crosses], place)
    width = _covered_length(lowest[:, 1], highest[:, 1])
    depth = _covered_length(lowest[:, 0], highest[:, 0])
    return width * depth


def body_height(triangles):
    """Return the height from the lowest point to the top of the body.

    triangles has the shape (count, 3 corners, 3 axes), with Z up.
    """
    triangles = np.asarray(triangles, float).reshape(-1, 3, 3)
    bottom, top = float(triangles[:, :, 2].min()), float(triangles[:, :, 2].max())
    full_height = top - bottom
    step = full_height / SLICES
    levels = bottom + step * (np.arange(SLICES) + 0.5)
    areas = np.array([_slice_area(triangles, level) for level in levels])
    smallest = areas.max() * SMALLEST_BODY_SHARE
    if areas.max() <= 0 or areas[-1] >= smallest:
        # A flat test shape has no slices to compare, and a wide top has nothing above it.
        return full_height
    inside = levels[np.nonzero(areas >= smallest)[0][-1]]
    outside = inside + step
    for _ in range(REFINEMENTS):
        middle = (inside + outside) / 2
        if _slice_area(triangles, middle) >= smallest:
            inside = middle
        else:
            outside = middle
    return float(inside - bottom)


def scene_triangles(scene):
    """Return every triangle of a converter scene as one array."""
    positions = [corner["position"] for obj in scene["objects"] for corner in obj["vertices"]]
    return np.asarray(positions, float).reshape(-1, 3, 3)


def controller_triangles(controller, worlds, native_to_donor):
    """Return the triangles of a decoded MW3 mech in its standing pose, with Z up."""
    triangles = []
    for index, node in enumerate(controller["nodes"]):
        model_index = node.get("model_index")
        if model_index is None:
            continue
        model = controller["models"][model_index]
        native = np.array([[vertex[axis] for axis in "xyz"] + [1] for vertex in model["vertices"]])
        if not len(native):
            continue
        places = (native @ (native_to_donor @ worlds[index]).T)[:, :3]
        for polygon in model["polygons"]:
            corners = polygon["vertex_indices"]
            for last in range(2, len(corners)):
                triangles.append(places[[corners[0], corners[last - 1], corners[last]]])
    return np.asarray(triangles, float).reshape(-1, 3, 3)
