"""Bind a project normal-maps.json recipe to the exact converted materials and bake BWNRM2.

P13 of the donor-import plan. The project-root normal-maps.json names output materials
by identity, never by a guessed pattern: prepare_mech_normals.prepare consumes the
conversion's BWTEX1 and writes only BWNRM2. The recipe names exactly the union of
both LODs' materials, and each bake uses that LOD's share. This module also requires:

- every supplied map is baked at strength 10.20 (the 12x-equivalent setting), never a
  runtime tier value;
- glass and missing maps stay null, which writes the explicit NO_NORMAL binding;
- map files resolve only inside the recipe's own directory, as regular files with
  bounded size;
- the written BWNRM2 is read back and verified: batch bindings, NO_NORMAL entries,
  image names and FNV-1a pixel hashes, so a truncated or reordered bake cannot pass.

Outputs are build-only artifacts for P14 (one BWNRM2 per converted LOD BWTEX1 plus a
surfaces report); nothing is staged into a payload here.
"""

from __future__ import annotations

import hashlib
import json
import math
import re
import shutil
import struct
import sys
import tempfile
from pathlib import Path

MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2] if len(MOD_TOOLS_DIR.parents) > 2 else MOD_TOOLS_DIR
_search_paths = (MOD_TOOLS_DIR, REPO_ROOT / "tools" / "remaster-launcher",
                 REPO_ROOT / "tools" / "packs")
for _path in _search_paths:
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

from donor_bases import (  # noqa: E402
    BasesError, InputSnapshot, _check, _hash, _verified_file, _verified_record,
)
from mech_model_converter.data import safe_name  # noqa: E402
from mw3_donor import MAX_JSON, decode, local_path  # noqa: E402
from normal_materials import NO_NORMAL, pixel_hash  # noqa: E402
from prepare_mech_normals import prepare  # noqa: E402

# The project bake strength: 10.20, the existing 12x-equivalent setting (owner
# decision 9). Not a runtime tier.
BAKE_STRENGTH = 10.20
STRENGTH_TOLERANCE = 1e-9
MAX_RECIPE_BYTES = 128 * 1024
MAX_MAP_BYTES = 64 * 1024 * 1024
MAX_BWNRM2_BYTES = 512 * 1024 * 1024
# BWNRM2 binds at most 64 images per LOD, and all supplied maps together stay under
# a cumulative raw-byte budget before any of them is read.
MAX_LOD_MAPS = 64
MAX_TOTAL_MAP_BYTES = 512 * 1024 * 1024


def _validate_recipe(recipe, root):
    """The closed normal-maps.json contract: exact output material names, null or
    {file, strength} with the 10.20 bake strength; files stay inside the recipe."""
    _check(isinstance(recipe, dict) and 0 < len(recipe) <= 256, "recipe",
           "Expected 1-256 output material entries.")
    for name, entry in recipe.items():
        _check(safe_name(name), name, "A recipe key must be a valid BWTEX material name.")
        if entry is None:
            continue  # glass or missing map: written as an explicit NO_NORMAL binding
        _check(isinstance(entry, dict) and set(entry) == {"file", "strength"}, name,
               "A map needs only file and strength.")
        strength = entry["strength"]
        _check(
            type(strength) in (int, float)
            and math.isfinite(strength)
            and abs(strength - BAKE_STRENGTH) <= STRENGTH_TOLERANCE,
            name,
            f"Supplied normal maps are baked at strength {BAKE_STRENGTH}; got {strength}.",
        )
        relative = entry["file"]
        _check(
            isinstance(relative, str)
            and Path(relative).suffix.lower() == ".png"
            and not Path(relative).is_absolute()
            and "\\" not in relative
            and ":" not in relative
            and all(part not in ("", ".", "..") for part in relative.split("/")),
            name,
            "Map files are relative OpenGL normal PNGs inside the recipe's folder.",
        )
        path = local_path(Path(root) / relative)
        _check(path.is_file() and path.stat().st_size <= MAX_MAP_BYTES, name,
               f"Missing or oversized normal map {relative}.")
    return recipe


def read_bwnrm2(data):
    """Read a BWNRM2 back: (bindings, [(name, width, height, fnv, pixels)]).

    Used to verify what was written, not to admit a pack; BWNRM3 transport is not
    produced by this bake.
    """
    _check(len(data) >= 16 and data[:8] == b"BWNRM2\0\0", "bwnrm2", "Wrong BWNRM2 magic.")
    _check(len(data) <= MAX_BWNRM2_BYTES, "bwnrm2", "BWNRM2 exceeds the size limit.")
    batches, count = struct.unpack_from("<II", data, 8)
    _check(1 <= batches <= 256 and 0 <= count <= 64, "bwnrm2", "Invalid BWNRM2 counts.")
    offset = 16
    _check(offset + 4 * batches <= len(data), "bwnrm2", "Truncated BWNRM2 bindings.")
    bindings = list(struct.unpack_from(f"<{batches}I", data, offset))
    offset += 4 * batches
    images = []
    names = set()
    for _ in range(count):
        _check(offset + 48 <= len(data), "bwnrm2", "Truncated BWNRM2 image header.")
        raw = data[offset : offset + 32]
        name = raw.split(b"\0")[0].decode("ascii")
        width, height, digest = struct.unpack_from("<IIQ", data, offset + 32)
        offset += 48
        _check(name and name not in names and safe_name(name), "bwnrm2", "Invalid image name.")
        _check(0 < width <= 4096 and 0 < height <= 4096, "bwnrm2", "Invalid image size.")
        pixels = data[offset : offset + width * height * 4]
        _check(len(pixels) == width * height * 4, "bwnrm2", "Truncated BWNRM2 pixels.")
        offset += width * height * 4
        _check(pixel_hash(pixels) == digest, "bwnrm2", "BWNRM2 pixel hash mismatch.")
        names.add(name)
        images.append((name, width, height, digest, pixels))
    _check(offset == len(data), "bwnrm2", "Trailing BWNRM2 data.")
    _check(all(binding == NO_NORMAL or binding < count for binding in bindings), "bwnrm2",
           "A binding index is out of range.")
    return bindings, images


def _verify_bwnrm2(data, batch_names, recipe):
    """The written BWNRM2 must bind exactly the BWTEX1 batch materials, in order,
    with NO_NORMAL exactly where the recipe is null."""
    bindings, images = read_bwnrm2(data)
    _check(len(bindings) == len(batch_names), "bwnrm2",
           "BWNRM2 binding count differs from the BWTEX1 batch count.")
    for binding, name in zip(bindings, batch_names, strict=True):
        if recipe[name] is None:
            _check(binding == NO_NORMAL, name,
                   "A glass or missing map must stay an explicit NO_NORMAL binding.")
        else:
            _check(binding != NO_NORMAL and binding < len(images)
                   and images[binding][0] == name, name,
                   "A supplied map must bind its own image by name and identity.")
    used = {images[binding][0] for binding in bindings if binding != NO_NORMAL}
    _check(used == {name for name, entry in recipe.items() if entry is not None}, "bwnrm2",
           "The bake must use exactly the supplied maps.")
    return {
        "batches": len(bindings),
        "images": len(images),
        "disabled_bindings": sum(1 for binding in bindings if binding == NO_NORMAL),
        "image_names": [image[0] for image in images],
    }


def _bwtex1_names(textures):
    """All image names and the batch-order names of a BWTEX1, parsed once with every
    count, dimension, name and binding index bounded (the Reader bounds the file
    itself, so a crafted header cannot ask for huge allocations)."""
    from build_mech_base import Reader

    reader = Reader(textures, b"BWTEX1\0\0")
    batches, count = reader.unpack("<II")
    _check(1 <= batches <= 256 and 1 <= count <= 256, "bwtex1", "Invalid texture counts.")
    indices = reader.unpack(f"<{batches}I")
    names = []
    for _ in range(count):
        names.append(reader.name())
        width, height, _ = reader.unpack("<IIQ")
        _check(1 <= width <= 4096 and 1 <= height <= 4096, "bwtex1", "Invalid texture dimensions.")
        reader.take(width * height * 2)
    reader.finish()
    _check(len(set(names)) == count and all(safe_name(name) for name in names), "bwtex1",
           "Invalid or duplicate image name.")
    _check(all(index < count for index in indices), "bwtex1", "Invalid texture index.")
    return names, [names[index] for index in indices]


def _dump_json(document):
    return json.dumps(document, allow_nan=False, separators=(",", ":")).encode("utf-8") + b"\n"


def prepare_surfaces(request):
    """Bake BWNRM2 for every converted LOD BWTEX1 into a fresh output directory.

    request: {version, conversion, recipe, output}. `conversion` is the verified HD
    conversion directory (report.json records each LOD's .bwtex digest); `recipe` is
    the project-root normal-maps.json; maps resolve inside the recipe's folder.
    """
    _check(isinstance(request, dict), "request", "Expected a request object.")
    _check(request.get("version") == 1, "request.version", "Unsupported request version.")
    for key in ("conversion", "recipe", "output"):
        _check(isinstance(request.get(key), str), key, f"Request needs an absolute {key} path.")
    conversion = local_path(Path(request["conversion"]))
    recipe_path = local_path(Path(request["recipe"]))
    raw_output = local_path(Path(request["output"]))
    _check(conversion.is_dir() and recipe_path.is_file(), "request",
           "The conversion directory and the recipe file must exist.")
    _check(recipe_path.stat().st_size <= MAX_RECIPE_BYTES, "recipe",
           "Recipe exceeds 128 KiB.")
    _check(not raw_output.exists() and not raw_output.is_symlink(), "output",
           "Output already exists; choose a fresh build directory.")

    inputs = InputSnapshot()
    recipe = _validate_recipe(decode(inputs.read(recipe_path, "recipe", MAX_RECIPE_BYTES),
                                     MAX_RECIPE_BYTES),
                              recipe_path.parent)

    conversion_report_path = _verified_file(conversion, "report.json", "conversion")
    conversion_report = decode(inputs.read(conversion_report_path, "conversion report", MAX_JSON),
                               MAX_JSON)
    _check(isinstance(conversion_report, dict) and conversion_report.get("version") == 1,
           "conversion report", "Expected conversion report v1.")
    model = conversion_report.get("model")
    _check(isinstance(model, str) and re.fullmatch(r"[a-z][a-z0-9_]{0,14}", model), "model",
           "The conversion report must name a valid model.")
    lods = conversion_report.get("lods")
    _check(isinstance(lods, list) and len(lods) == 2, "conversion report",
           "The conversion report must record both LODs.")

    # Parse each LOD's BWTEX1 once, fully bounded, before any normal map is read.
    parsed = []
    for lod, lod_report in enumerate(lods):
        _check(isinstance(lod_report, dict) and lod_report.get("lod") == lod,
               "conversion report", "Expected an object with matching LOD identity.")
        textures_path = _verified_record(conversion, lod_report.get("bwtex"),
                                         f"conversion LOD {lod} bwtex", inputs=inputs)
        textures = inputs.files[textures_path]
        image_names, batch_names = _bwtex1_names(textures)
        parsed.append((textures, image_names, batch_names))
    material_names = [entry[1] for entry in parsed]
    _check(set(recipe) == set(material_names[0]) | set(material_names[1]), "recipe",
           "The recipe must name exactly the union of both models' converted output materials.")

    # Only now bound the maps and read them: at most MAX_LOD_MAPS supplied maps per
    # LOD and a cumulative raw-byte budget across all distinct supplied files.
    for lod in (0, 1):
        supplied = sum(1 for name in material_names[lod] if recipe[name] is not None)
        _check(supplied <= MAX_LOD_MAPS, f"LOD {lod}",
               f"At most {MAX_LOD_MAPS} supplied maps per LOD, got {supplied}.")
    supplied_files = sorted({entry["file"] for entry in recipe.values() if entry is not None})
    total_map_bytes = sum((recipe_path.parent / relative).stat().st_size
                          for relative in supplied_files)
    _check(total_map_bytes <= MAX_TOTAL_MAP_BYTES, "normal maps",
           f"The supplied normal maps total {total_map_bytes} bytes, over the "
           f"{MAX_TOTAL_MAP_BYTES}-byte budget.")
    maps = {}
    for relative in supplied_files:
        maps[relative] = inputs.read(recipe_path.parent / relative, "normal map", MAX_MAP_BYTES)

    outputs = {}
    verification = {}
    for lod, (textures, image_names, batch_names) in enumerate(parsed):
        lod_recipe = {name: recipe[name] for name in image_names}
        baked = prepare(textures, lod_recipe, recipe_path.parent, map_bytes=maps)
        _check(baked[:8] == b"BWNRM2\0\0", f"LOD {lod}", "The bake must write only BWNRM2.")
        name = f"{model}-lod{lod}.bwnrm2"
        outputs[name] = baked
        verification[name] = _verify_bwnrm2(baked, batch_names, lod_recipe)

    report = {
        "version": 1,
        "model": model,
        "conversion": conversion.name,
        "recipe": recipe_path.name,
        "strength": BAKE_STRENGTH,
        "roles": {
            name: {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}
            for name, data in sorted(outputs.items())
        },
        "verification": verification,
        "inputs": {
            "recipe": {"path": recipe_path.name, **inputs.record(recipe_path)},
            "conversion_report": {"path": "report.json", **inputs.record(conversion_report_path)},
            "textures": {
                row["bwtex"]["path"]: {"path": row["bwtex"]["path"],
                    **inputs.record(conversion / row["bwtex"]["path"])}
                for row in lods
            },
            "normal_maps": {
                relative: {"path": relative, **inputs.record(recipe_path.parent / relative)}
                for relative in sorted(maps)
            },
        },
        "tools": [
            {"name": path.name, "sha256": _hash(path)}
            for path in (Path(__file__).resolve(), MOD_TOOLS_DIR / "prepare_mech_normals.py",
                         MOD_TOOLS_DIR / "build_mech_base.py",
                         MOD_TOOLS_DIR / "mech_controller_io.py",
                         REPO_ROOT / "tools" / "remaster-launcher" / "normal_materials.py")
        ],
    }
    # Record the recipe binding per LOD explicitly and readably.
    report["recipe_binding"] = {
        f"LOD {lod}": {name: (None if recipe[name] is None else recipe[name]["file"])
                       for name in parsed[lod][2]}
        for lod in (0, 1)
    }
    report_bytes = _dump_json(report)
    outputs["surfaces-report.json"] = report_bytes

    raw_output.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix=".donor-surfaces-", dir=raw_output.parent))
    try:
        for name, data in outputs.items():
            (stage / name).write_bytes(data)
        local_path(raw_output)
        _check(not raw_output.exists() and not raw_output.is_symlink(), "output",
               "Output appeared during the bake.")
        stage.rename(raw_output)
    finally:
        if stage.exists():
            shutil.rmtree(stage, ignore_errors=True)
    return {"ok": True, "output": str(raw_output),
            "normals": [str(raw_output / f"{model}-lod{lod}.bwnrm2") for lod in (0, 1)],
            "report": str(raw_output / "surfaces-report.json")}


def main(argv=None):
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--request", required=True, type=Path,
                        help="absolute path to a JSON surfaces request")
    args = parser.parse_args(argv)
    try:
        request_path = local_path(args.request)
        _check(request_path.is_file() and request_path.stat().st_size <= 128 * 1024,
               "request", "Request is missing or exceeds 128 KiB.")
        result = prepare_surfaces(decode(request_path.read_bytes(), 128 * 1024))
        print(json.dumps(result, allow_nan=False))
    except (BasesError, ValueError, OSError, KeyError, TypeError, IndexError,
            RecursionError, struct.error) as error:
        parser.exit(1, f"Normal surface preparation failed: {error}\n")


if __name__ == "__main__":
    main()
