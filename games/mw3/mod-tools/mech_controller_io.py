"""Shared native-controller JSON readers and donor frame helpers, fixed-layout loadable.

These helpers used to live in muzzle-marker-studio/build_firepoint_pack.py, which the
native base builder imported at module load. That import pulled in the editor's
extract_assets_3d module, whose module-level game-root detection reads the current
working directory, so the installed bundle could not import the base builder under
`python -I -B` without cwd or PYTHONPATH leakage. The pure readers and frame math now
live here: this module imports only the standard library and NumPy, resolves nothing
from the environment, and every caller loads it by its fixed path next to this file, both
in the checkout and in the installed mod-tools bundle.

build_firepoint_pack re-exports these names, so existing callers (including P17's marker
integration and the muzzle-marker-studio tests) keep working unchanged.
"""

import json
import math
import stat
import struct
from pathlib import Path

import numpy as np

# Gameplay uses column vectors. Convert native axes to donor axes before applying
# the donor rest frame: (x, y, z) -> (-z, -x, y). No unit scaling is introduced;
# bindings are in the exact donor's model units, independent of display axis settings.
AXIS = np.array(((0, 0, -1, 0), (-1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 0, 1)))


def normalize_node_name(name):
    if not isinstance(name, str):
        raise TypeError("A node name must be text")
    return name.strip().lower()


def require_object(value, label):
    if not isinstance(value, dict):
        raise TypeError(f"Expected an object for {label}")
    return value


def check_input_file(path, limit):
    info = path.stat()
    if not stat.S_ISREG(info.st_mode):
        raise ValueError(f"Expected a regular file: {path}")
    if info.st_size > limit:
        raise ValueError(f"Input exceeds its {limit}-byte size limit: {path}")


def read_input(path, limit):
    check_input_file(path, limit)
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError(f"Input exceeds its {limit}-byte size limit: {path}")
    return data


def read_json(data):
    def reject_constant(value):
        raise ValueError(f"Nonfinite JSON number: {value}")

    def unique_keys(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"Duplicate JSON key: {key}")
            result[key] = value
        return result

    return json.loads(data, parse_constant=reject_constant, object_pairs_hook=unique_keys)


def xyz(values):
    if (
        not isinstance(values, list)
        or len(values) != 3
        or any(
            type(value) not in (int, float) or abs(value) > 3.4e38 or not math.isfinite(value)
            for value in values
        )
    ):
        raise ValueError("Expected three finite model coordinates")
    return values


def rotate_translate_scale(translate, rotate, scale):
    """Row-major affine matrix from radian Euler angles and column vectors.

    This mirrors editor.core.extract_assets_3d.make_transform_matrix exactly (scale
    per local axis, then X/Y/Z rotation, then translation); a checkout test pins the
    two equal. The copy keeps this module importable without the editor package,
    whose module-level settings reads depend on the process working directory.
    """
    cx, sx = math.cos(rotate["x"]), math.sin(rotate["x"])
    cy, sy = math.cos(rotate["y"]), math.sin(rotate["y"])
    cz, sz = math.cos(rotate["z"]), math.sin(rotate["z"])

    r00 = cz * cy
    r01 = cz * sy * sx - sz * cx
    r02 = cz * sy * cx + sz * sx
    r10 = sz * cy
    r11 = sz * sy * sx + cz * cx
    r12 = sz * sy * cx - cz * sx
    r20 = -sy
    r21 = cy * sx
    r22 = cy * cx

    r00 *= scale["x"]
    r01 *= scale["y"]
    r02 *= scale["z"]
    r10 *= scale["x"]
    r11 *= scale["y"]
    r12 *= scale["z"]
    r20 *= scale["x"]
    r21 *= scale["y"]
    r22 *= scale["z"]

    return [
        [r00, r01, r02, translate["x"]],
        [r10, r11, r12, translate["y"]],
        [r20, r21, r22, translate["z"]],
        [0.0, 0.0, 0.0, 1.0],
    ]


def reference_frames(data):
    if len(data) < 64 or data[:8] != b"BWMESH4\0":
        raise ValueError("The binding requires the exact BWMESH4 donor mesh")
    _, bones, count, _ = struct.unpack_from("<4I", data, 8)
    # BWMESH4's 64-byte header precedes 196-byte bone records and 160-byte
    # named reference records. Their f64 affine matrices preserve rest-frame
    # precision; reading a vertex stride here would silently misplace markers.
    start = 64 + bones * 196
    if not 1 <= bones <= 256 or not 1 <= count <= 128 or len(data) < start + count * 160:
        raise ValueError("Invalid donor reference table")
    frames = {}
    for offset in range(start, start + count * 160, 160):
        name = normalize_node_name(data[offset : offset + 32].split(b"\0")[0].decode("ascii"))
        matrix = np.array(struct.unpack_from("<16d", data, offset + 32)).reshape(4, 4)
        if (
            not name
            or name in frames
            or not np.isfinite(matrix).all()
            or not np.array_equal(matrix[3], [0, 0, 0, 1])
        ):
            raise ValueError("Invalid donor reference frame")
        frames[name] = matrix
    return frames


def object_transform(node):
    data = require_object(node.get("data", {}), "node data")
    object3d = require_object(data.get("Object3d", {}), "Object3d")
    transform = object3d.get("transform")
    if transform is not None and transform != "Initial":
        require_object(transform, "transform")
    return transform


def local_frame(node):
    transform = object_transform(node)
    if transform is None or transform == "Initial":
        return np.eye(4)
    if set(transform) == {"RotateTranslateScale"}:
        data = require_object(transform["RotateTranslateScale"], "RotateTranslateScale")
        original = data.get("original")
        if original is not None:
            # Native mechlib JSON gives this preserved matrix precedence over
            # reconstructed Euler fields (cls_mechlib_json.cpp, object3d).
            require_object(original, "original matrix")
            matrix = np.eye(4)
            for row in range(3):
                for col in range(4):
                    matrix[row, col] = original[f"r{col}{row}"]
        else:
            matrix = np.array(
                rotate_translate_scale(data["translate"], data["rotate"], data["scale"])
            )
    elif set(transform) == {"Matrix"}:
        data = require_object(transform["Matrix"], "Matrix")
        matrix = np.eye(4)
        # mechlib stores row-vector r{column}{row} keys; transpose to our
        # column-vector convention so translation becomes the last column.
        for row in range(3):
            for col in range(4):
                matrix[row, col] = data[f"r{col}{row}"]
    else:
        raise ValueError("Unsupported controller transform")
    if not np.isfinite(matrix).all():
        raise ValueError("Nonfinite controller transform")
    return matrix


def parent_index(nodes, index):
    parents = nodes[index]["parent_indices"]
    if not isinstance(parents, list) or len(parents) > 1:
        raise ValueError("Ambiguous model ancestry")
    if not parents:
        return None
    (parent,) = parents
    if (
        type(parent) is not int
        or not 0 <= parent < len(nodes)
        or not isinstance(nodes[parent]["child_indices"], list)
        or nodes[parent]["child_indices"].count(index) != 1
    ):
        raise ValueError("Invalid gameplay model links")
    return parent


def controller_frame(nodes, mount, refs):
    relative = np.eye(4)
    visited = set()
    while mount is not None and mount not in visited:
        visited.add(mount)
        node = nodes[mount]
        name = normalize_node_name(node["name"])
        if name in refs:
            return name, refs[name] @ AXIS @ relative
        relative = local_frame(node) @ relative
        mount = parent_index(nodes, mount)
    raise ValueError("The owning part has no matching donor control")


def sibling_module(name):
    """Import a module from this file's own directory, whatever the launch mode.

    `python -I` also removes the script's directory from sys.path, so a packaged tool
    cannot rely on it being importable; inserting this file's fixed directory makes
    sibling modules load the same way in the checkout and in the installed bundle.
    """
    import sys

    directory = Path(__file__).resolve().parent
    if str(directory) not in sys.path:
        sys.path.insert(0, str(directory))
    import importlib

    return importlib.import_module(name)
