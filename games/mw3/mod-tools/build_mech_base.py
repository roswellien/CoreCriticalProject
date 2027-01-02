"""Replace placeholder base geometry from a converter's matching prepared LOD.

Retains the supplied native controller, controls and markers. Exports native
triangle polygons with RGB565 albedo sampled into full-RGB face materials.
The matching material table is written separately. This gives
HD-off geometry its own silhouette without introducing a stock texture alias.
Texture detail between vertices and tangent normals remain HD features.
Native complete-source admission and live HD-off validation are still required.
"""

import argparse
import copy
import json
import math
import struct
import sys
from collections import defaultdict
from pathlib import Path

import numpy as np

# Fixed shipped-layout imports: under `python -I -B` the script's directory is not on
# sys.path, so add this file's own directory explicitly. This works identically in
# the checkout and in the installed mod-tools bundle, without PYTHONPATH or the
# current directory. The frame helpers come from the shared mech_controller_io
# module, not from the muzzle-marker studio reader, so importing this builder never
# loads the studio's editor/pack dependencies.
MOD_TOOLS_DIR = Path(__file__).resolve().parent
if str(MOD_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(MOD_TOOLS_DIR))
from mech_base_simplify import allocate_triangles, simplify
from mech_controller_io import (
    controller_frame,
    local_frame,
    normalize_node_name,
    parent_index,
    read_json,
    reference_frames,
)

MAX_BYTES = 512 * 1024 * 1024
MAX_CORNERS = 1_000_000
# gmod_draw.h kModelVerts also bounds the legacy shadow path, even when HD
# replaces the exterior. Triangle-aligned corner chunks conservatively keep
# every native model under that 1024-vertex workspace after simplification.
NATIVE_CHUNK_CORNERS = 1023
# Read-only MW3 1.2 stock survey (triangles close/distance, native models):
# Orion 569/267 (17/13), Thor 482/285 (13/13), Mad Cat 498/312 (19/13),
# Annihilator 580/304 (19/13). 600/300 stays near these CPU/shadow costs.
LOD_TRIANGLES = (600, 300)
MIN_PART_TRIANGLES = 8
# A mech is measured in metres. This also leaves room for finite float32 bounds
# and squared lengths after transforms, well beyond any supported mech size.
MAX_MODEL_COORDINATE = 1_000_000.0


class Reader:
    def __init__(self, data, magic):
        if len(data) > MAX_BYTES or not data.startswith(magic):
            raise ValueError("Wrong prepared format or excessive size")
        self.data = memoryview(data)
        self.offset = len(magic)

    def take(self, count):
        end = self.offset + count
        if count < 0 or end > len(self.data):
            raise ValueError("Truncated prepared data")
        result = self.data[self.offset : end]
        self.offset = end
        return result

    def unpack(self, fmt):
        return struct.unpack(fmt, self.take(struct.calcsize(fmt)))

    def name(self):
        return bytes(self.take(32)).split(b"\0")[0].decode("ascii")

    def finish(self):
        if self.offset != len(self.data):
            raise ValueError("Trailing prepared data")


def texture_data(data):
    reader = Reader(data, b"BWTEX1\0\0")
    batches, count = reader.unpack("<II")
    if not 1 <= batches <= 256 or not 1 <= count <= 256:
        raise ValueError("Invalid texture counts")
    indices = reader.unpack(f"<{batches}I")
    images = []
    for _ in range(count):
        reader.name()
        width, height, _ = reader.unpack("<IIQ")
        if not 1 <= width <= 4096 or not 1 <= height <= 4096:
            raise ValueError("Invalid texture dimensions")
        images.append((width, height, reader.take(width * height * 2)))
    reader.finish()
    if any(index >= count for index in indices):
        raise ValueError("Invalid texture index")
    return [images[index] for index in indices]


def xyz(values):
    if any(not math.isfinite(value) or abs(value) > MAX_MODEL_COORDINATE for value in values):
        raise ValueError("Base coordinate exceeds the finite model size limit")
    return dict(zip("xyz", map(float, values), strict=True))


def palette_materials():
    # Index zero remains white for a supplied cockpit using that material.
    return [{"Colored": {"color": {"r": 255, "g": 255, "b": 255}, "alpha": 255}}]


def native_model(corners, materials=None):
    if materials is None:
        materials = palette_materials()
    # Reuse only opaque face colours. A table chained from another tool (the cockpit
    # converter appends after this one) may also hold Textured or translucent entries,
    # which an opaque face of the same RGB must not borrow.
    material_indices = {}
    for index, material in enumerate(materials):
        colored = material.get("Colored")
        if colored is not None and colored.get("alpha") == 255:
            rgb = tuple(colored["color"][c] for c in "rgb")
            material_indices[rgb] = index
    positions = np.array([position for position, _ in corners])
    low, high = positions.min(axis=0), positions.max(axis=0)
    # Native controls and vertices use float32. Micrometre quantization makes
    # shared triangle corners deterministic and keeps the loose JSON below the
    # native reader's 16 MiB text limit. Albedo samples remain per corner until
    # the polygon material is selected.
    unique, indices, lookup = [], [], {}
    for position in positions:
        key = tuple(round(float(value), 6) for value in position)
        if key not in lookup:
            lookup[key] = len(unique)
            unique.append(key)
        indices.append(lookup[key])
    polygons = []
    for start in range(0, len(corners), 3):
        colours = [colour for _, colour in corners[start : start + 3]]
        # Flat native polygons take albedo from their material, not vertex_colors.
        # Keep all 8 RGB bits instead of the former 51-step palette (3 * 51 = 153).
        rgb = tuple(round(sum(c[channel] for c in colours) / 3) for channel in "rgb")
        if rgb not in material_indices:
            material_indices[rgb] = len(materials)
            materials.append({"Colored": {"color": dict(zip("rgb", rgb)), "alpha": 255}})
        material = material_indices[rgb]
        polygons.append(
            {
                "flags": {},
                "priority": 0,
                "zone_set": [],
                "vertex_indices": indices[start : start + 3],
                "normal_indices": None,
                "vertex_colors": [{"r": 255, "g": 255, "b": 255} for _ in range(3)],
                "materials": [{"material_index": material, "uv_coords": None}],
                "vertex_indices_ptr": 1,
                "normal_indices_ptr": 0,
                "uvs_ptr": 0,
                "vertex_colors_ptr": 1,
                "matl_refs_ptr": 0,
                "materials_ptr": 0,
            }
        )
    return {
        "model_type": "Default",
        "facade_mode": "CylindricalY",
        "flags": {"lighting": True},
        "parent_count": 1,
        "vertices": [xyz(p) for p in unique],
        "normals": [],
        "morphs": [],
        "lights": [],
        "polygons": polygons,
        "texture_scroll": {"u": 0, "v": 0},
        "bbox_mid": xyz((low + high) / 2),
        "bbox_diag": float(np.linalg.norm(high - low) / 2),
        "polygons_ptr": 1,
        "vertices_ptr": 1,
        "normals_ptr": 0,
        "lights_ptr": 0,
        "morphs_ptr": 0,
        "material_refs_ptr": 0,
    }


def sample_colour(image, uv):
    width, height, pixels = image
    # A tiny negative float32 UV can round uv % 1 to exactly 1.0 in float64.
    x = int((uv[0] % 1) * width) % width
    y = int((uv[1] % 1) * height) % height
    (colour,) = struct.unpack_from("<H", pixels, (y * width + x) * 2)
    red, green, blue = (colour >> 11) & 31, (colour >> 5) & 63, colour & 31
    return np.array(
        ((red << 3) | (red >> 2), (green << 2) | (green >> 4), (blue << 3) | (blue >> 2)),
        dtype=float,
    )


def build_base(
    controller,
    mesh,
    textures,
    *,
    target_triangles=600,
    min_part_triangles=8,
    authored_base=False,
    materials=None,
    accept_closest=False,
    warnings=None,
):
    if warnings is None:
        warnings = []
    refs = reference_frames(mesh)
    images = texture_data(textures)
    reader = Reader(mesh, b"BWMESH4\0")
    batches, bone_count, ref_count, _ = reader.unpack("<4I")
    if not 1 <= batches <= 256 or batches != len(images):
        raise ValueError("Mismatched prepared batch counts")
    reader.take(40)  # Remaining bounds/normalization fields in the 64-byte BWMESH4 header.
    bones = []
    for _ in range(bone_count):
        reader.take(68)  # Bone name (32), owning control (32), parent index (4).
        rest = np.array(reader.unpack("<16d")).reshape(4, 4)
        if not np.isfinite(rest).all() or not np.array_equal(rest[3], [0, 0, 0, 1]):
            raise ValueError("Invalid bone rest matrix")
        bones.append(rest)
    reader.take(ref_count * 160)  # Reference: 32-byte node name + 16 float64 matrix values.
    result = copy.deepcopy(controller)
    nodes = result["nodes"]
    names = [normalize_node_name(node["name"]) for node in nodes]
    if len(set(names)) != len(names):
        raise ValueError("Controller node names must be unique")
    # A schema-valid child_indices: null means no children everywhere below.
    for node in nodes:
        if node.get("child_indices") is None:
            node["child_indices"] = []
    geometry = defaultdict(list)
    total = 0
    for batch in range(batches):
        owner, visibility = normalize_node_name(reader.name()), normalize_node_name(reader.name())
        bone, count, _ = reader.unpack("<III")
        total += count
        if not count or count % 3 or total > MAX_CORNERS or visibility not in names:
            raise ValueError("Invalid prepared geometry or missing visibility node")
        vertices = reader.take(count * 32)
        indices = reader.unpack(f"<{count}I") if bone == 0xFFFFFFFF else [bone] * count
        mount = names.index(visibility)
        control, frame = controller_frame(nodes, mount, refs)
        # The batch owner must be the visibility node's own nearest reference control,
        # not just any ancestor: the frame below is that control's.
        if normalize_node_name(control) != owner:
            raise ValueError(
                f"The prepared owner {owner!r} is not the owning reference control "
                f"{control!r} of visibility {visibility!r}"
            )
        to_local = np.linalg.inv(frame)
        batch_corners, uvs = [], []
        for i, index in enumerate(indices):
            if index >= len(bones):
                raise ValueError("Invalid prepared bone index")
            values = struct.unpack_from("<8f", vertices, i * 32)
            if not all(math.isfinite(value) for value in values):
                raise ValueError("Nonfinite prepared vertex")
            position = (to_local @ bones[index] @ [*values[:3], 1])[:3]
            if not np.isfinite(position).all() or np.max(np.abs(position)) > MAX_MODEL_COORDINATE:
                raise ValueError("Invalid base vertex coordinate or excessive model size")
            batch_corners.append(position)
            uvs.append(np.array(values[6:8]))
        for start in range(0, count, 3):
            triangle_uvs = uvs[start : start + 3]
            # Uniform barycentric lattice samples the face interior as well as
            # corners. Area-weighted paint then travels with QEM vertices.
            samples = [
                sample_colour(
                    images[batch],
                    (a * triangle_uvs[0] + b * triangle_uvs[1] + (4 - a - b) * triangle_uvs[2]) / 4,
                )
                for a in range(5)
                for b in range(5 - a)
            ]
            rgb = dict(zip("rgb", (round(value) for value in np.mean(samples, axis=0))))
            # BWMESH4's batch owner is the rigid native control. Decorative
            # source bones may differ per corner; their rest transforms were
            # baked above. Never collapse across this owner/visibility/material
            # boundary, including explicitly majority-owned seam triangles.
            key = (mount, owner, batch)
            geometry[key].extend((point, rgb) for point in batch_corners[start : start + 3])
    reader.finish()
    parts = sorted(geometry)
    counts = [len(geometry[key]) // 3 for key in parts]
    areas = []
    for key in parts:
        points = np.array([p for p, _ in geometry[key]]).reshape(-1, 3, 3)
        areas.append(
            float(
                np.linalg.norm(
                    np.cross(points[:, 1] - points[:, 0], points[:, 2] - points[:, 0]), axis=1
                ).sum()
            )
        )
    budgets = allocate_triangles(counts, areas, target_triangles, min_part_triangles,
                                 relax_minimum=True)
    if authored_base and sum(counts) > target_triangles:
        raise ValueError(
            "Authored base exceeds triangle budget; raise --target-triangles explicitly"
        )
    mounted = defaultdict(list)
    vanished = []
    for key, budget in zip(parts, budgets):
        corners = (
            geometry[key]
            if authored_base
            else simplify(
                geometry[key],
                budget,
                minimum=min(len(geometry[key]) // 3, min_part_triangles, budget),
                accept_closest=accept_closest,
            )
        )
        if geometry[key] and not corners:
            vanished.append(key)
        else:
            mounted[key[0]].extend(corners)
    for mount, owner, _batch in vanished:
        # A part whose triangles all vanished in the 0.1 mm weld is left out, unless
        # it was the only geometry of its control: then the control would silently
        # lose its whole model, which is refused with the part's name.
        if not any(key[1] == owner and key not in vanished for key in parts):
            raise ValueError(
                f"The part of control {owner!r} on {names[mount]!r} lost every triangle "
                "in the 0.1 mm weld; regenerate the conversion or author a base mesh."
            )
        warnings.append(
            f"The part of control {owner!r} on {names[mount]!r} lost every triangle in "
            "the 0.1 mm weld and was left out."
        )
    geometry = mounted
    if materials is None:
        materials = palette_materials()
    result["models"] = []
    for node in nodes:
        node["model_index"], node["index"] = -1, 0
    for mount, corners in sorted(geometry.items()):
        for offset in range(0, len(corners), NATIVE_CHUNK_CORNERS):
            target = mount
            if offset:
                child = copy.deepcopy(nodes[mount])
                label = f"{nodes[mount]['name']}_base{offset // NATIVE_CHUNK_CORNERS:03}"
                if len(label) > 35 or label.lower() in names:
                    raise ValueError("Native chunk node name is too long or already exists")
                child.update(name=label, parent_indices=[mount], child_indices=[])
                child["data"]["Object3d"]["transform"] = "Initial"
                child["data"]["Object3d"]["signs"] = 0
                target = len(nodes)
                nodes[mount]["child_indices"].append(target)
                nodes.append(child)
                names.append(label.lower())
            chunk = corners[offset : offset + NATIVE_CHUNK_CORNERS]
            geometry[target] = chunk
            nodes[target]["model_index"] = len(result["models"])
            nodes[target]["index"] = 1
            result["models"].append(native_model(chunk, materials))
            positions = np.array([p for p, _ in chunk])
            nodes[target]["model_bbox"] = {
                "a": xyz(positions.min(axis=0)),
                "b": xyz(positions.max(axis=0)),
            }
    # Bounds must describe the new geometry, including nested controls. Leaving
    # the placeholder boxes here would change hit/culling behaviour with HD off.
    # The traversal is iterative: a schema-valid 4096-node chain must not hit
    # Python's recursion limit.
    completed = {}
    for root in range(len(nodes)):
        if root in completed:
            continue
        active = set()
        stack = [(root, False)]
        while stack:
            index, expanded = stack.pop()
            if expanded:
                active.discard(index)
                points = [p for p, _ in geometry[index]]
                for child in nodes[index]["child_indices"]:
                    if type(child) is not int or not 0 <= child < len(nodes):
                        raise ValueError("Invalid controller child index")
                    if parent_index(nodes, child) != index:
                        raise ValueError("Invalid controller hierarchy")
                    transform = local_frame(nodes[child])
                    points.extend((transform @ [*p, 1])[:3] for p in completed[child])
                if points:
                    low, high = np.min(points, axis=0), np.max(points, axis=0)
                else:
                    low = high = np.zeros(3)
                box = {"a": xyz(low), "b": xyz(high)}
                nodes[index]["node_bbox"] = box
                nodes[index]["child_bbox"] = copy.deepcopy(box)
                completed[index] = (
                    [
                        np.array([x, y, z])
                        for x in (low[0], high[0])
                        for y in (low[1], high[1])
                        for z in (low[2], high[2])
                    ]
                    if points
                    else []
                )
            elif index not in completed:
                if index in active:
                    raise ValueError("Controller cycle")
                active.add(index)
                stack.append((index, True))
                for child in nodes[index]["child_indices"]:
                    if type(child) is not int or not 0 <= child < len(nodes):
                        raise ValueError("Invalid controller child index")
                    if child not in completed:
                        stack.append((child, False))
    result.pop("model_sha256", None)
    result.pop("material_usage", None)
    return result


def read(path, limit=MAX_BYTES):
    if path.stat().st_size > limit:
        raise ValueError(f"Input exceeds {limit} bytes")
    return path.read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("controller", "mesh", "textures", "output", "materials-output"):
        parser.add_argument("--" + flag, required=True, type=Path)
    parser.add_argument("--lod", type=int, choices=(0, 1), default=0)
    parser.add_argument(
        "--target-triangles", type=int, help="Total per-LOD budget (default 600/300)"
    )
    parser.add_argument("--min-part-triangles", type=int, default=MIN_PART_TRIANGLES)
    parser.add_argument(
        "--authored-base",
        action="store_true",
        help="Input is an authored low-poly LOD: validate budget, skip decimation",
    )
    parser.add_argument(
        "--materials-input",
        type=Path,
        help="Append to the close LOD's material table when exporting distance",
    )
    args = parser.parse_args()
    try:
        if (
            args.output.exists()
            or args.materials_output.exists()
            or args.output.resolve() == args.materials_output.resolve()
        ):
            raise ValueError("Output already exists")
        materials = (
            read_json(read(args.materials_input, 16 * 1024 * 1024))
            if args.materials_input
            else palette_materials()
        )
        if (
            not isinstance(materials, list)
            or not materials
            or len(materials) > MAX_CORNERS
            or any(
                set(m) != {"Colored"}
                or set(m["Colored"]) != {"color", "alpha"}
                or m["Colored"]["alpha"] != 255
                or set(m["Colored"]["color"]) != set("rgb")
                or any(
                    type(c) is not int or not 0 <= c <= 255 for c in m["Colored"]["color"].values()
                )
                for m in materials
            )
        ):
            raise ValueError("Materials input must be an opaque RGB face material table")
        result = build_base(
            read_json(read(args.controller, 16 * 1024 * 1024)),
            read(args.mesh),
            read(args.textures),
            target_triangles=(
                args.target_triangles
                if args.target_triangles is not None
                else LOD_TRIANGLES[args.lod]
            ),
            min_part_triangles=args.min_part_triangles,
            authored_base=args.authored_base,
            materials=materials,
        )
        encoded = json.dumps(result, allow_nan=False, separators=(",", ":")).encode("utf-8") + b"\n"
        if len(encoded) > 16 * 1024 * 1024:
            raise ValueError("Base JSON exceeds the native 16 MiB text limit")
        with args.output.open("xb") as stream:
            stream.write(encoded)
        with args.materials_output.open("x", encoding="utf-8") as stream:
            json.dump(materials, stream, separators=(",", ":"))
            stream.write("\n")
    except (
        ValueError,
        OSError,
        KeyError,
        TypeError,
        IndexError,
        struct.error,
        RecursionError,
    ) as error:
        parser.exit(1, f"Base export failed: {error}\n")


if __name__ == "__main__":
    main()
