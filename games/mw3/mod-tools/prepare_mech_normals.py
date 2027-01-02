"""Build BWNRM2 for an exact BWTEX1 pair from an explicit map recipe.

Recipe keys are output material names. Each value is null (unperturbed) or
{"file":"relative OpenGL normal PNG", "strength":10.2}. Strength multiplies
tangent slopes before normalization. It is a bake, separate from runtime tiers.
The project target is 10.20 for body/variant/weapons; glass is kept separate.
"""

import argparse
import io
import math
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

# Fixed shipped-layout imports: under `python -I -B` the script's directory is not
# on sys.path, so add this file's own directory (mod tools) and the bundle's
# tools/remaster-launcher explicitly. Both resolve the same way in the checkout and
# in the installed bundle, without PYTHONPATH or the current directory.
MOD_TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2] if len(MOD_TOOLS_DIR.parents) > 2 else MOD_TOOLS_DIR
for _path in (MOD_TOOLS_DIR, REPO_ROOT / "tools" / "remaster-launcher"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))
from build_mech_base import Reader
from mech_controller_io import read_json
from normal_materials import pack_normals


def _texture_names(textures):
    """The BWTEX1 image names in file order and in batch order, parsed once with
    every count, dimension and binding index bounded."""
    reader = Reader(textures, b"BWTEX1\0\0")
    batches, count = reader.unpack("<II")
    if not 1 <= batches <= 256 or not 1 <= count <= 256:
        raise ValueError("Invalid texture counts")
    indices = reader.unpack(f"<{batches}I")
    names = []
    for _ in range(count):
        names.append(reader.name())
        width, height, _ = reader.unpack("<IIQ")
        if not 1 <= width <= 4096 or not 1 <= height <= 4096:
            raise ValueError("Invalid texture dimensions")
        reader.take(width * height * 2)
    reader.finish()
    if any(index >= count for index in indices):
        raise ValueError("Invalid texture index")
    return names, [names[index] for index in indices]


def prepare(textures, recipe, root, *, map_bytes=None, allow_extra=True):
    """Bake one model's share of a recipe covering both LODs.

    The project preparer checks the exact material union before calling this baker;
    captured map_bytes keep its provenance tied to the pixels used here. A standalone
    run (allow_extra=False) must name exactly this model's materials.
    """
    if not isinstance(recipe, dict):
        raise ValueError("The recipe must be an object mapping material names to maps")
    names, batch_names = _texture_names(textures)
    if len(set(names)) != len(names):
        raise ValueError("Duplicate texture names")
    if not set(names) <= set(recipe):
        raise ValueError("Recipe must bind every exact output material once")
    if not allow_extra and set(recipe) != set(names):
        raise ValueError("The recipe names materials this model does not have")
    images = {}
    total_pixels = 0
    for name in names:
        entry = recipe[name]
        if entry is None:
            images[name] = None
            continue
        if not isinstance(entry, dict) or set(entry) != {"file", "strength"}:
            raise ValueError("Map needs only file and strength")
        strength = entry["strength"]
        if (
            type(strength) not in (int, float)
            or not math.isfinite(strength)
            or not 0 <= strength <= 32
        ):
            raise ValueError("Strength must be finite in 0..32")
        source = (root / entry["file"] if map_bytes is None
                  else io.BytesIO(map_bytes[entry["file"]]))
        try:
            with Image.open(source) as image:
                total_pixels += image.width * image.height
                if (
                    not 0 < image.width <= 4096
                    or not 0 < image.height <= 4096
                    or total_pixels > 16_777_216
                ):
                    raise ValueError("Normal image dimensions or cumulative budget exceeded")
                values = np.asarray(image.convert("RGB"), dtype=np.float32) / 127.5 - 1
                values[:, :, :2] *= strength
                values /= np.maximum(np.linalg.norm(values, axis=2, keepdims=True), 1e-12)
                encoded = np.rint((values + 1) * 127.5).clip(0, 255).astype(np.uint8)
                rgba = np.concatenate(
                    [encoded, np.full((*encoded.shape[:2], 1), 255, np.uint8)], axis=2
                )
                images[name] = (image.width, image.height, np.flipud(rgba).tobytes())
        except Image.DecompressionBombError as error:
            raise ValueError(f"Normal map for {name} exceeds the pixel limit") from error
    return pack_normals(batch_names, images)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("textures", "maps", "output"):
        parser.add_argument("--" + flag, type=Path, required=True)
    args = parser.parse_args()
    try:
        if args.output.exists():
            raise ValueError("Output already exists")
        if (
            args.textures.stat().st_size > 512 * 1024 * 1024
            or args.maps.stat().st_size > 128 * 1024
        ):
            raise ValueError("Input exceeds byte limit")
        result = prepare(
            args.textures.read_bytes(), read_json(args.maps.read_bytes()), args.maps.parent,
            allow_extra=False,
        )
        with args.output.open("xb") as stream:
            stream.write(result)
    except (ValueError, OSError, TypeError, KeyError, IndexError, struct.error) as error:
        parser.exit(1, f"Normal preparation failed: {error}\n")


if __name__ == "__main__":
    main()
