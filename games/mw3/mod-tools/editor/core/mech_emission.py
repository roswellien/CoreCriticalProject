"""Read and write the runtime's emission files for locally supplied visuals."""

import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import zipfile


EMISSION_MODULES = (
    "owned_emission.py",
    "owned_chassis_visuals.py",
    "normal_materials.py",
    "surface_materials.py",
    "legacy_chassis_resources.py",
    "reader_archive.py",
    "zrd_document.py",
)
MEGABYTE = 1024 * 1024
MODEL_LIMIT = 64 * MEGABYTE
TEXTURE_LIMIT = 128 * MEGABYTE
RECIPE_LIMIT = MEGABYTE


def emission_tools():
    studio_root = Path(__file__).resolve().parents[2]
    bundled = studio_root / "emission-tools"
    source = studio_root.parents[2] / "tools/remaster-launcher" if len(studio_root.parents) > 2 else bundled
    modules = bundled if bundled.is_dir() else source
    if str(modules) not in sys.path:
        sys.path.insert(0, str(modules))
    import owned_emission
    from surface_materials import mesh_uv_identity

    return owned_emission, mesh_uv_identity


def read_emission_request(stream, length, import_sidecar=False):
    """Read bounded, little-endian length-prefixed records from the browser."""
    lod_count = 1 if import_sidecar else 2
    maximum = lod_count * (12 + MODEL_LIMIT + TEXTURE_LIMIT + RECIPE_LIMIT)
    if not 0 < length <= maximum:
        raise ValueError("Invalid emission request length.")
    remaining = length

    def take(count):
        nonlocal remaining
        if count > remaining:
            raise ValueError("Truncated emission request.")
        result = stream.read(count)
        if len(result) != count:
            raise ValueError("Truncated emission request.")
        remaining -= count
        return result

    def field(limit):
        size = struct.unpack("<I", take(4))[0]
        if not 0 < size <= limit:
            raise ValueError("Emission input is empty or exceeds its size limit.")
        return take(size)

    emission, mesh_identity = emission_tools()
    files = {}
    for name in ("close", "distance")[:lod_count]:
        mesh = field(MODEL_LIMIT)
        textures = field(TEXTURE_LIMIT)
        recipe = field(RECIPE_LIMIT)
        bindings = emission.mesh_bindings(mesh, textures, cache_hashes=False)
        identity = mesh_identity(mesh)
        if import_sidecar:
            result = emission.read(recipe, identity, bindings)
        else:
            records = json.loads(recipe)
            if not isinstance(records, list) or not all(isinstance(record, dict) for record in records):
                raise ValueError("Emission records must be a list of objects.")
            files[f"visuals/{name}.emission"] = emission.pack(identity, bindings, records)
        del mesh, textures
    if remaining:
        raise ValueError("Unexpected trailing emission request data.")
    if import_sidecar:
        return result

    fragment = {
        "visuals": [{"lod": lod, "files": {"emission": path}} for lod, path in enumerate(files)],
        "files": {
            path: {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
            for path, data in files.items()
        },
    }
    output = io.BytesIO()
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
        for path, data in files.items():
            archive.writestr(path, data)
        archive.writestr("pack-emission-fragment.json", json.dumps(fragment, indent=2) + "\n")
    return output.getvalue()
