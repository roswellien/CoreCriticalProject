"""Build a schema-3 firepoint overlay from locally owned MW3 inputs."""

import argparse
import copy
import hashlib
import json
import re
import sys
import tempfile
from pathlib import Path
from zipfile import BadZipFile, LargeZipFile, ZipFile

import numpy as np

MOD_TOOLS = Path(__file__).resolve().parents[1]
# Fixed sibling path, in the checkout and in the installed bundle alike: under
# `python -I` the script's directory is not on sys.path, so insert it explicitly.
if str(MOD_TOOLS) not in sys.path:
    sys.path.insert(0, str(MOD_TOOLS))
# The pure reader/frame helpers live in the shared fixed-layout module; importing them
# here keeps every existing name (read_json, reference_frames, controller_frame, ...)
# available from this module for the marker studio and later firepoint integration.
# The editor's extract_assets_3d is deliberately not imported: its module-level
# game-root detection depends on the process working directory.
from mech_controller_io import (  # noqa: F401  (re-exported compatibility names)
    AXIS,
    check_input_file,
    controller_frame,
    local_frame,
    normalize_node_name,
    object_transform,
    parent_index,
    read_input,
    read_json,
    reference_frames,
    require_object,
    rotate_translate_scale,
    xyz,
)
from pack_builder import OutputExistsError, PackBuildError, UnsafeSourceError, build_pack

FIREPOINT = re.compile(r"firepoint(?:0[1-9]|[1-9][0-9])")
MAX_BINDINGS_BYTES = 2_000_000
MAX_MODEL_BYTES = 64 * 1024 * 1024
MAX_GAMEPLAY_BYTES = 512 * 1024 * 1024
MAX_GAMEPLAY_JSON_BYTES = 32 * 1024 * 1024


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
