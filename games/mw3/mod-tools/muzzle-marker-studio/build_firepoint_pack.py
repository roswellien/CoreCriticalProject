"""Build a schema-3 firepoint overlay from locally owned MW3 inputs."""

import argparse
import copy
import hashlib
import json
import math
import re
import stat
import struct
import sys
import tempfile
from pathlib import Path
from zipfile import BadZipFile, LargeZipFile, ZipFile

import numpy as np

MOD_TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(MOD_TOOLS))
from editor.core.extract_assets_3d import make_transform_matrix
from pack_builder import OutputExistsError, PackBuildError, UnsafeSourceError, build_pack

# Gameplay uses column vectors. Convert native axes to donor axes before applying
# the donor rest frame: (x, y, z) -> (-z, -x, y). No unit scaling is introduced;
# bindings are in the exact donor's model units, independent of display axis settings.
AXIS = np.array(((0, 0, -1, 0), (-1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 0, 1)))
FIREPOINT = re.compile(r"firepoint(?:0[1-9]|[1-9][0-9])")
MAX_BINDINGS_BYTES = 2_000_000
MAX_MODEL_BYTES = 64 * 1024 * 1024
MAX_GAMEPLAY_BYTES = 512 * 1024 * 1024
MAX_GAMEPLAY_JSON_BYTES = 32 * 1024 * 1024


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
                make_transform_matrix(data["translate"], data["rotate"], data["scale"])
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


def update_positions(document, bindings, refs):
    require_object(document, "gameplay model")
    result = copy.deepcopy(document)
    nodes = result["nodes"]
    if not isinstance(nodes, list):
        raise TypeError("Expected a list of gameplay nodes")
    for node in nodes:
        require_object(node, "gameplay node")
        normalize_node_name(node["name"])
    mounts = {}
    for name, point in bindings.items():
        name = normalize_node_name(name)
        targets = [i for i, node in enumerate(nodes) if normalize_node_name(node["name"]) == name]
        if len(targets) != 1:
            raise ValueError(f"Expected exactly one {name} node")
        (index,) = targets
        node = nodes[index]
        parent = parent_index(nodes, index)
        transform = object_transform(node)
        if (
            node["model_index"] != -1
            or node["child_indices"]
            or parent is None
            or transform is None
        ):
            raise ValueError(f"{name} is not a mounted gameplay firepoint")
        reference, matrix = controller_frame(nodes, parent, refs)
        try:
            position = xyz(np.linalg.solve(matrix, [*point, 1.0])[:3].tolist())
        except np.linalg.LinAlgError as error:
            raise ValueError(f"Singular controller frame for {name}") from error
        values = dict(zip("xyz", position, strict=True))
        if transform == "Initial":
            transform = {
                "RotateTranslateScale": {
                    "original": None,
                    "rotate": dict.fromkeys("xyz", 0.0),
                    "scale": dict.fromkeys("xyz", 1.0),
                    "translate": values,
                }
            }
            node["data"]["Object3d"]["transform"] = transform
        elif set(transform) == {"RotateTranslateScale"}:
            data = require_object(transform["RotateTranslateScale"], "RotateTranslateScale")
            data["translate"] = values
            if data.get("original") is not None:
                require_object(data["original"], "original matrix").update(
                    {f"r3{i}": value for i, value in enumerate(position)}
                )
        elif set(transform) == {"Matrix"}:
            require_object(transform["Matrix"], "Matrix")
            # Translation is r30..r32 in mechlib's row-vector storage convention.
            transform["Matrix"].update({f"r3{i}": value for i, value in enumerate(position)})
        else:
            raise ValueError(f"Unsupported firepoint transform for {name}")
        mounts[name] = (normalize_node_name(nodes[parent]["name"]), reference)
    return result, mounts


def build(args):
    if not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,39}", args.id) or not re.fullmatch(
        r"[0-9]{1,5}(?:\.[0-9]{1,5}){2}", args.version
    ):
        raise ValueError("Choose a schema-3 pack ID and numeric version such as 1.0.0")
    draft = require_object(read_json(read_input(args.bindings, MAX_BINDINGS_BYTES)), "bindings")
    mesh = read_input(args.mesh, MAX_MODEL_BYTES)
    check_input_file(args.gameplay, MAX_GAMEPLAY_BYTES)
    model = require_object(draft["model"], "binding model")
    if (
        draft["schema"] != "mw3-gameplay-firepoints-v1"
        or model["sha256"] != hashlib.sha256(mesh).hexdigest()
    ):
        raise ValueError("The MW3 bindings do not match this donor mesh")
    bindings = {}
    if not isinstance(draft["bindings"], list):
        raise TypeError("Expected a list of firepoint bindings")
    for entry in draft["bindings"]:
        require_object(entry, "firepoint binding")
        name = normalize_node_name(entry["firepoint"])
        if not FIREPOINT.fullmatch(name) or name in bindings:
            raise ValueError("Invalid or duplicate firepoint ID")
        bindings[name] = xyz(entry["xyz"])
    # Contract 4: docs/packs/contracts.md, enforced by tools/packs/check_pack.py.
    if not bindings or not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,31}", args.model):
        raise ValueError("Expected a valid model ID and at least one binding")
    refs = reference_frames(mesh)
    names = [f"mech_{args.model}{suffix}.flt.json" for suffix in ("", "_1")]
    results, owners = [], []
    with ZipFile(args.gameplay) as source:
        for name in names:
            item = source.getinfo(name)
            if item.file_size > MAX_GAMEPLAY_JSON_BYTES or source.namelist().count(name) != 1:
                raise ValueError("Invalid gameplay model entry")
            # ZipExtFile caps returned output at file_size, but may allocate more
            # during decompression before truncating it. Bound that work too.
            with source.open(item) as stream:
                raw = stream.read(MAX_GAMEPLAY_JSON_BYTES + 1)
            if len(raw) > MAX_GAMEPLAY_JSON_BYTES:
                raise ValueError("Invalid gameplay model entry size")
            result, mounts = update_positions(read_json(raw), bindings, refs)
            results.append(result)
            owners.append(mounts)
    if owners[0] != owners[1]:
        raise ValueError("Close and distance firepoints use different mounts")
    with tempfile.TemporaryDirectory(prefix="mw3-firepoints-") as temp:
        stage = Path(temp) / "source"
        models = stage / "mod" / "zbd" / "mechlib"
        models.mkdir(parents=True)
        manifest = {
            "schema_version": 3,
            "id": args.id,
            "name": args.name,
            "version": args.version,
            "game_id": "mw3",
            "gameplay": {"root": "mod"},
        }
        (stage / "pack.json").write_text(json.dumps(manifest), encoding="utf-8")
        (stage / "mod/mod.txt").write_text(
            f"name={args.id}\nversion={args.version}\nfor=mw3 1.2\n", encoding="utf-8", newline="\n"
        )
        for name, document in zip(names, results, strict=True):
            (models / name).write_text(
                json.dumps(document, allow_nan=False, separators=(",", ":")), encoding="utf-8"
            )
        return build_pack(stage, args.output)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("bindings", "mesh", "gameplay", "output"):
        parser.add_argument("--" + flag, required=True, type=Path)
    for flag in ("model", "id", "name", "version"):
        parser.add_argument("--" + flag, required=True)
    try:
        print(build(parser.parse_args(argv)))
    except (
        ValueError,
        OSError,
        KeyError,
        TypeError,
        AttributeError,
        RuntimeError,
        PackBuildError,
        OutputExistsError,
        UnsafeSourceError,
        BadZipFile,
        LargeZipFile,
    ) as error:
        parser.exit(1, f"Could not export firepoints. {error}\n")


if __name__ == "__main__":
    main()
