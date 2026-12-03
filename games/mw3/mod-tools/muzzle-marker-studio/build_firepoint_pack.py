"""Build a schema-3 firepoint overlay from locally owned MW3 inputs."""

import argparse
import copy
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import sys
import tempfile
from zipfile import ZipFile

import numpy as np

MOD_TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(MOD_TOOLS))
from editor.core.extract_assets_3d import make_transform_matrix
from pack_builder import PackBuildError, build_pack

AXIS = np.array(((0, 0, -1, 0), (-1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 0, 1)))
FIREPOINT = re.compile(r"firepoint(?:0[1-9]|[1-9][0-9])")


def xyz(values):
    if not isinstance(values, list) or len(values) != 3 or any(
        type(value) not in (int, float) or abs(value) > 3.4e38 or not math.isfinite(value)
        for value in values
    ):
        raise ValueError("Expected three finite model coordinates")
    return values


def reference_frames(data):
    if len(data) < 64 or data[:8] != b"BWMESH4\0":
        raise ValueError("The binding requires the exact BWMESH4 donor mesh")
    _, bones, count, _ = struct.unpack_from("<4I", data, 8)
    start = 64 + bones * 196
    if not 1 <= bones <= 256 or not 1 <= count <= 128 or len(data) < start + count * 160:
        raise ValueError("Invalid donor reference table")
    frames = {}
    for offset in range(start, start + count * 160, 160):
        name = data[offset:offset + 32].split(b"\0")[0].decode("ascii").lower()
        matrix = np.array(struct.unpack_from("<16d", data, offset + 32)).reshape(4, 4)
        if not name or name in frames or not np.isfinite(matrix).all() or not np.array_equal(
            matrix[3], [0, 0, 0, 1]
        ):
            raise ValueError("Invalid donor reference frame")
        frames[name] = matrix
    return frames


def object_transform(node):
    return node.get("data", {}).get("Object3d", {}).get("transform")


def local_frame(node):
    transform = object_transform(node)
    if transform is None or transform == "Initial":
        return np.eye(4)
    if set(transform) == {"RotateTranslateScale"}:
        data = transform["RotateTranslateScale"]
        matrix = np.array(make_transform_matrix(data["translate"], data["rotate"], data["scale"]))
    elif set(transform) == {"Matrix"}:
        data = transform["Matrix"]
        matrix = np.eye(4)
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
    if type(parent) is not int or not 0 <= parent < len(nodes) or nodes[parent]["child_indices"].count(index) != 1:
        raise ValueError("Invalid gameplay model links")
    return parent


def controller_frame(nodes, mount, refs):
    relative = np.eye(4)
    visited = set()
    while mount is not None and mount not in visited:
        visited.add(mount)
        node = nodes[mount]
        name = node["name"].strip().lower()
        if name in refs:
            return name, refs[name] @ AXIS @ relative
        relative = local_frame(node) @ relative
        mount = parent_index(nodes, mount)
    raise ValueError("The owning part has no matching donor control")


def update_positions(document, bindings, refs):
    result = copy.deepcopy(document)
    nodes = result["nodes"]
    mounts = {}
    for name, point in bindings.items():
        targets = [i for i, node in enumerate(nodes) if node["name"].lower() == name]
        if len(targets) != 1:
            raise ValueError(f"Expected exactly one {name} node")
        (index,) = targets
        node = nodes[index]
        parent = parent_index(nodes, index)
        transform = object_transform(node)
        if node["model_index"] != -1 or node["child_indices"] or parent is None or transform is None:
            raise ValueError(f"{name} is not a mounted gameplay firepoint")
        reference, matrix = controller_frame(nodes, parent, refs)
        try:
            position = xyz(np.linalg.solve(matrix, [*point, 1.0])[:3].tolist())
        except np.linalg.LinAlgError as error:
            raise ValueError(f"Singular controller frame for {name}") from error
        values = dict(zip("xyz", position, strict=True))
        if transform == "Initial":
            transform = {"RotateTranslateScale": {"original": None, "rotate": dict.fromkeys("xyz", 0.0),
                                                   "scale": dict.fromkeys("xyz", 1.0), "translate": values}}
            node["data"]["Object3d"]["transform"] = transform
        elif set(transform) == {"RotateTranslateScale"}:
            transform["RotateTranslateScale"]["translate"] = values
        elif set(transform) == {"Matrix"}:
            transform["Matrix"].update({f"r3{i}": value for i, value in enumerate(position)})
        else:
            raise ValueError(f"Unsupported firepoint transform for {name}")
        mounts[name] = (nodes[parent]["name"].strip().lower(), reference)
    return result, mounts


def build(args):
    if not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,39}", args.id) or not re.fullmatch(
        r"[0-9]{1,5}(?:\.[0-9]{1,5}){2}", args.version
    ):
        raise ValueError("Choose a schema-3 pack ID and numeric version such as 1.0.0")
    draft = json.loads(args.bindings.read_text(encoding="utf-8-sig"))
    mesh = args.mesh.read_bytes()
    if draft["schema"] != "mw3-gameplay-firepoints-v1" or draft["model"]["sha256"] != hashlib.sha256(mesh).hexdigest():
        raise ValueError("The MW3 bindings do not match this donor mesh")
    bindings = {}
    for entry in draft["bindings"]:
        name = entry["firepoint"]
        if not FIREPOINT.fullmatch(name) or name in bindings:
            raise ValueError("Invalid or duplicate firepoint ID")
        bindings[name] = xyz(entry["xyz"])
    if not bindings or not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,30}", args.model):
        raise ValueError("Expected a valid model ID and at least one binding")
    refs = reference_frames(mesh)
    names = [f"mech_{args.model}{suffix}.flt.json" for suffix in ("", "_1")]
    results, owners = [], []
    with ZipFile(args.gameplay) as source:
        for name in names:
            item = source.getinfo(name)
            if item.file_size > 32 * 1024 * 1024 or source.namelist().count(name) != 1:
                raise ValueError("Invalid gameplay model entry")
            result, mounts = update_positions(json.loads(source.read(item)), bindings, refs)
            results.append(result)
            owners.append(mounts)
    if owners[0] != owners[1]:
        raise ValueError("Close and distance firepoints use different mounts")
    with tempfile.TemporaryDirectory(prefix="mw3-firepoints-") as temp:
        stage = Path(temp) / "source"
        models = stage / "mod" / "zbd" / "mechlib"
        models.mkdir(parents=True)
        manifest = {"schema_version": 3, "id": args.id, "name": args.name,
                    "version": args.version, "game_id": "mw3", "gameplay": {"root": "mod"}}
        (stage / "pack.json").write_text(json.dumps(manifest), encoding="utf-8")
        (stage / "mod/mod.txt").write_text(f"name={args.id}\nversion={args.version}\nfor=mw3 1.2\n", encoding="utf-8")
        for name, document in zip(names, results, strict=True):
            (models / name).write_text(json.dumps(document, allow_nan=False, separators=(",", ":")), encoding="utf-8")
        return build_pack(stage, args.output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("bindings", "mesh", "gameplay", "output"):
        parser.add_argument("--" + flag, required=True, type=Path)
    for flag in ("model", "id", "name", "version"):
        parser.add_argument("--" + flag, required=True)
    try:
        print(build(parser.parse_args()))
    except (ValueError, OSError, KeyError, TypeError, PackBuildError) as error:
        parser.exit(1, f"Could not export firepoints. {error}\n")
