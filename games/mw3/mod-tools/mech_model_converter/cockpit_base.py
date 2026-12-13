"""Generate a cockpit's native base: mech_<model>_hud.flt.json, its materials and images.

The base is what the game draws with HD off and what drives the HD cockpit's live parts with
HD on. Every node it needs is generated (docs/packs/mech-model-converter.md, Cockpit):

    <cage>
      grill                 cpit_effects_explosion's root; without it the def never runs
        dbase               static geometry (Colored faces sampled from the HD textures)
          cpit_ania|b|c     one textured quad per marked HD screen slot 0-2
        g1                  the glass pane (see-through Colored faces)
          crack01..03       textured quads with the pack's own crack picture
          hcrack01..03      empty: they read "shown" until their crack appears
          ding01..03        textured quads with the pack's own ding picture

Uses NumPy through build_mech_base and mech_base_simplify (mod tools folder), so the
cockpit command needs a source checkout; the bundled LOD converter never imports this.
"""

import copy
import math
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

from . import core
from .cockpit import GAME_DEFAULT_EYE, material_images, scene_corners, torso_transform
from .data import CockpitError, require_cockpit

MOD_TOOLS = Path(__file__).resolve().parents[1]
DEFAULT_TRIANGLES = {"generate": 200, "authored": 400}
# The glass pane's native alpha (0-255), the uniform alpha of its own picture. The HD
# cockpit draws its own fixed tint (opacity 0.13); stock cpit_window averages 18 and peaks
# at 145. This keeps the HD-off view through the canopy open while the pane still shows.
GLASS_ALPHA = 56
# Native draw/shadow workspace (gmod_draw.h kModelVerts = 1024): triangle-aligned chunks of
# 1023 corners keep each model under it, as build_mech_base.py does.
CHUNK_CORNERS = 1023
# A native texture name is copied with an unbounded strcpy into TextureEntry::name[20]
# (zimg_texture.cpp set_entry_name), so a generated image name holds at most 19 bytes.
MAX_NATIVE_IMAGE_NAME = 19
# Named-overlay zimg flags (gamez/zimage/zimg_library.h TexFlags). The 3D paths use an
# alpha plane only with kAlpha set (zimg_texture.cpp load_texture; zvid_ddd3d.cpp
# texture_rgba and read_full_precision_texture); kFullAlpha makes the reader load it.
ZIMG_RGB565 = 0x01
ZIMG_ALPHA = 0x02
ZIMG_FULL_ALPHA = 0x08
ZIMG_WITH_ALPHA = ZIMG_RGB565 | ZIMG_ALPHA | ZIMG_FULL_ALPHA

# The HD cockpit's decal layout, mirrored so HD-off cracks and dings sit where HD-on decals
# do: runtime/mw3-re/src/frontend/core_critical/prepared_cockpits.hpp (the fractions) and
# prepared_cockpits.cpp (kDecalSlotOffsets, decal_frame, decal_matrix). Slots 0-2 are
# cracks, 3-5 dings.
CRACK_DECAL_FRACTION = 0.4
DING_DECAL_FRACTION = 0.25
DECAL_PLACEMENT_FRACTION = 0.4
DECAL_SLOT_OFFSETS = (
    (-0.55, 0.30),
    (0.50, 0.20),
    (0.00, -0.40),
    (0.45, -0.30),
    (-0.45, -0.25),
    (0.10, 0.45),
)
COS_10_DEGREES = 0.98480775301220806
SCREEN_NODES = ("cpit_ania", "cpit_anib", "cpit_anic")
# Native polygon UVs with v down the picture, as the runtime's decal quad maps one
# (prepared_cockpits.cpp decal_quad: corner (x, y) gets uv (x, 1 - y)): bottom-left,
# bottom-right, top-right, top-left.
QUAD_UVS = ((0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0))
# The glass picture is one colour, so any UVs inside it do.
GLASS_UVS = ((0.0, 0.0), (1.0, 0.0), (0.0, 1.0))


def _mod_tools():
    if str(MOD_TOOLS) not in sys.path:
        sys.path.insert(0, str(MOD_TOOLS))
    import build_mech_base
    import mech_base_simplify

    return build_mech_base, mech_base_simplify


@dataclass
class NativeBase:
    tree: dict
    materials: list
    overlays: dict
    images: dict  # image name -> zimg bytes
    box: tuple  # (low, high) over every model vertex, torso space
    triangles: int
    first_material: int  # index of the first material this base appended


# ---------------------------------------------------------------------------------------
# Small vector helpers (plain lists; the base is tiny)
# ---------------------------------------------------------------------------------------


def _sub(a, b):
    return [a[i] - b[i] for i in range(3)]


def _dot(a, b):
    return sum(a[i] * b[i] for i in range(3))


def _cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def _length(a):
    return math.sqrt(_dot(a, a))


def _unit(a):
    length = _length(a)
    return [v / length for v in a]


def _xyz(values):
    return {"x": float(values[0]), "y": float(values[1]), "z": float(values[2])}


def _quantized(position):
    # Micrometres, as build_mech_base.native_model: deterministic and inside float32.
    return tuple(round(float(v), 6) + 0.0 for v in position)


# ---------------------------------------------------------------------------------------
# Native JSON records
# ---------------------------------------------------------------------------------------


def _node(name, parent, model_index=-1):
    box = {"a": _xyz((0, 0, 0)), "b": _xyz((0, 0, 0))}
    return {
        "name": name,
        "flags": {"active": True, "bbox_node": True, "tree_valid": True},
        "update_flags": 1,
        "zone_id": -1,
        "model_index": model_index,
        "area_partition": None,
        "virtual_partition": None,
        "parent_indices": [] if parent is None else [parent],
        "child_indices": [],
        "active_bbox": "Node",
        "node_bbox": copy.deepcopy(box),
        "model_bbox": copy.deepcopy(box),
        "child_bbox": copy.deepcopy(box),
        "field192": 0,
        "field196": 160,
        "field200": 0,
        "field204": 0,
        "data": {
            "Object3d": {
                "opacity": None,
                "color": None,
                "unk": 0.0,
                "signs": 0,
                # Stock cockpit nodes are all "Initial": vertices are in cockpit-root space,
                # the torso node's space, like the HD mesh.
                "transform": "Initial",
            }
        },
        "data_ptr": 1,
        "parent_array_ptr": 0,
        "child_array_ptr": 0,
        "index": 0,
    }


def _model(polygons):
    """A native model from [(corner positions, material index, uvs or None)] polygons."""
    vertices, lookup, records = [], {}, []
    for positions, material, uvs in polygons:
        indices = []
        for position in positions:
            key = _quantized(position)
            if key not in lookup:
                lookup[key] = len(vertices)
                vertices.append(key)
            indices.append(lookup[key])
        records.append(
            {
                "flags": {},
                "priority": 0,
                "zone_set": [],
                "vertex_indices": indices,
                "normal_indices": None,
                "vertex_colors": [{"r": 255, "g": 255, "b": 255} for _ in indices],
                "materials": [
                    {
                        "material_index": material,
                        "uv_coords": None
                        if uvs is None
                        else [{"u": float(u), "v": float(v)} for u, v in uvs],
                    }
                ],
                "vertex_indices_ptr": 1,
                "normal_indices_ptr": 0,
                "uvs_ptr": 0 if uvs is None else 1,
                "vertex_colors_ptr": 1,
                "matl_refs_ptr": 0,
                "materials_ptr": 0,
            }
        )
    low = [min(v[axis] for v in vertices) for axis in range(3)]
    high = [max(v[axis] for v in vertices) for axis in range(3)]
    return {
        "model_type": "Default",
        "facade_mode": "CylindricalY",
        "flags": {"lighting": True},
        "parent_count": 1,
        "vertices": [_xyz(v) for v in vertices],
        "normals": [],
        "morphs": [],
        "lights": [],
        "polygons": records,
        "texture_scroll": {"u": 0, "v": 0},
        "bbox_mid": _xyz([(low[a] + high[a]) / 2 for a in range(3)]),
        "bbox_diag": _length(_sub(high, low)) / 2,
        "polygons_ptr": 1,
        "vertices_ptr": 1,
        "normals_ptr": 0,
        "lights_ptr": 0,
        "morphs_ptr": 0,
        "material_refs_ptr": 0,
    }


def textured(name):
    """A Textured material record. The mechlib reader reads the texture name only when
    `ptr` is non-zero (cls_mechlib.cpp read_material); stock tables hold the original
    pointer there, so any non-zero value marks "a name follows"."""
    return {"Textured": {"texture_name": name, "ptr": 1}}


def zimg(width, height, rgb565, alpha=None):
    """A named-overlay zimg: flags 0x01 opaque, or 0x0b with an alpha plane (kAlpha set so
    the 3D paths use it). Rows run top to bottom."""
    flags = ZIMG_RGB565 if alpha is None else ZIMG_WITH_ALPHA
    data = struct.pack("<IHHIHH", flags, width, height, 0, 0, 0)
    data += struct.pack(f"<{width * height}H", *rgb565)
    if alpha is not None:
        data += bytes(alpha)
    return data


def _rgb565(red, green, blue):
    return ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)


# Crack ray directions from the impact corner into the picture, as whole-number vectors so
# the art needs only square roots (correctly rounded everywhere) and comes out
# byte-identical on every platform; atan2 and friends differ in their last digits.
CRACK_RAYS = ((-60, -14), (-62, -27), (-55, -38), (-45, -46), (-37, -56), (-26, -62), (-13, -60))


def crack_picture(size=64):
    """A quarter of a radial crack, impact in the bottom-right corner (the corner the decal
    path finds by its alpha), like the stock picture's layout. Formula-drawn.

    Thin, partly transparent rays and two broken rings. The rays fade in over the first few
    texels from the impact, so they don't merge into a solid patch there, and fade out
    toward the far edges. Away from the impact the picture is clear along every edge: the
    native texture wraps, so a line along one edge would also show along the opposite one.
    """
    colours, alpha = [], []
    impact = size - 1
    rays = []
    for dx, dy in CRACK_RAYS:
        length = math.sqrt(dx * dx + dy * dy)
        rays.append((dx / length, dy / length))
    for y in range(size):
        for x in range(size):
            px, py = x - impact, y - impact
            distance = math.sqrt(px * px + py * py)
            # Distance from the nearest ray line (texels), for points ahead of the impact.
            ray = min(abs(px * uy - py * ux) if px * ux + py * uy > 0 else size for ux, uy in rays)
            line = max(0.0, 1 - ray / 0.9)
            ring = min(abs(distance - size * 0.3), abs(distance - size * 0.62))
            if ray < size * 0.08:
                line = max(line, 0.6 * max(0.0, 1 - ring / 0.6))
            near = min(1.0, distance / 8)
            far = max(0.0, 1 - distance / (size * 1.4))
            edge = 1.0
            if distance > 12:
                edge = max(0.0, min(1.0, x / 3, y / 3, (impact - x) / 3, (impact - y) / 3))
            value = line * near * far * edge
            alpha.append(round(220 * value))
            colours.append(_rgb565(220, 226, 232) if value > 0 else 0)
    return size, size, colours, alpha


def ding_picture(size=32):
    """A centred impact mark fading to transparent at its edges. Formula-drawn, with only
    square roots, so it is byte-identical on every platform."""
    colours, alpha = [], []
    centre = (size - 1) / 2
    for y in range(size):
        for x in range(size):
            dx, dy = x - centre, y - centre
            distance = math.sqrt(dx * dx + dy * dy) / (size / 2)
            remaining = max(0.0, 1 - distance)
            value = remaining * math.sqrt(remaining)
            shade = round(90 + 120 * max(0.0, 1 - distance * 2))
            alpha.append(round(230 * value))
            colours.append(_rgb565(shade, shade, shade + 10) if value > 0 else 0)
    return size, size, colours, alpha


def glass_picture(colour, alpha=None):
    """The native glass pane's own picture: one colour with a uniform alpha plane.

    The native draw takes a face's transparency only from a texture's alpha (stock glass is
    the textured cpit_window, mean alpha 18 of 255): a Colored material's alpha is not used
    on the Core Critical geometry path (gmod_geometry.cpp copy_rigid_materials writes
    alpha 0xff), so a translucent Colored pane would not show as glass.
    """
    alpha = GLASS_ALPHA if alpha is None else alpha
    size = 8
    value = _rgb565(colour["r"], colour["g"], colour["b"])
    return size, size, [value] * (size * size), [alpha] * (size * size)


def _power_of_two(value):
    result = 8
    while result * 2 <= min(value, 64):
        result *= 2
    return result


def screen_picture(image):
    """The HD screen material's picture as the native screen's first frame: rows back to
    top-first (BWTEX1 stores them flipped), box-resampled to power-of-two sides 8-64."""
    from PIL import Image

    width, height, pixels = image
    rows = []
    for (value,) in struct.iter_unpack("<H", pixels):
        red, green, blue = (value >> 11) & 31, (value >> 5) & 63, value & 31
        rows.append(
            ((red << 3) | (red >> 2), (green << 2) | (green >> 4), (blue << 3) | (blue >> 2))
        )
    picture = Image.new("RGB", (width, height))
    picture.putdata(rows)
    picture = picture.transpose(Image.Transpose.FLIP_TOP_BOTTOM)
    size = (_power_of_two(width), _power_of_two(height))
    picture = picture.resize(size, Image.Resampling.BOX)
    colours = [_rgb565(*rgb) for rgb in picture.get_flattened_data()]
    return size[0], size[1], colours


# ---------------------------------------------------------------------------------------
# Geometry
# ---------------------------------------------------------------------------------------


def _area_weighted(corners):
    """(sum of triangle normals scaled by area, area-weighted centroid, total area)."""
    normal, centroid, total = [0.0, 0.0, 0.0], [0.0, 0.0, 0.0], 0.0
    for start in range(0, len(corners), 3):
        a, b, c = (corners[start + k][0] for k in range(3))
        cross = _cross(_sub(b, a), _sub(c, a))
        area = _length(cross) / 2
        normal = [normal[i] + cross[i] / 2 for i in range(3)]
        centroid = [centroid[i] + area * (a[i] + b[i] + c[i]) / 3 for i in range(3)]
        total += area
    if total > 0:
        centroid = [v / total for v in centroid]
    else:
        count = len(corners)
        centroid = [sum(c[0][i] for c in corners) / count for i in range(3)]
    return normal, centroid, total


def _frame_axes(normal):
    """Right and up for a quad facing along `normal`, as the runtime's decal frame picks
    them: root +Y is up unless the normal is within 10 degrees of it."""
    up_reference = [0.0, 0.0, 1.0] if abs(normal[1]) > COS_10_DEGREES else [0.0, 1.0, 0.0]
    right = _unit(_cross(up_reference, normal))
    return right, _cross(normal, right)


def _quad(centre, right, up, half_width, half_height):
    """Counter-clockwise seen from the side the normal (right x up) faces."""
    return [
        [
            centre[i] + sign_right * half_width * right[i] + sign_up * half_height * up[i]
            for i in range(3)
        ]
        for sign_right, sign_up in ((-1, -1), (1, -1), (1, 1), (-1, 1))
    ]


def decal_quads(glass_corners, eye):
    """The six crack/ding quads (slots 0-2 cracks, 3-5 dings) on the glass, facing the eye.

    Mirrors decal_frame and decal_matrix (prepared_cockpits.cpp). Refuses the layouts the
    runtime would skip: the eye on the glass centroid, or glass seen edge-on.
    """
    _, centroid, _ = _area_weighted(glass_corners)
    toward_eye = _sub(eye, centroid)
    distance = _length(toward_eye)
    require_cockpit(
        distance > 1e-5,
        "cockpit glass",
        "cockpit-geometry-invalid",
        "the eye sits on the glass centroid; no crack or ding can face it",
    )
    normal = [v / distance for v in toward_eye]
    right, up = _frame_axes(normal)
    along_right = [_dot(_sub(c[0], centroid), right) for c in glass_corners]
    along_up = [_dot(_sub(c[0], centroid), up) for c in glass_corners]
    extent = min(
        max(along_right + [0.0]) - min(along_right + [0.0]),
        max(along_up + [0.0]) - min(along_up + [0.0]),
    )
    require_cockpit(
        DING_DECAL_FRACTION * extent > 1e-4,
        "cockpit glass",
        "cockpit-geometry-invalid",
        "the glass has no extent across the eye's view (seen edge-on)",
    )
    quads = []
    for slot, (offset_right, offset_up) in enumerate(DECAL_SLOT_OFFSETS):
        size = (CRACK_DECAL_FRACTION if slot < 3 else DING_DECAL_FRACTION) * extent
        lift = 0.02 * size + 0.002
        placement = DECAL_PLACEMENT_FRACTION * extent
        centre = [
            centroid[i]
            + normal[i] * lift
            + (right[i] * offset_right + up[i] * offset_up) * placement
            for i in range(3)
        ]
        quads.append(_quad(centre, right, up, size / 2, size / 2))
    return quads


def screen_quad(corners, eye, label):
    """The smallest rectangle over a screen's HD triangles, in their plane, facing the eye."""
    normal, centroid, _ = _area_weighted(corners)
    if _length(normal) < 1e-9:
        # A closed bezel sums to no normal: face the eye instead.
        normal = _sub(eye, centroid)
    require_cockpit(
        _length(normal) > 1e-9,
        f"cockpit material {label}",
        "cockpit-geometry-invalid",
        "the screen has no facing direction",
    )
    normal = _unit(normal)
    if _dot(normal, _sub(eye, centroid)) < 0:
        normal = [-v for v in normal]
    right, up = _frame_axes(normal)
    along_right = [_dot(_sub(c[0], centroid), right) for c in corners]
    along_up = [_dot(_sub(c[0], centroid), up) for c in corners]
    middle_right = (max(along_right) + min(along_right)) / 2
    middle_up = (max(along_up) + min(along_up)) / 2
    centre = [
        centroid[i] + right[i] * middle_right + up[i] * middle_up + normal[i] * 0.002
        for i in range(3)
    ]
    half_width = (max(along_right) - min(along_right)) / 2
    half_height = (max(along_up) - min(along_up)) / 2
    require_cockpit(
        half_width > 1e-6 and half_height > 1e-6,
        f"cockpit material {label}",
        "cockpit-geometry-invalid",
        "the screen has no area facing the eye",
    )
    return _quad(centre, right, up, half_width, half_height)


def _sampled(corners, image, build_mech_base):
    """Per-triangle face colour, sampled like build_mech_base (15-point lattice)."""
    import numpy as np

    result = []
    for start in range(0, len(corners), 3):
        uvs = [np.array(corners[start + k][2]) for k in range(3)]
        samples = [
            build_mech_base.sample_colour(
                image, (a * uvs[0] + b * uvs[1] + (4 - a - b) * uvs[2]) / 4
            )
            for a in range(5)
            for b in range(5 - a)
        ]
        rgb = dict(zip("rgb", (round(v) for v in np.mean(samples, axis=0))))
        result.extend((np.array(corners[start + k][0], dtype=float), rgb) for k in range(3))
    return result


def _average_colour(image):
    width, height, pixels = image
    total = [0, 0, 0]
    for (value,) in struct.iter_unpack("<H", pixels):
        red, green, blue = (value >> 11) & 31, (value >> 5) & 63, value & 31
        total[0] += (red << 3) | (red >> 2)
        total[1] += (green << 2) | (green >> 4)
        total[2] += (blue << 3) | (blue >> 2)
    count = width * height
    return {channel: round(value / count) for channel, value in zip("rgb", total)}


# ---------------------------------------------------------------------------------------
# Inputs
# ---------------------------------------------------------------------------------------


def check_materials_input(materials):
    """A native material table: Colored {color r/g/b 0-255, alpha 0-255} or Textured
    {texture_name, ptr} entries, the shapes mechlib_materials_from_json reads."""
    invalid = "cockpit-base-invalid"
    require_cockpit(
        isinstance(materials, list) and 0 < len(materials) <= 60000,
        "--materials-input",
        invalid,
        "expected a non-empty native material table",
    )
    for index, entry in enumerate(materials):
        where = f"--materials-input entry {index}"
        require_cockpit(
            isinstance(entry, dict) and len(entry) == 1, where, invalid, "not Colored or Textured"
        )
        if "Colored" in entry:
            colored = entry["Colored"]
            require_cockpit(
                isinstance(colored, dict)
                and colored.keys() == {"color", "alpha"}
                and isinstance(colored["color"], dict)
                and colored["color"].keys() == set("rgb")
                and all(type(v) is int and 0 <= v <= 255 for v in colored["color"].values())
                and type(colored["alpha"]) is int
                and 0 <= colored["alpha"] <= 255,
                where,
                invalid,
                "Colored needs color r, g, b and alpha 0-255",
            )
        else:
            record = entry.get("Textured")
            require_cockpit(
                isinstance(record, dict)
                and isinstance(record.get("texture_name"), str)
                and type(record.get("ptr")) is int,
                where,
                invalid,
                "not Colored or Textured",
            )
            # The game reads a Textured name only after a non-zero ptr; with 0 the name is
            # read as the next material and the whole table is dropped.
            require_cockpit(
                record["ptr"] != 0,
                where,
                invalid,
                "Textured ptr must be non-zero, or the game cannot read the table",
            )


def check_overlays_input(overlays):
    invalid = "cockpit-base-invalid"
    require_cockpit(
        isinstance(overlays, dict)
        and type(overlays.get("version")) is int
        and overlays["version"] == 1
        and isinstance(overlays.get("images", []), list)
        and isinstance(overlays.get("sounds", []), list)
        and all(isinstance(entry, dict) for entry in overlays.get("images", []))
        and all(isinstance(entry, dict) for entry in overlays.get("sounds", [])),
        "--overlays-input",
        invalid,
        "expected a named-overlays version 1 object with object entries",
    )


# ---------------------------------------------------------------------------------------
# The base
# ---------------------------------------------------------------------------------------


def native_base(
    project,
    hd,
    base_dir,
    *,
    materials,
    overlays=None,
    base_scene=None,
    glb=None,
    base_glb=None,
    budget=None,
):
    """Build the native base for `generate` or `authored` mode from the converted HD cockpit.

    `glb` is the HD cockpit's GLB and `base_glb` an authored base's own GLB, for materials
    that take their colour from the source (source_base_color).
    """
    build_mech_base, simplify_module = _mod_tools()
    from .cockpit import format_eye

    cockpit = project["cockpit"]
    model = project["model"]
    mode = cockpit["base"]["mode"]
    target = cockpit["base"].get("target_triangles", DEFAULT_TRIANGLES[mode])
    roles = core.cockpit_roles(cockpit)
    check_materials_input(materials)
    materials = copy.deepcopy(materials)
    first_material = len(materials)
    overlays = (
        copy.deepcopy(overlays)
        if overlays is not None
        else {"version": 1, "sounds": [], "images": []}
    )
    check_overlays_input(overlays)
    overlays.setdefault("images", [])
    _, eye = format_eye(hd.eye)
    eye = list(eye)

    # Which triangles go where: role-less materials to dbase, glass to g1.
    if mode == "authored":
        transform = torso_transform(project)
        source = scene_corners(
            base_scene, cockpit["base"], cockpit["materials"], transform, "cockpit.base", budget
        )
        for label in source:
            require_cockpit(
                roles.get(label) in (None, "glass"),
                f"cockpit.base material {label}",
                "cockpit-base-invalid",
                "screens and damage pieces are generated; leave them out of the base",
            )
        triangles = sum(len(c) for c in source.values()) // 3
        require_cockpit(
            triangles <= target,
            "cockpit.base",
            "cockpit-base-budget",
            f"{triangles} triangles, at most {target}",
        )
    else:
        source = {
            label: c for label, c in hd.triangles.items() if roles.get(label) in (None, "glass")
        }
    labels = sorted(source, key=lambda label: core.cockpit_output_name(cockpit, label))
    colour_source = base_glb if base_glb is not None else glb
    images = (
        material_images(cockpit["materials"], labels, base_dir, colour_source, budget)
        if labels
        else {}
    )
    parts = {label: _sampled(source[label], images[label], build_mech_base) for label in labels}
    if mode == "generate" and labels:
        counts = [len(parts[label]) // 3 for label in labels]
        areas = [_area_weighted(source[label])[2] for label in labels]
        try:
            budgets = simplify_module.allocate_triangles(counts, areas, target, 4)
            parts = {
                label: simplify_module.simplify(
                    parts[label], share, minimum=min(len(parts[label]) // 3, 4)
                )
                for label, share in zip(labels, budgets)
            }
        except ValueError as error:
            smallest = sum(min(count, 4) for count in counts)
            raise CockpitError(
                "cockpit.base",
                "cockpit-base-budget",
                f"{len(labels)} parts need at least {smallest} triangles: {error}",
            ) from error

    tree_nodes = [_node(core.cockpit_cage(project), None), _node("grill", 0)]
    models = []
    tree_nodes[0]["child_indices"] = [1]

    def add(name, parent, polygons=None):
        index = len(tree_nodes)
        tree_nodes.append(_node(name, parent))
        tree_nodes[parent]["child_indices"].append(index)
        if polygons:
            attach(index, polygons)
        return index

    def attach(index, polygons):
        tree_nodes[index]["model_index"] = len(models)
        tree_nodes[index]["index"] = 1
        models.append(_model(polygons))

    def attach_chunks(index, polygons):
        """Triangles [(corner positions, material, uvs or None)] in chunks of at most 1023
        corners."""
        for chunk_number, start in enumerate(range(0, len(polygons), CHUNK_CORNERS // 3)):
            chunk = polygons[start : start + CHUNK_CORNERS // 3]
            if chunk_number == 0:
                attach(index, chunk)
            else:
                add(f"{tree_nodes[index]['name']}_base{chunk_number:03}", index, chunk)

    dbase = add("dbase", 1)
    glass_node = add("g1", 1)
    # dbase faces: opaque Colored materials, reused by RGB (build_mech_base.native_model).
    static = []
    for label in labels:
        # A part of only slivers can collapse to nothing in the decimator; it adds no faces.
        if roles.get(label) is None and parts[label]:
            dbase_model = build_mech_base.native_model(parts[label], materials)
            vertices = dbase_model["vertices"]
            for polygon in dbase_model["polygons"]:
                positions = [[vertices[i][a] for a in "xyz"] for i in polygon["vertex_indices"]]
                static.append((positions, polygon["materials"][0]["material_index"], None))
    if static:
        attach_chunks(dbase, static)
    # The glass pane: a Textured material per glass material with its own see-through
    # picture (glass_picture), named <model>_g<n>.
    glass = []
    zimgs = {}
    glass_labels = [label for label in labels if roles.get(label) == "glass"]
    for number, label in enumerate(glass_labels):
        name = f"{model}_g{number}"
        width, height, colours, alpha = glass_picture(_average_colour(images[label]))
        zimgs[name] = zimg(width, height, colours, alpha)
        materials.append(textured(name))
        material = len(materials) - 1
        corners = parts[label]
        for start in range(0, len(corners), 3):
            positions = [list(corners[start + k][0]) for k in range(3)]
            glass.append((positions, material, GLASS_UVS))
    require_cockpit(
        glass, "cockpit.base", "cockpit-base-invalid", "the base has no glass triangles"
    )
    attach_chunks(glass_node, glass)

    # Crack and ding quads in the HD decal layout, on the HD glass.
    hd_glass = [c for label in cockpit["glass"] for c in hd.triangles[label]]
    quads = decal_quads(hd_glass, eye)
    picture_names = {"crack": f"{model}_ck", "ding": f"{model}_dg"}
    picture_materials = {}
    for kind, picture in (("crack", crack_picture()), ("ding", ding_picture())):
        name = picture_names[kind]
        width, height, colours, alpha = picture
        zimgs[name] = zimg(width, height, colours, alpha)
        materials.append(textured(name))
        picture_materials[kind] = len(materials) - 1
    for slot in range(3):
        add(
            f"crack{slot + 1:02}", glass_node, [(quads[slot], picture_materials["crack"], QUAD_UVS)]
        )
    for slot in range(3):
        add(f"hcrack{slot + 1:02}", glass_node)
    for slot in range(3):
        add(
            f"ding{slot + 1:02}",
            glass_node,
            [(quads[slot + 3], picture_materials["ding"], QUAD_UVS)],
        )

    # One quad per marked HD screen slot 0-2, each with its own material record: the
    # launch script's cycle mutates that record (gmod_matl.cpp cycle_create).
    screens = sorted(
        (s for s in cockpit.get("screens", []) if s["slot"] < 3), key=lambda s: s["slot"]
    )
    if screens:
        screen_images = material_images(
            cockpit["materials"], [s["material"] for s in screens], base_dir, glb, budget
        )
    for screen in screens:
        label, slot = screen["material"], screen["slot"]
        name = f"{model}_s{slot}"
        width, height, colours = screen_picture(screen_images[label])
        zimgs[name] = zimg(width, height, colours)
        materials.append(textured(name))
        quad = screen_quad(hd.triangles[label], eye, label)
        add(SCREEN_NODES[slot], dbase, [(quad, len(materials) - 1, QUAD_UVS)])

    for name in zimgs:
        require_cockpit(
            not any(str(entry.get("name", "")).lower() == name for entry in overlays["images"]),
            "--overlays-input",
            "cockpit-base-invalid",
            f"already names an image {name}",
        )
        overlays["images"].append({"name": name, "file": f"images/{name}.zimg"})
    tree = {"nodes": tree_nodes, "models": models}
    apply_box_flags(tree)
    box = _bounds(tree)
    triangles = sum(len(p["vertex_indices"]) - 2 for m in models for p in m["polygons"])
    return NativeBase(tree, materials, overlays, zimgs, box, triangles, first_material)


def box_flags(tree, index):
    """The bounding-box flags node `index` needs: (bbox_model, bbox_child, bbox_node).

    The native tree keeps a node's box only through these flags: node_bound_box
    (gamez/zclass/class.cpp) rebuilds a changed node's box from its model box when
    bbox_model is set and from its children's boxes when bbox_child is set, and clears
    bbox_node when neither is; render_object3d (camera.cpp) then skips a node without
    bbox_node. Stock trees set bbox_model exactly on nodes with a model, bbox_child on
    nodes with a boxed child and bbox_node on either.
    """
    nodes, models = tree["nodes"], tree["models"]
    node = nodes[index]
    model_index = node["model_index"]
    has_model = (
        model_index is not None and model_index >= 0 and bool(models[model_index]["vertices"])
    )
    has_child_box = any(box_flags(tree, child)[2] for child in node["child_indices"])
    return has_model, has_child_box, has_model or has_child_box


def apply_box_flags(tree):
    """Set every node's bbox flags from its model and children (box_flags)."""
    for index, node in enumerate(tree["nodes"]):
        flags = {key: value for key, value in node["flags"].items() if value}
        for key in ("bbox_model", "bbox_child", "bbox_node"):
            flags.pop(key, None)
        for key, wanted in zip(("bbox_model", "bbox_child", "bbox_node"), box_flags(tree, index)):
            if wanted:
                flags[key] = True
        node["flags"] = dict(sorted(flags.items()))


def _bounds(tree):
    """Rebuild every node's boxes (identity transforms) and return the whole tree's box."""
    nodes, models = tree["nodes"], tree["models"]

    def points(index):
        found = []
        if nodes[index]["model_index"] >= 0:
            model = models[nodes[index]["model_index"]]
            own = [[v["x"], v["y"], v["z"]] for v in model["vertices"]]
            if own:
                low = [min(p[a] for p in own) for a in range(3)]
                high = [max(p[a] for p in own) for a in range(3)]
                nodes[index]["model_bbox"] = {"a": _xyz(low), "b": _xyz(high)}
            found.extend(own)
        for child in nodes[index]["child_indices"]:
            found.extend(points(child))
        if found:
            low = [min(p[a] for p in found) for a in range(3)]
            high = [max(p[a] for p in found) for a in range(3)]
        else:
            low = high = [0.0, 0.0, 0.0]
        nodes[index]["node_bbox"] = {"a": _xyz(low), "b": _xyz(high)}
        nodes[index]["child_bbox"] = {"a": _xyz(low), "b": _xyz(high)}
        return found

    every = points(0)
    low = tuple(min(p[a] for p in every) for a in range(3))
    high = tuple(max(p[a] for p in every) for a in range(3))
    return low, high


# ---------------------------------------------------------------------------------------
# Self-check and eye pre-check
# ---------------------------------------------------------------------------------------


def _fail(condition, message):
    require_cockpit(condition, "self-check", "cockpit-self-check", message)


def check_base(tree, materials, images, marks, model, cage, first_material=0):
    """The written base against what the game needs (docs/packs/mech-model-converter.md).

    Includes the damage cross-check: every marks damage piece has its native node, active
    up to the root (gmod_cockpit.cpp active_up_to).
    """
    nodes, models = tree["nodes"], tree["models"]
    names = [node["name"] for node in nodes]
    _fail(len(set(n.lower() for n in names)) == len(names), "node names are not unique")
    _fail(names[0] == cage and not nodes[0]["parent_indices"], f"the root is not {cage}")

    def parent(index):
        indices = nodes[index]["parent_indices"]
        return indices[0] if indices else None

    def index_of(name):
        _fail(name in names, f"missing node {name}")
        return names.index(name)

    _fail(parent(index_of("grill")) == 0, "grill is not a child of the cage")
    for name in ("dbase", "g1"):
        _fail(names[parent(index_of(name))] == "grill", f"{name} is not under grill")
    for piece in core.COCKPIT_PIECES:
        _fail(names[parent(index_of(piece))] == "g1", f"{piece} is not under g1")
    used = {}
    for index, node in enumerate(nodes):
        if node["model_index"] is None or node["model_index"] < 0:
            continue
        model_record = models[node["model_index"]]
        _fail(len(model_record["vertices"]) <= 1024, f"{node['name']} has over 1,024 vertices")
        for polygon in model_record["polygons"]:
            material = polygon["materials"][0]["material_index"]
            _fail(
                0 <= material < len(materials), f"{node['name']} uses missing material {material}"
            )
            used.setdefault(material, []).append(index)
            if "Textured" in materials[material]:
                uvs = polygon["materials"][0]["uv_coords"]
                _fail(
                    isinstance(uvs, list)
                    and len(uvs) == len(polygon["vertex_indices"])
                    and polygon["uvs_ptr"] != 0,
                    f"{node['name']} has a textured polygon without UVs",
                )

    def first_textured(name):
        node = nodes[index_of(name)]
        _fail(node["model_index"] is not None and node["model_index"] >= 0, f"{name} has no model")
        material = models[node["model_index"]]["polygons"][0]["materials"][0]["material_index"]
        _fail("Textured" in materials[material], f"{name}'s first material is not Textured")
        return material

    for piece in core.COCKPIT_PIECES:
        if not piece.startswith("hcrack"):
            first_textured(piece)
    for screen in SCREEN_NODES:
        if screen in names:
            material = first_textured(screen)
            _fail(
                used[material] == [index_of(screen)]
                and len([p for p in models[nodes[index_of(screen)]["model_index"]]["polygons"]])
                == 1,
                f"screen node {screen} shares material {material}",
            )
    for material in materials[first_material:]:
        if "Textured" not in material:
            continue
        name = material["Textured"]["texture_name"]
        _fail(
            name.startswith(f"{model}_") and len(name) <= MAX_NATIVE_IMAGE_NAME,
            f"image name {name} must start with {model}_ and hold at most 19 bytes",
        )
        _fail(material["Textured"]["ptr"] != 0, f"material for {name} has ptr 0")
        _fail(name in images, f"image {name} was not written")
        data = images[name]
        flags, width, height, _aux, palette, stretch = struct.unpack_from("<IHHIHH", data)
        screen = name[len(model) + 1 :].startswith("s")
        expected_flags = ZIMG_RGB565 if screen else ZIMG_WITH_ALPHA
        _fail(flags == expected_flags, f"image {name} has zimg flags {flags}")
        size = 16 + width * height * 2 + (width * height if flags & ZIMG_FULL_ALPHA else 0)
        _fail(
            palette == 0
            and stretch == 0
            and 1 <= width <= 1024
            and 1 <= height <= 1024
            and len(data) == size,
            f"image {name} is not a valid zimg",
        )
    for index, node in enumerate(nodes):
        wanted = box_flags(tree, index)
        have = tuple(
            bool(node["flags"].get(key)) for key in ("bbox_model", "bbox_child", "bbox_node")
        )
        _fail(have == wanted, f"{node['name']} has the wrong bbox flags (the node would not draw)")
    for entry in marks.get("damage", []):
        index = index_of(entry["piece"])
        # As gmod_cockpit.cpp active_up_to: every node up to the root must be active,
        # and the chain must reach the root within 64 steps.
        for _ in range(64):
            _fail(
                nodes[index]["flags"].get("active", False),
                f"damage piece {entry['piece']} is hidden at load",
            )
            if index == 0:
                break
            index = parent(index)
            _fail(index is not None, f"damage piece {entry['piece']} does not reach the root")
        else:
            _fail(False, f"damage piece {entry['piece']} does not reach the root")


def eye_precheck(box, eye_texts, eye_values):
    """Admission's eye rule (mech_source.cpp cockpit_eye) against the written base."""
    require_cockpit(
        all(math.isfinite(v) for v in eye_values),
        "cockpit eye",
        "cockpit-eye-outside",
        "the eye is not finite",
    )
    require_cockpit(
        tuple(eye_values) != GAME_DEFAULT_EYE,
        "cockpit eye",
        "cockpit-eye-default",
        f"({' '.join(eye_texts)}) is the game default; move cockpit_eye",
    )
    low, high = box
    margin = 0.25
    inside = all(low[axis] - margin <= eye_values[axis] <= high[axis] + margin for axis in range(3))
    shown = ", ".join(f"{low[a]:.3g}..{high[a]:.3g}" for a in range(3))
    require_cockpit(
        inside,
        "cockpit eye",
        "cockpit-eye-outside",
        f"({' '.join(eye_texts)}) is outside the base box ({shown}) grown by 0.25",
    )
