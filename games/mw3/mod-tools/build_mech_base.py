"""Replace placeholder base geometry from a converter's matching prepared LOD.

Retains the supplied native controller, controls and markers. Exports native
triangle polygons with RGB565 albedo sampled into a fixed native colour palette.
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
from itertools import product
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).with_name("muzzle-marker-studio")))
from build_firepoint_pack import (
    controller_frame,
    local_frame,
    parent_index,
    read_json,
    reference_frames,
)

MAX_BYTES = 512 * 1024 * 1024
MAX_CORNERS = 1_000_000
# gmod_draw.h kModelVerts also bounds the legacy shadow path, even when HD
# replaces the exterior. Triangle-aligned corner chunks conservatively keep
# every native model under that 1024-vertex workspace without decimation.
NATIVE_CHUNK_CORNERS = 1023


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
    return dict(zip("xyz", map(float, values), strict=True))


def palette_materials():
    # A bounded shared palette avoids thousands of native materials and works
    # with the legacy flat-colour path, which ignores per-corner albedo colours.
    # Index zero remains white for a supplied cockpit using that material.
    colours = [(255, 255, 255), *product(range(0, 256, 51), repeat=3)]
    return [{"Colored": {"color": dict(zip("rgb", colour)), "alpha": 255}} for colour in colours]


def native_model(corners):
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
        levels = [
            max(0, min(5, round(sum(c[channel] for c in colours) / 153))) for channel in "rgb"
        ]
        material = 1 + levels[0] * 36 + levels[1] * 6 + levels[2]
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


def build_base(controller, mesh, textures):
    refs = reference_frames(mesh)
    images = texture_data(textures)
    reader = Reader(mesh, b"BWMESH4\0")
    batches, bone_count, ref_count, _ = reader.unpack("<4I")
    if not 1 <= batches <= 256 or batches != len(images):
        raise ValueError("Mismatched prepared batch counts")
    reader.take(40)
    bones = []
    for _ in range(bone_count):
        reader.take(68)
        rest = np.array(reader.unpack("<16d")).reshape(4, 4)
        if not np.isfinite(rest).all() or not np.array_equal(rest[3], [0, 0, 0, 1]):
            raise ValueError("Invalid bone rest matrix")
        bones.append(rest)
    reader.take(ref_count * 160)
    result = copy.deepcopy(controller)
    nodes = result["nodes"]
    names = [node["name"].strip().lower() for node in nodes]
    if len(set(names)) != len(names):
        raise ValueError("Controller node names must be unique")
    geometry = defaultdict(list)
    total = 0
    for batch in range(batches):
        owner, visibility = reader.name(), reader.name()
        bone, count, _ = reader.unpack("<III")
        total += count
        if not count or count % 3 or total > MAX_CORNERS or visibility not in names:
            raise ValueError("Invalid prepared geometry or missing visibility node")
        vertices = reader.take(count * 32)
        indices = reader.unpack(f"<{count}I") if bone == 0xFFFFFFFF else [bone] * count
        mount = names.index(visibility)
        _, frame = controller_frame(nodes, mount, refs)
        ancestors, cursor = set(), mount
        while cursor is not None and cursor not in ancestors:
            ancestors.add(cursor)
            cursor = parent_index(nodes, cursor)
        if owner not in {names[i] for i in ancestors}:
            raise ValueError("Visibility does not belong to the prepared owner")
        to_local = np.linalg.inv(frame)
        width, height, pixels = images[batch]
        for i, index in enumerate(indices):
            if index >= len(bones):
                raise ValueError("Invalid prepared bone index")
            values = struct.unpack_from("<8f", vertices, i * 32)
            if not all(math.isfinite(value) for value in values):
                raise ValueError("Nonfinite prepared vertex")
            position = (to_local @ bones[index] @ [*values[:3], 1])[:3]
            if not np.isfinite(position).all():
                raise ValueError("Invalid base vertex")
            x, y = int((values[6] % 1) * width), int((values[7] % 1) * height)
            (colour,) = struct.unpack_from("<H", pixels, (y * width + x) * 2)
            red, green, blue = (colour >> 11) & 31, (colour >> 5) & 63, colour & 31
            rgb = {
                "r": (red << 3) | (red >> 2),
                "g": (green << 2) | (green >> 4),
                "b": (blue << 3) | (blue >> 2),
            }
            geometry[mount].append((position, rgb))
    reader.finish()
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
            result["models"].append(native_model(chunk))
            positions = np.array([p for p, _ in chunk])
            nodes[target]["model_bbox"] = {
                "a": xyz(positions.min(axis=0)),
                "b": xyz(positions.max(axis=0)),
            }
    # Bounds must describe the new geometry, including nested controls. Leaving
    # the placeholder boxes here would change hit/culling behaviour with HD off.
    active = set()
    completed = {}

    def bounds(index):
        if index in active:
            raise ValueError("Controller cycle")
        if index in completed:
            return completed[index]
        active.add(index)
        points = [p for p, _ in geometry[index]]
        for child in nodes[index]["child_indices"]:
            if parent_index(nodes, child) != index:
                raise ValueError("Invalid controller hierarchy")
            child_points = bounds(child)
            transform = local_frame(nodes[child])
            points.extend((transform @ [*p, 1])[:3] for p in child_points)
        if points:
            low, high = np.min(points, axis=0), np.max(points, axis=0)
        else:
            low = high = np.zeros(3)
        box = {"a": xyz(low), "b": xyz(high)}
        nodes[index]["node_bbox"] = box
        nodes[index]["child_bbox"] = copy.deepcopy(box)
        active.remove(index)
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
        return completed[index]

    for index in range(len(nodes)):
        bounds(index)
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
    args = parser.parse_args()
    try:
        if (
            args.output.exists()
            or args.materials_output.exists()
            or args.output.resolve() == args.materials_output.resolve()
        ):
            raise ValueError("Output already exists")
        result = build_base(
            read_json(read(args.controller, 16 * 1024 * 1024)), read(args.mesh), read(args.textures)
        )
        encoded = json.dumps(result, allow_nan=False, separators=(",", ":")).encode("utf-8") + b"\n"
        if len(encoded) > 16 * 1024 * 1024:
            raise ValueError("Base JSON exceeds the native 16 MiB text limit")
        with args.output.open("xb") as stream:
            stream.write(encoded)
        with args.materials_output.open("x", encoding="utf-8") as stream:
            json.dump(palette_materials(), stream, separators=(",", ":"))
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
