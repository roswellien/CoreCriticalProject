#!/usr/bin/env python3
"""Build a draw-only terrain mesh with carved cliff walls for one operation.

MW3 terrain is a set of mesh nodes in the operation's gamez.zbd. The game uses
the same meshes to draw the ground and to answer ground-height, shot and
collision queries (docs/terrain-ground-query-findings-2026-12-11.md), so a finer
mesh must only ever be drawn, never handed to the simulation. This tool writes a
sidecar file; with the runtime option --cc-terrain-detail, the model draw uses
the detailed copy of each matching terrain model and the simulation keeps the
original.

What changes:

- Steep polygons (cliff walls) whose texture has a height master (the same
  height images the parallax and normal maps were built from) are cut into
  small triangles, about `target_edge` metres on a side, and pushed in and out
  horizontally by that height, sampled through the polygon's own texture
  coordinates. The gullies, ledges and buttresses painted into the rock
  therefore gain real depth, lined up with the normal map's shading. The push
  is at most `out_depth` metres outward and `in_depth` metres inward (0.5 m
  each by default). The two limits are separate because they cost different
  things: rock standing proud of the wall the game collides with lets shots
  and mechs visibly pass into it, while a recess only leaves a gap behind the
  solid surface; deep recesses also deform smaller rocks that share the cliff
  texture. The drawn wall stays close to where the game thinks it is.
- Every other polygon (mesa tops, valley floors, gentle slopes, walls without
  a height master) is drawn exactly as authored.
- The push fades to zero near any edge a carved wall shares with a polygon that
  is not carved (the mesa rim, the valley floor, water, models left original),
  so carved walls meet the untouched terrain without gaps.

Why it has no cracks: every edge is cut by a rule that depends only on that
edge's length, and each corner or edge point is carved once and then reused by
every triangle that shares it, even across models and texture seams.

Texture coordinates and vertex colours are interpolated from the original
corners, so materials match the original polygon. Shading normals of carved
walls are computed from the carved shape, so the game's lighting shows it.
"""

import argparse
import fnmatch
import json
import math
import re
import struct
import sys
import zlib
from fractions import Fraction
from pathlib import Path

# Sidecar layout, little-endian. Read by the renderer's terrain detail loader
# (runtime/mw3-re/src/frontend/core_critical/renderer/geometry/terrain_detail.cpp):
#   magic "CCTDTL04", u32 model count, then per model:
#     char[32] name (NUL padded), u32 source vertex count, u32 source polygon count,
#     source positions (3 floats each, used to check the game's model matches),
#     u32 compressed mesh size, u32 mesh size, then the mesh as a zlib stream:
#       u32 position count, positions (3 floats each),
#       u32 normal count, normals (3 floats each),
#       then per source polygon: u32 triangle count, u32 flags (bit 0: carved),
#       and per triangle three corners of u32 position index, u32 normal index,
#       then u, v, r, g, b floats.
# Triangle corners are in source polygon order (the game reverses them to draw).
# The runtime draws carved polygons' triangles on its GPU path and every other
# polygon from the game's own model; uncarved triangles are still written for
# the sun shadow casters. A carved polygon may keep its triangle count (small
# walls already under the target edge are only moved), so the flag is explicit.
# The meshes are compressed (#1011) because reading them was most of a
# world's load: C3's sidecar is 457 MB raw and about 90 MB compressed, and the
# runtime inflates it on a loading thread. Names, counts and source positions
# stay uncompressed so startup can check every file by reading only those.
SIDECAR_MAGIC = b"CCTDTL04"
# zlib level 6: within 2% of level 9 on C3 at a fifth of the time.
MESH_COMPRESSION_LEVEL = 6
POLYGON_CARVED = 1
NAME_BYTES = 32

# Largest detailed model written, in positions and in normals. The runtime
# draws a detailed model's carved walls through its GPU geometry path (limit
# 1,000,000 corners) and only the uncarved rest through the original CPU model
# draw, so this is a sanity bound on sidecar size rather than a buffer size.
# C1's largest carved model has about 22,500 positions. A model over the bound
# stays original.
DRAW_BUFFER_VERTICES = 65535

# Terrain models are named g<digits> (water is ocean*/river*; other g<digits>
# nodes are not flagged as terrain, so the flag test below excludes them).
TERRAIN_NAME = re.compile(r"^g\d+$")

# Positions that round to the same centimetre are one shared corner. Shared
# terrain corners are exact copies in the data; the rounding only guards
# against printing noise in the JSON extraction.
WELD_DECIMALS = 2

# Y is up in MW3 world space.
UP_AXIS = 1

# A drawn triangle is a cliff wall when its normal's upward part is below this:
# steeper than about 53 degrees.
WALL_MAX_UPWARD = 0.6

# The carving reaches full depth this many metres away from an uncarved edge.
FADE_DISTANCE = 3.0

# Cell size of the grid used to find uncarved edges near a point, metres.
FADE_GRID_CELL = 4.0

# Default longest side, in pixels, a height master is shrunk to before
# carving. One texture repeat covers about 30-60 m of C1 cliff, so 24 pixels
# keeps shapes of roughly 3-5 m and up: what 2-3 m triangles can draw without
# breaking into a faceted pattern. Finer grain is the normal map's job.
DEFAULT_RELIEF_PIXELS = 24
MAX_RELIEF_PIXELS = 512

# The defaults below are the look the owner chose on 2026-12-11 from a
# sunrise comparison of five variants ("Ledges, 3 m in"), with the depth
# reduced on 2026-12-12 after playtesting showed rocks sharing the cliff
# texture deformed badly at 3 m in; the owner then chose 0.5 m out and 0.5 m
# in (the depth options) over 1 m. Ledges sharpened with tanh(4 h), carved
# triangles at most 1.75 m on a side so the ledge steps stay steep.
DEFAULT_LEDGE_SHARPNESS = 4.0
DEFAULT_TARGET_EDGE = 1.75

# The natural cliff and rock textures carved in each operation world (the
# zbd/<world> folder name), chosen from a survey of steep terrain area by
# texture (issue 1011). Terrain models also carry buildings, bunkers, dams,
# mine pits and other built walls that must stay flat, so only rock is
# listed. Operation 4 has two worlds, c4 and c4b. Patterns are matched against
# the texture name without extension, ignoring case.
OPERATION_TEXTURES = {
    # Mesa cliffs (txwall*) and the red rock trims under them.
    "c1": ("txwall*", "txtrim01", "txtrim02"),
    # Cave and gorge rock, moss-covered rock walls.
    "c2": ("cave01", "cave02", "cave03", "gwall01", "gwall02", "gmoss01", "rocktop03"),
    # Layered jungle cliff faces.
    "c3": ("wallface01", "wallface03"),
    # Canyon cliffs and rock.
    "c4": ("rockcliff01", "clifwall01", "clifwall02", "rocktop03"),
    # Volcanic rock and the ice cliffs.
    "c4b": ("volcano02b", "volcano03", "volcano04", "c4_underground14", "wallice01"),
}
DEFAULT_OPERATION = "c1"


def validate_relief_pixels(relief_pixels):
    if not isinstance(relief_pixels, int):
        raise ValueError("Relief pixels must be an integer.")
    if relief_pixels < 2 or relief_pixels > MAX_RELIEF_PIXELS:
        raise ValueError(f"Relief pixels must be between 2 and {MAX_RELIEF_PIXELS} inclusive.")


def is_terrain_node(node, models):
    flags = node.get("flags", {})
    model_index = node.get("model_index", -1)
    return bool(flags.get("terrain")) and 0 <= model_index < len(models)


def is_refinable_terrain_node(node, models):
    """A drawn ground model whose vertices are already in world space."""
    if not is_terrain_node(node, models) or not node["flags"].get("altitude_surface"):
        return False
    if not TERRAIN_NAME.match(node.get("name", "")):
        return False
    # "Initial" means an identity transform. The few terrain nodes with their own
    # rotate/translate/scale are left to draw as before in this prototype.
    transform = node.get("data", {}).get("Object3d", {}).get("transform")
    return transform == "Initial"


def weld_key(position):
    return tuple(round(value, WELD_DECIMALS) for value in position)


def edge_key(position_a, position_b):
    return tuple(sorted((weld_key(position_a), weld_key(position_b))))


def subtract(a, b):
    return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def normalized(vector, fallback=(0.0, 1.0, 0.0)):
    length = math.sqrt(dot(vector, vector))
    if length <= 1e-12:
        return list(fallback)
    return [vector[0] / length, vector[1] / length, vector[2] / length]


def outward_normal(a, b, c):
    """Unnormalised normal of a drawn triangle, pointing out of the ground.

    In C1 the drawn winding of flat ground gives a downward cross product
    (7964 of 7984 level triangles), so the outward side is its negative.
    """
    normal = cross(subtract(b, a), subtract(c, a))
    return [-normal[0], -normal[1], -normal[2]]


def model_positions(model):
    return [[vertex["x"], vertex["y"], vertex["z"]] for vertex in model.get("vertices", [])]


def polygon_corner_data(model, polygon):
    """Per corner, in source order: position, uv, colour and authored normal.

    uv and authored normal are None when the polygon has none.
    """
    vertices = model.get("vertices", [])
    normals = model.get("normals", [])
    corners = polygon.get("vertex_indices", [])
    positions = [[vertices[i]["x"], vertices[i]["y"], vertices[i]["z"]] for i in corners]
    materials = polygon.get("materials") or [{}]
    uv_list = materials[0].get("uv_coords") or []
    uvs = [[uv["u"], uv["v"]] for uv in uv_list] if len(uv_list) == len(corners) else None
    color_list = polygon.get("vertex_colors") or []
    if len(color_list) == len(corners):
        colors = [[color["r"], color["g"], color["b"]] for color in color_list]
    else:
        colors = [[255.0, 255.0, 255.0] for _ in corners]
    normal_indices = polygon.get("normal_indices") or []
    authored_normals = None
    if normals and len(normal_indices) == len(corners):
        authored_normals = [
            [normals[i]["x"], normals[i]["y"], normals[i]["z"]] for i in normal_indices
        ]
    return positions, uvs, colors, authored_normals


def drawn_triangles(corner_count, is_strip):
    """The game's triangles for one polygon, as source corner indices.

    The model draw reverses the corners, then fans from the first reversed
    corner or walks the strip (gmod_draw.cpp). Each triangle is returned in
    that drawn winding.
    """
    reversed_corners = list(range(corner_count - 1, -1, -1))
    triangles = []
    for k in range(2, corner_count):
        if is_strip:
            first = k - 2
            first_is_odd = first % 2 == 1
            if first_is_odd:
                a, b = first + 1, first
            else:
                a, b = first, first + 1
            triangles.append([reversed_corners[a], reversed_corners[b], reversed_corners[k]])
        else:
            triangles.append([reversed_corners[0], reversed_corners[k - 1], reversed_corners[k]])
    return triangles


def polygon_triangles(model, polygon):
    """The drawn triangles of a polygon as lists of three corner positions."""
    positions, _, _, _ = polygon_corner_data(model, polygon)
    if len(positions) < 3:
        return []
    is_strip = (polygon.get("flags") or {}).get("tri_strip", False)
    return [
        [positions[k] for k in triangle] for triangle in drawn_triangles(len(positions), is_strip)
    ]


def is_wall_triangle(positions, polygon):
    """A steep, ordinary (not overlay) triangle: the only kind that gets carved."""
    if polygon.get("priority", 0) != 0:
        return False
    normal = normalized(outward_normal(*positions), fallback=(0.0, 1.0, 0.0))
    return abs(normal[UP_AXIS]) < WALL_MAX_UPWARD


def polygon_texture_name(polygon, materials, textures):
    """The texture file name of a polygon's first material, or None if untextured."""
    polygon_materials = polygon.get("materials") or []
    if not polygon_materials:
        return None
    material_index = polygon_materials[0].get("material_index", -1)
    if not 0 <= material_index < len(materials):
        return None
    textured = materials[material_index].get("Textured")
    if not textured:
        return None
    texture_index = textured.get("texture_index", -1)
    if not 0 <= texture_index < len(textures):
        return None
    return textures[texture_index].get("name")


# ---------------------------------------------------------------- height maps


def _smooth(t):
    return t * t * (3 - 2 * t)


class HeightField:
    """A texture's height master, smoothed down to what triangles can show.

    The height masters (one per texture, the same pixels the parallax and
    normal maps were built from) hold detail down to about a centimetre. A
    carved triangle is metres across, so the image is shrunk to at most
    `relief_pixels` on its long side, which keeps the shapes the
    triangles can follow (gullies, ledges, buttresses) and leaves the fine
    grain to the normal map. Values are rescaled to -1 (deepest) .. 1 (highest).
    """

    def __init__(self, width, height, values):
        self.width = width
        self.height = height
        self.values = values

    @classmethod
    def from_image(cls, path, relief_pixels, sharpness=0.0):
        """`sharpness` above 0 turns gentle slopes into steps.

        Smooth relief barely shadows itself under a low sun. Pushing each value
        towards -1 or 1 (tanh(k h) / tanh(k)) makes flatter faces with steep
        steps between them: ledges whose sides throw shadows. 0 keeps the
        height master's own profile.
        """
        validate_relief_pixels(relief_pixels)
        from PIL import Image, ImageFilter

        image = Image.open(path).convert("L")
        scale = relief_pixels / max(image.size)
        size = (max(1, round(image.size[0] * scale)), max(1, round(image.size[1] * scale)))
        # Box-average first so no fine grain aliases into the small image.
        small = image.resize(size, Image.Resampling.BOX).filter(ImageFilter.GaussianBlur(0.75))
        raw = list(small.tobytes())
        mean = sum(raw) / len(raw)
        spread = max(abs(value - mean) for value in raw) or 1.0
        values = [(value - mean) / spread for value in raw]
        if sharpness > 0:
            scale = math.tanh(sharpness)
            values = [math.tanh(sharpness * value) / scale for value in values]
        return cls(size[0], size[1], values)

    def sample(self, u, v):
        """Bilinear, wrapping like the game's repeating textures."""
        x = (u % 1.0) * self.width - 0.5
        y = (v % 1.0) * self.height - 0.5
        x0, y0 = math.floor(x), math.floor(y)
        fx, fy = x - x0, y - y0

        def at(column, row):
            return self.values[(row % self.height) * self.width + (column % self.width)]

        top = at(x0, y0) + (at(x0 + 1, y0) - at(x0, y0)) * fx
        bottom = at(x0, y0 + 1) + (at(x0 + 1, y0 + 1) - at(x0, y0 + 1)) * fx
        return top + (bottom - top) * fy


def carved_texture_patterns(operation=DEFAULT_OPERATION, textures=None):
    """The texture patterns to carve: explicit ones, or the operation's rock list."""
    if textures:
        return tuple(textures)
    if operation not in OPERATION_TEXTURES:
        raise ValueError(f"Unknown operation {operation!r}; known: {sorted(OPERATION_TEXTURES)}")
    return OPERATION_TEXTURES[operation]


def load_height_fields(
    height_directory,
    texture_names,
    relief_pixels=DEFAULT_RELIEF_PIXELS,
    patterns=OPERATION_TEXTURES[DEFAULT_OPERATION],
    sharpness=0.0,
):
    """Height fields by texture name, for the rock textures that have a master.

    Only textures matching `patterns` are carved: terrain models also carry
    buildings, stairs and trim whose flat faces must stay flat.
    """
    validate_relief_pixels(relief_pixels)
    fields = {}
    if height_directory is None:
        return fields
    directory = Path(height_directory)
    for name in sorted(set(texture_names)):
        stem = Path(name).stem
        if not any(fnmatch.fnmatch(stem.lower(), pattern.lower()) for pattern in patterns):
            continue
        path = directory / f"{stem}-height-master.png"
        if path.is_file():
            fields[name] = HeightField.from_image(path, relief_pixels, sharpness)
    return fields


# ---------------------------------------------------------------- carving


class CarveStatistics:
    def __init__(self):
        self.wall_triangles_in = 0
        self.wall_triangles_out = 0
        self.other_triangles = 0
        self.largest_push = 0.0
        self.largest_model_vertices = 0


def _segment_distance(point, start, end):
    direction = subtract(end, start)
    length_squared = dot(direction, direction)
    if length_squared <= 1e-12:
        offset = subtract(point, start)
        return math.sqrt(dot(offset, offset))
    t = max(0.0, min(1.0, dot(subtract(point, start), direction) / length_squared))
    closest = [start[axis] + t * direction[axis] for axis in range(3)]
    offset = subtract(point, closest)
    return math.sqrt(dot(offset, offset))


class FadeEdges:
    """The edges where carving must fade out, indexed by a coarse grid."""

    def __init__(self, segments):
        self.segments = segments
        self.cells = {}
        for index, (start, end) in enumerate(segments):
            low = [min(start[axis], end[axis]) - FADE_DISTANCE for axis in range(3)]
            high = [max(start[axis], end[axis]) + FADE_DISTANCE for axis in range(3)]
            cell_low = [math.floor(value / FADE_GRID_CELL) for value in low]
            cell_high = [math.floor(value / FADE_GRID_CELL) for value in high]
            for cx in range(cell_low[0], cell_high[0] + 1):
                for cy in range(cell_low[1], cell_high[1] + 1):
                    for cz in range(cell_low[2], cell_high[2] + 1):
                        self.cells.setdefault((cx, cy, cz), []).append(index)

    def weight(self, point):
        """0 on an uncarved edge, rising smoothly to 1 at FADE_DISTANCE from it."""
        cell = tuple(math.floor(value / FADE_GRID_CELL) for value in point)
        nearest = FADE_DISTANCE
        for index in self.cells.get(cell, ()):
            start, end = self.segments[index]
            nearest = min(nearest, _segment_distance(point, start, end))
        return _smooth(nearest / FADE_DISTANCE)


class Carving:
    """Shared inputs of the carved surface, the same for every model."""

    def __init__(
        self, out_depth, in_depth, target_edge, fade_edges, fade_edge_keys, push_directions
    ):
        self.out_depth = out_depth
        self.in_depth = in_depth
        self.target_edge = target_edge
        self.fade_edges = fade_edges
        self.fade_edge_keys = fade_edge_keys
        self.push_directions = push_directions
        self.statistics = CarveStatistics()
        # Carved positions of corners and edge points, by where they are on the
        # original mesh. Two triangles sharing an edge (even with different
        # textures or texture coordinates) reuse the first one's points, so the
        # carved surface never opens a gap along it.
        self.shared_points = {}

    def direction_at(self, key):
        return self.push_directions.get(key, [0.0, 0.0, 0.0])

    def carved(self, flat_point, direction, relief, on_fade_edge):
        """The flat point pushed horizontally along `direction` by `relief` (-1..1)."""
        if on_fade_edge or (self.out_depth == 0 and self.in_depth == 0):
            return list(flat_point)
        horizontal = [direction[0], 0.0, direction[2]]
        length = math.sqrt(dot(horizontal, horizontal))
        if length <= 1e-6:
            return list(flat_point)
        # High parts of the height map stand out, low parts sink in, each
        # scaled to its own limit.
        depth = self.out_depth if relief > 0 else self.in_depth
        push = depth * self.fade_edges.weight(flat_point) * relief
        self.statistics.largest_push = max(self.statistics.largest_push, abs(push))
        return [
            flat_point[0] + push * horizontal[0] / length,
            flat_point[1],
            flat_point[2] + push * horizontal[2] / length,
        ]


def carve_triangle(corners, carving, field):
    """Cut one drawn wall triangle into small triangles and carve them.

    `corners` holds three dicts with position, uv and color; `field` is the
    triangle's texture height field. The triangle is split on its longest
    edge, at the midpoint, until no edge is longer than the target. A source
    edge is therefore cut into 2^k equal parts with k decided by its length
    alone, which both triangles sharing it agree on.

    Returns (points, triangles): points as dicts with position, uv and color;
    triangles as index triples into points, in the input's winding.
    """
    positions = [corner["position"] for corner in corners]
    corner_keys = [weld_key(position) for position in positions]
    one, zero = Fraction(1), Fraction(0)
    point_index = {}
    points = []

    def blend(weights, values):
        size = len(values[0])
        return [sum(float(weights[k]) * values[k][axis] for k in range(3)) for axis in range(size)]

    def flat(weights):
        return blend(weights, positions)

    def shared_key(weights):
        """Where a corner or edge point sits on the original mesh, or None inside."""
        nonzero = [k for k in range(3) if weights[k] != 0]
        if len(nonzero) == 1:
            return ("corner", corner_keys[nonzero[0]])
        if len(nonzero) == 2:
            first, second = nonzero
            t = weights[second]
            if corner_keys[second] < corner_keys[first]:
                first, second, t = second, first, 1 - t
            return ("edge", corner_keys[first], corner_keys[second], t)
        return None

    def carved_position(weights):
        key = shared_key(weights)
        if key is not None and key in carving.shared_points:
            return carving.shared_points[key]
        uv = blend(weights, [corner["uv"] for corner in corners])
        direction = blend(weights, [carving.direction_at(k) for k in corner_keys])
        on_fade_edge = key is not None and key[0] == "edge" and key[1:3] in carving.fade_edge_keys
        position = carving.carved(flat(weights), direction, field.sample(*uv), on_fade_edge)
        if key is not None:
            carving.shared_points[key] = position
        return position

    def add_point(weights):
        if weights in point_index:
            return point_index[weights]
        point_index[weights] = len(points)
        points.append(
            {
                "position": carved_position(weights),
                "uv": blend(weights, [corner["uv"] for corner in corners]),
                "color": blend(weights, [corner["color"] for corner in corners]),
            }
        )
        return point_index[weights]

    def length(weights_a, weights_b):
        offset = subtract(flat(weights_a), flat(weights_b))
        return math.sqrt(dot(offset, offset))

    triangles = []
    pending = [((one, zero, zero), (zero, one, zero), (zero, zero, one))]
    while pending:
        triangle = pending.pop()
        edges = [(length(triangle[k], triangle[(k + 1) % 3]), k) for k in range(3)]
        longest, k = max(edges)
        if longest <= carving.target_edge:
            triangles.append([add_point(weights) for weights in triangle])
            continue
        a, b, c = triangle[k], triangle[(k + 1) % 3], triangle[(k + 2) % 3]
        middle = tuple((a[axis] + b[axis]) / 2 for axis in range(3))
        pending.append((a, middle, c))
        pending.append((middle, b, c))
    carving.statistics.wall_triangles_in += 1
    carving.statistics.wall_triangles_out += len(triangles)
    return points, triangles


def _wall_map(models_with_flags, field_for):
    """For each terrain triangle edge: whether carving may move it.

    `models_with_flags` is (model, carvable) pairs for every terrain model;
    `field_for(polygon)` is its texture's height field or None (not carved).
    Returns (edge carved-ness by edge key, outward push direction sums by corner).
    """
    edge_all_carved = {}
    push_sums = {}
    for model, carvable in models_with_flags:
        for polygon in model.get("polygons", []):
            for triangle in polygon_triangles(model, polygon):
                carved = (
                    carvable
                    and is_wall_triangle(triangle, polygon)
                    and field_for(polygon) is not None
                )
                for k in range(3):
                    key = edge_key(triangle[k], triangle[(k + 1) % 3])
                    all_carved, uses = edge_all_carved.get(key, (True, 0))
                    edge_all_carved[key] = (all_carved and carved, uses + 1)
                if carved:
                    normal = outward_normal(*triangle)
                    for position in triangle:
                        total = push_sums.setdefault(weld_key(position), [0.0, 0.0, 0.0])
                        total[0] += normal[0]
                        total[2] += normal[2]
    # An edge only one triangle uses is the open border of the terrain, where
    # something else (a building, the map edge) may meet it: carve it too
    # only where two carved triangles share it.
    carved_inside = {
        key: all_carved and uses >= 2 for key, (all_carved, uses) in edge_all_carved.items()
    }
    return carved_inside, push_sums


class DetailedModel:
    """A detailed terrain model in the game's model layout."""

    def __init__(self):
        self.positions = []
        self.normals = []
        # Per source polygon: triangles of three (position, normal, u, v, r, g, b).
        self.polygons = []
        self._position_index = {}
        self._normal_index = {}

    def _index(self, table, lookup, value):
        # Bit-identical float32 values share one entry.
        key = struct.pack("<3f", *value)
        if key not in lookup:
            lookup[key] = len(table)
            table.append(value)
        return lookup[key]

    def corner(self, position, normal, uv, color):
        position_index = self._index(self.positions, self._position_index, position)
        normal_index = self._index(self.normals, self._normal_index, normal)
        return (position_index, normal_index, *uv, *color)

    def fits_draw_buffers(self):
        return (
            len(self.positions) <= DRAW_BUFFER_VERTICES
            and len(self.normals) <= DRAW_BUFFER_VERTICES
        )


def _position_key(position):
    return struct.pack("<3f", *position)


def carve_model(model, carvable, carving, field_for):
    """Per source polygon, the drawn triangles: carved walls or the original ones.

    Each triangle is three dicts with position, uv, color and either an
    authored normal or None (carved: computed later from the carved shape).
    """
    result = []
    for polygon in model.get("polygons", []):
        positions, uvs, colors, authored = polygon_corner_data(model, polygon)
        if uvs is None:
            uvs = [[0.0, 0.0] for _ in positions]
        is_strip = (polygon.get("flags") or {}).get("tri_strip", False)
        triangles_out = []
        if len(positions) >= 3:
            for triangle in drawn_triangles(len(positions), is_strip):
                corner_positions = [positions[k] for k in triangle]
                field = field_for(polygon) if carvable else None
                if field is not None and is_wall_triangle(corner_positions, polygon):
                    corners = [
                        {"position": positions[k], "uv": uvs[k], "color": colors[k]}
                        for k in triangle
                    ]
                    points, small_triangles = carve_triangle(corners, carving, field)
                    for small in small_triangles:
                        triangles_out.append(
                            [dict(points[index], normal=None, carved=True) for index in small]
                        )
                else:
                    carving.statistics.other_triangles += 1
                    triangles_out.append(
                        [
                            {
                                "position": positions[k],
                                "uv": uvs[k],
                                "color": colors[k],
                                "normal": authored[k] if authored is not None else None,
                                "carved": False,
                            }
                            for k in triangle
                        ]
                    )
        result.append(triangles_out)
    return result


def carved_normals(carved_models):
    """Smooth shading normals over every carved triangle, by carved position.

    Accumulated across all models so a shared edge shades the same on both
    sides. Uncarved triangles keep their own normals and add nothing.
    """
    sums = {}
    for polygons in carved_models:
        for triangles in polygons:
            for triangle in triangles:
                if not triangle[0]["carved"]:
                    continue
                normal = outward_normal(*(corner["position"] for corner in triangle))
                for corner in triangle:
                    total = sums.setdefault(_position_key(corner["position"]), [0.0, 0.0, 0.0])
                    for axis in range(3):
                        total[axis] += normal[axis]
    return {key: normalized(total) for key, total in sums.items()}


def face_normal_fallback(triangle):
    return normalized(outward_normal(*(corner["position"] for corner in triangle)))


def pack_model(name, model, polygons, normals_by_position):
    detailed = DetailedModel()
    packed_polygons = []
    for triangles in polygons:
        packed = []
        for triangle in triangles:
            corners = []
            for corner in triangle:
                normal = corner["normal"]
                if normal is None and corner["carved"]:
                    normal = normals_by_position.get(
                        _position_key(corner["position"]), face_normal_fallback(triangle)
                    )
                elif normal is None:
                    # An original polygon without authored normals: its flat face.
                    normal = face_normal_fallback(triangle)
                corners.append(
                    detailed.corner(corner["position"], normal, corner["uv"], corner["color"])
                )
            # The game reverses corners before drawing, so store each triangle
            # reversed: it is then drawn in the original winding.
            packed.append(list(reversed(corners)))
        packed_polygons.append(packed)
    detailed.polygons = packed_polygons
    carved_flags = [
        POLYGON_CARVED if any(triangle[0]["carved"] for triangle in triangles) else 0
        for triangles in polygons
    ]
    if not detailed.fits_draw_buffers():
        return None, detailed

    source_positions = model_positions(model)
    output = bytearray(pack_name(name))
    output += struct.pack("<II", len(source_positions), len(model.get("polygons", [])))
    for position in source_positions:
        output += struct.pack("<3f", *position)
    mesh = bytearray(struct.pack("<I", len(detailed.positions)))
    for position in detailed.positions:
        mesh += struct.pack("<3f", *position)
    mesh += struct.pack("<I", len(detailed.normals))
    for normal in detailed.normals:
        mesh += struct.pack("<3f", *normal)
    for triangles, flags in zip(detailed.polygons, carved_flags):
        mesh += struct.pack("<II", len(triangles), flags)
        for triangle in triangles:
            for corner in triangle:
                mesh += struct.pack("<II5f", *corner)
    packed = zlib.compress(bytes(mesh), MESH_COMPRESSION_LEVEL)
    output += struct.pack("<II", len(packed), len(mesh))
    output += packed
    return bytes(output), detailed


def pack_name(name):
    encoded = name.encode("ascii")
    if len(encoded) >= NAME_BYTES:
        raise ValueError(f"Terrain node name too long for the sidecar: {name}")
    return encoded.ljust(NAME_BYTES, b"\0")


def build_sidecar(
    nodes, models, materials, textures, height_fields, out_depth, in_depth, target_edge
):
    """The sidecar bytes, carving statistics, models written and models left original.

    `height_fields` maps texture file names to HeightField; walls with any
    other texture stay as authored.
    """
    if not (math.isfinite(out_depth) and math.isfinite(in_depth) and math.isfinite(target_edge)):
        raise ValueError("out_depth, in_depth, and target_edge must be finite values.")
    if out_depth < 0 or in_depth < 0:
        raise ValueError("Carving depth must not be negative")
    if target_edge < 0.25:
        raise ValueError("Target edge length must be at least 0.25 m")
    terrain_nodes = [node for node in nodes if is_terrain_node(node, models)]
    for node in terrain_nodes:
        for vertex in models[node["model_index"]].get("vertices", []):
            if not (
                math.isfinite(vertex["x"])
                and math.isfinite(vertex["y"])
                and math.isfinite(vertex["z"])
            ):
                raise ValueError("Nonfinite coordinate detected.")
    carvable_names = {
        node["name"] for node in terrain_nodes if is_refinable_terrain_node(node, models)
    }

    def field_for(polygon):
        return height_fields.get(polygon_texture_name(polygon, materials, textures))

    # A model that does not fit the draw buffers once carved stays original,
    # which turns its walls into uncarved edges for its neighbours, so repeat
    # until the set of carved models stops shrinking.
    too_large_total = set()
    while True:
        pairs = [
            (models[node["model_index"]], node["name"] in carvable_names) for node in terrain_nodes
        ]
        edge_all_carved, push_sums = _wall_map(pairs, field_for)
        corner_by_key = {}
        for model, _ in pairs:
            for position in model_positions(model):
                corner_by_key[weld_key(position)] = position
        fade_edge_keys = {key for key, all_carved in edge_all_carved.items() if not all_carved}
        fade_segments = [(corner_by_key[key[0]], corner_by_key[key[1]]) for key in fade_edge_keys]
        carving = Carving(
            out_depth,
            in_depth,
            target_edge,
            FadeEdges(fade_segments),
            fade_edge_keys,
            push_sums,
        )
        statistics = carving.statistics

        carved = []
        for node in terrain_nodes:
            if node["name"] in carvable_names:
                model = models[node["model_index"]]
                carved.append((node, model, carve_model(model, True, carving, field_for)))
        normals_by_position = carved_normals([polygons for _, _, polygons in carved])

        packed = []
        too_large = set()
        for node, model, polygons in carved:
            has_carved_wall = any(
                triangle[0]["carved"] for triangles in polygons for triangle in triangles
            )
            if not has_carved_wall:
                # Nothing to carve: the original model already draws this.
                continue
            data, detailed = pack_model(node["name"], model, polygons, normals_by_position)
            statistics.largest_model_vertices = max(
                statistics.largest_model_vertices, len(detailed.positions)
            )
            if data is None:
                too_large.add(node["name"])
            else:
                packed.append(data)
        if not too_large:
            break
        too_large_total |= too_large
        carvable_names -= too_large

    output = bytearray(SIDECAR_MAGIC)
    output += struct.pack("<I", len(packed))
    for data in packed:
        output += data
    return bytes(output), statistics, len(packed), len(too_large_total)


def load_extraction(gamez_directory):
    """nodes, models, materials and textures from an unzbd gamez folder."""
    directory = Path(gamez_directory)

    def read(name):
        return json.loads((directory / name).read_text(encoding="utf-8"))

    return read("nodes.json"), read("models.json"), read("materials.json"), read("textures.json")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("gamez_directory", help="Folder with nodes.json and models.json from unzbd")
    parser.add_argument("output", help="Sidecar file to write (keep it outside Git)")
    parser.add_argument(
        "--height-dir",
        required=True,
        help="Folder of <texture>-height-master.png images; walls with these textures are carved",
    )
    parser.add_argument(
        "--out-depth",
        type=float,
        default=0.5,
        help="Furthest rock may stand out from the original wall, metres (default 0.5)",
    )
    parser.add_argument(
        "--in-depth",
        type=float,
        default=0.5,
        help="Deepest rock may recess into the original wall, metres (default 0.5)",
    )
    parser.add_argument(
        "--target-edge",
        type=float,
        default=DEFAULT_TARGET_EDGE,
        help=f"Longest edge of a carved triangle, metres (default {DEFAULT_TARGET_EDGE})",
    )
    parser.add_argument(
        "--operation",
        choices=sorted(OPERATION_TEXTURES),
        default=DEFAULT_OPERATION,
        help="Operation world whose natural rock textures are carved "
        f"(default {DEFAULT_OPERATION}); see OPERATION_TEXTURES",
    )
    parser.add_argument(
        "--texture",
        action="append",
        dest="textures",
        help="Texture name pattern to carve, repeatable; replaces the --operation list",
    )
    parser.add_argument(
        "--ledge-sharpness",
        type=float,
        default=DEFAULT_LEDGE_SHARPNESS,
        help="Turn gentle slopes into ledges with steep sides, 0 (off) to about 6 "
        f"(default {DEFAULT_LEDGE_SHARPNESS})",
    )
    parser.add_argument(
        "--relief-pixels",
        type=int,
        default=DEFAULT_RELIEF_PIXELS,
        help="Long side the height masters are shrunk to; 2 to 512 pixels (default 24)",
    )
    arguments = parser.parse_args(argv)
    nodes, models, materials, textures = load_extraction(arguments.gamez_directory)
    height_fields = load_height_fields(
        arguments.height_dir,
        [texture.get("name", "") for texture in textures],
        arguments.relief_pixels,
        carved_texture_patterns(arguments.operation, arguments.textures),
        arguments.ledge_sharpness,
    )
    data, statistics, written, left_original = build_sidecar(
        nodes,
        models,
        materials,
        textures,
        height_fields,
        arguments.out_depth,
        arguments.in_depth,
        arguments.target_edge,
    )
    Path(arguments.output).write_bytes(data)
    print(
        f"{len(height_fields)} textures with height masters; "
        f"{written} terrain models carved ({left_original} left original: too many vertices); "
        f"{statistics.wall_triangles_in} wall triangles -> {statistics.wall_triangles_out}, "
        f"{statistics.other_triangles} other triangles unchanged; "
        f"largest push {statistics.largest_push:.2f} m; "
        f"largest model {statistics.largest_model_vertices} vertices; {len(data) / 1e6:.1f} MB"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
