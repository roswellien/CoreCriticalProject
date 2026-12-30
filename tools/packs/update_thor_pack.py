"""Rebuild the prepared MW3 model pack with fitted Thor BWMESH6 assets.

Creates a complete, standalone raw pack directory at OUTPUT from a verified
1.5.6 SOURCE pack root and a FIT directory emitted by `fit_thor_arm.py`.
Does not modify SOURCE or FIT, and does not write a `.mw3pack` archive.

Usage:
    python tools/packs/update_thor_pack.py SOURCE FIT OUTPUT
"""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import sys
from typing import Any

EXPECTED_PACK_ID = "com.mw3remaster.mw5-mechs"
EXPECTED_SOURCE_VERSION = "1.5.6"
TARGET_OUTPUT_VERSION = "1.5.7"
EXPECTED_SCHEMA_VERSION = 2
EXPECTED_PROFILE = "prepared-native-v1"
EXPECTED_REGISTRY_PATH = "models/models.json"
EXPECTED_PATH_BASE = "pack-root"

EXPECTED_SOURCE_CANONICAL_SHA256 = (
    "8c368f74077b292a81888ef24c5b7e567fd8189f99e019e99a49de78acb996aa"
)
EXPECTED_SOURCE_FILE_COUNT = 270
EXPECTED_SOURCE_TOTAL_BYTES = 6702952257
EXPECTED_MODEL_COUNT = 18

THOR_MODEL_ID = "thor"
THOR_MESH_KEY = "MW34_THOR_MESH"
THOR_LOD1_MESH_KEY = "MW34_THOR_LOD1_MESH"
THOR_SURFACE_MATERIALS_KEY = "MW34_THOR_SURFACE_MATERIALS"
THOR_TEXTURES_KEY = "MW34_THOR_TEXTURES"
THOR_CAPABILITY_NAME = "thor-visual-muzzle"
THOR_CAPABILITY_VERSION = 1

FIT_LOD0_FILENAME = "thor-lod0.bin"
FIT_LOD1_FILENAME = "thor-lod1.bin"
FIT_MATERIALS_FILENAME = "thor-materials.bin"
FIT_SOCKET_FILENAME = "thor-socket.json"

MAX_JSON_BYTES = 2 * 1024 * 1024
MAX_PACK_BYTES = 16 * 1024**3
COPY_CHUNK_BYTES = 1024 * 1024
MIN_DISK_HEADROOM_BYTES = 1024 * 1024

_SHA256_LOWER = re.compile(r"[0-9a-f]{64}\Z")
_WINDOWS_RESERVED_DEVICE = re.compile(
    r"(?:CON|CONIN\$|CONOUT\$|PRN|AUX|NUL|COM[0-9\u00b9\u00b2\u00b3]|LPT[0-9\u00b9\u00b2\u00b3])\Z",
    re.IGNORECASE,
)

LAUNCHER_DIR = Path(__file__).resolve().parents[1] / "remaster-launcher"


def _import_launcher_modules() -> tuple[Any, Any]:
    """Import sibling launcher validators without leaving sys.path modified."""
    launcher_dir = str(LAUNCHER_DIR)
    added = launcher_dir not in sys.path
    if added:
        sys.path.insert(0, launcher_dir)
    try:
        import prepared_mech_packs  # noqa: PLC0415
        import surface_materials  # noqa: PLC0415
    finally:
        if added and launcher_dir in sys.path:
            sys.path.remove(launcher_dir)
    return prepared_mech_packs, surface_materials


def _is_strict_int(value: Any) -> bool:
    """Return True for integers excluding bool."""
    return isinstance(value, int) and not isinstance(value, bool)


def _is_reparse_point(path: Path) -> bool:
    """Return True if path is a symlink, junction, or Windows reparse point."""
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    if reparse_flag:
        try:
            entry_stat = os.lstat(path)
        except OSError:
            return False
        if getattr(entry_stat, "st_file_attributes", 0) & reparse_flag:
            return True
    return False


def _reject_links(path: Path) -> None:
    """Fail closed if path or any existing ancestor is a link or reparse point."""
    absolute = path.absolute()
    for item in (absolute, *absolute.parents):
        if _is_reparse_point(item):
            raise ValueError(f"Links and reparse points are not allowed: {item}")


def _validate_relative_path(relative_path: Any) -> str:
    """Validate a pack-relative POSIX path matching launcher PackStorage rules."""
    if (
        not isinstance(relative_path, str)
        or not relative_path
        or len(relative_path) > 240
        or "\\" in relative_path
        or Path(relative_path).is_absolute()
    ):
        raise ValueError(f"Invalid relative pack path: {relative_path!r}")
    for segment in relative_path.split("/"):
        if (
            not segment
            or segment in (".", "..")
            or segment[-1] in ". "
            or any(ord(ch) < 32 or ch in '<>:"|?*' for ch in segment)
            or _WINDOWS_RESERVED_DEVICE.fullmatch(segment.split(".", 1)[0])
        ):
            raise ValueError(f"Unsafe relative pack path: {relative_path!r}")
    return relative_path


def _unique_json_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    """Reject duplicate keys while decoding JSON objects."""
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str) -> Any:
    """Reject non-standard JSON constants (NaN, Infinity, -Infinity)."""
    raise ValueError(f"Non-finite JSON constant is not allowed: {token!r}")


def _read_strict_json(path: Path, label: str) -> Any:
    """Read a bounded UTF-8 JSON file, rejecting links, duplicate keys, and NaN/Infinity."""
    _reject_links(path)
    if not path.is_file():
        raise FileNotFoundError(f"Missing {label}: {path}")
    raw = path.read_bytes()
    if len(raw) > MAX_JSON_BYTES:
        raise ValueError(f"{label} exceeds {MAX_JSON_BYTES} byte limit: {len(raw)}")
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{label} is not valid UTF-8") from exc
    return json.loads(
        text,
        object_pairs_hook=_unique_json_pairs,
        parse_constant=_reject_json_constant,
    )


def _serialize_canonical_json(data: Any) -> bytes:
    """Serialize JSON deterministically with sorted keys and LF line endings."""
    encoded = json.dumps(data, indent=2, sort_keys=True, allow_nan=False) + "\n"
    raw = encoded.encode("utf-8")
    if len(raw) > MAX_JSON_BYTES:
        raise ValueError(f"Serialized JSON exceeds {MAX_JSON_BYTES} byte limit: {len(raw)}")
    return raw


def canonical_manifest_sha256(manifest: dict[str, Any]) -> str:
    """Compute the canonical manifest digest matching pack_store.py.

    Excludes `version` and `description` and hashes compact sorted JSON.
    """
    filtered = {
        key: value for key, value in manifest.items() if key not in ("version", "description")
    }
    encoded = json.dumps(filtered, sort_keys=True, separators=(",", ":"), allow_nan=False).encode(
        "utf-8"
    )
    return hashlib.sha256(encoded).hexdigest()


def _hash_and_size_file(path: Path) -> tuple[str, int]:
    """Stream a file to compute its SHA-256 hex digest and exact byte length."""
    _reject_links(path)
    if not path.is_file():
        raise FileNotFoundError(f"Expected regular file: {path}")
    expected_stat_size = path.stat().st_size
    hasher = hashlib.sha256()
    total_bytes = 0
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(COPY_CHUNK_BYTES)
            if not chunk:
                break
            hasher.update(chunk)
            total_bytes += len(chunk)
    if total_bytes != expected_stat_size:
        raise ValueError(f"File size changed while reading: {path}")
    return hasher.hexdigest(), total_bytes


def _scan_pack_tree(root: Path) -> set[str]:
    """Walk a pack directory, rejecting links, case collisions, and non-regular files.

    Returns the exact set of on-disk POSIX relative file paths.
    """
    _reject_links(root)
    if not root.is_dir():
        raise FileNotFoundError(f"Pack directory not found: {root}")
    root_resolved = root.resolve(strict=True)
    discovered_files: set[str] = set()

    def walk(current: Path, rel_prefix: str) -> None:
        seen_names_casefold: set[str] = set()
        entries = list(os.scandir(current))
        if rel_prefix and not entries:
            raise ValueError(f"Unexpected empty directory in pack tree: {rel_prefix}")
        for entry in entries:
            folded = entry.name.casefold()
            if folded in seen_names_casefold:
                raise ValueError(
                    f"Case-colliding directory entry in {current}: {entry.name!r}"
                )
            seen_names_casefold.add(folded)

            entry_path = Path(entry.path)
            if _is_reparse_point(entry_path):
                raise ValueError(f"Links and reparse points are not allowed: {entry_path}")

            rel_posix = f"{rel_prefix}/{entry.name}" if rel_prefix else entry.name
            _validate_relative_path(rel_posix)

            resolved_entry = entry_path.resolve(strict=True)
            if not resolved_entry.is_relative_to(root_resolved):
                raise ValueError(f"Path escapes pack root: {entry_path}")

            if entry.is_dir(follow_symlinks=False):
                walk(entry_path, rel_posix)
            elif entry.is_file(follow_symlinks=False):
                discovered_files.add(rel_posix)
            else:
                raise ValueError(f"Unsupported non-regular filesystem entry: {entry_path}")

    walk(root, "")
    return discovered_files


def _validate_files_table(
    files: Any,
    registry_path: str,
) -> tuple[dict[str, dict[str, Any]], int]:
    """Validate manifest `files` table entries, path safety, and case-collision freedom."""
    if not isinstance(files, dict) or not files:
        raise ValueError("Manifest 'files' must be a non-empty object")

    seen_casefold: set[str] = {"pack.json"}
    ancestor_dirs_casefold: set[str] = set()
    total_bytes = 0

    for rel_path, entry in files.items():
        _validate_relative_path(rel_path)
        folded = rel_path.casefold()
        if folded in seen_casefold:
            raise ValueError(f"Colliding or reserved pack file path: {rel_path!r}")
        seen_casefold.add(folded)

        parts = rel_path.split("/")
        for depth in range(1, len(parts)):
            ancestor_dirs_casefold.add("/".join(parts[:depth]).casefold())

        if not isinstance(entry, dict):
            raise ValueError(f"Manifest file entry must be an object: {rel_path!r}")

        entry_keys = set(entry.keys())
        if rel_path == registry_path:
            if entry_keys != {"bytes", "sha256"}:
                raise ValueError(
                    f"Manifest file entry {rel_path!r} keys mismatch: "
                    f"expected ['bytes', 'sha256'], got {sorted(entry_keys)}"
                )
        elif entry_keys not in ({"bytes", "sha256"}, {"bytes", "sha256", "format"}):
            raise ValueError(
                f"Manifest file entry {rel_path!r} keys mismatch: "
                f"expected ['bytes', 'sha256'] or ['bytes', 'sha256', 'format'], "
                f"got {sorted(entry_keys)}"
            )

        byte_count = entry["bytes"]
        sha256_hex = entry["sha256"]
        if not _is_strict_int(byte_count) or byte_count < 0 or byte_count > MAX_PACK_BYTES:
            raise ValueError(f"Invalid byte count for {rel_path!r}: {byte_count!r}")
        if not isinstance(sha256_hex, str) or _SHA256_LOWER.fullmatch(sha256_hex) is None:
            raise ValueError(f"Invalid lowercase sha256 for {rel_path!r}: {sha256_hex!r}")
        if "format" in entry:
            fmt = entry["format"]
            if not isinstance(fmt, str) or not fmt:
                raise ValueError(f"Invalid format for {rel_path!r}: {fmt!r}")

        total_bytes += byte_count
        if total_bytes > MAX_PACK_BYTES:
            raise ValueError("Declared pack size exceeds maximum allowed bytes")

    for rel_path in files:
        if rel_path.casefold() in ancestor_dirs_casefold:
            raise ValueError(f"Pack file path collides with ancestor directory: {rel_path!r}")

    if registry_path not in files:
        raise ValueError(f"Manifest 'files' is missing registry entry {registry_path!r}")

    return files, total_bytes


def _validate_source_manifest(manifest: Any) -> tuple[dict[str, Any], dict[str, dict[str, Any]]]:
    """Validate the source 1.5.6 pack.json against all baseline invariants."""
    if not isinstance(manifest, dict):
        raise ValueError("Source pack.json must be a JSON object")

    schema_version = manifest.get("schema_version")
    if not _is_strict_int(schema_version) or schema_version != EXPECTED_SCHEMA_VERSION:
        raise ValueError(
            f"Expected schema_version {EXPECTED_SCHEMA_VERSION}, got {schema_version!r}"
        )

    if manifest.get("id") != EXPECTED_PACK_ID:
        raise ValueError(f"Expected pack id {EXPECTED_PACK_ID!r}, got {manifest.get('id')!r}")

    if manifest.get("version") != EXPECTED_SOURCE_VERSION:
        raise ValueError(
            f"Expected source version {EXPECTED_SOURCE_VERSION!r}, "
            f"got {manifest.get('version')!r}"
        )

    payload = manifest.get("native_payload")
    if not isinstance(payload, dict):
        raise ValueError("Source pack.json is missing 'native_payload' object")
    if payload.get("profile") != EXPECTED_PROFILE:
        raise ValueError(
            f"Expected native_payload.profile {EXPECTED_PROFILE!r}, "
            f"got {payload.get('profile')!r}"
        )
    if payload.get("registry") != EXPECTED_REGISTRY_PATH:
        raise ValueError(
            f"Expected native_payload.registry {EXPECTED_REGISTRY_PATH!r}, "
            f"got {payload.get('registry')!r}"
        )
    if payload.get("path_base") != EXPECTED_PATH_BASE:
        raise ValueError(
            f"Expected native_payload.path_base {EXPECTED_PATH_BASE!r}, "
            f"got {payload.get('path_base')!r}"
        )

    required_formats = payload.get("required_formats")
    if (
        not isinstance(required_formats, list)
        or any(not isinstance(item, str) or not item for item in required_formats)
        or "BWMESH6" not in required_formats
    ):
        raise ValueError(
            "Source native_payload.required_formats must be a string list including 'BWMESH6'"
        )

    required_capabilities = payload.get("required_capabilities")
    if not isinstance(required_capabilities, dict):
        raise ValueError("Source native_payload.required_capabilities must be an object")
    for cap_name, cap_version in required_capabilities.items():
        if not isinstance(cap_name, str) or not _is_strict_int(cap_version) or cap_version < 1:
            raise ValueError(
                f"Invalid capability requirement {cap_name!r}: {cap_version!r}"
            )

    files, total_bytes = _validate_files_table(manifest.get("files"), EXPECTED_REGISTRY_PATH)

    if len(files) != EXPECTED_SOURCE_FILE_COUNT:
        raise ValueError(
            f"Source declared file count mismatch: expected {EXPECTED_SOURCE_FILE_COUNT}, "
            f"got {len(files)}"
        )
    if total_bytes != EXPECTED_SOURCE_TOTAL_BYTES:
        raise ValueError(
            f"Source declared total bytes mismatch: expected {EXPECTED_SOURCE_TOTAL_BYTES}, "
            f"got {total_bytes}"
        )

    actual_canonical_sha = canonical_manifest_sha256(manifest)
    if actual_canonical_sha != EXPECTED_SOURCE_CANONICAL_SHA256:
        raise ValueError(
            f"Source canonical manifest digest mismatch: expected "
            f"{EXPECTED_SOURCE_CANONICAL_SHA256}, got {actual_canonical_sha}"
        )

    return manifest, files


def _verify_source_tree_and_hashes(
    source_dir: Path,
    files: dict[str, dict[str, Any]],
) -> None:
    """Verify exact file closure, sizes, and SHA-256 hashes of every declared source file."""
    disk_files = _scan_pack_tree(source_dir)
    expected_disk_files = {"pack.json"} | set(files.keys())

    missing_files = sorted(expected_disk_files - disk_files)
    if missing_files:
        raise ValueError(
            f"Source pack is missing declared file(s) (or case differs): {missing_files[:5]}"
        )
    extra_files = sorted(disk_files - expected_disk_files)
    if extra_files:
        raise ValueError(
            f"Source pack contains undeclared file(s): {extra_files[:5]}"
        )

    for rel_path in sorted(files):
        meta = files[rel_path]
        file_path = source_dir.joinpath(*rel_path.split("/"))
        actual_sha, actual_bytes = _hash_and_size_file(file_path)
        if actual_bytes != meta["bytes"]:
            raise ValueError(
                f"Source size mismatch for {rel_path!r}: "
                f"expected {meta['bytes']}, got {actual_bytes}"
            )
        if actual_sha != meta["sha256"]:
            raise ValueError(
                f"Source SHA-256 mismatch for {rel_path!r}: "
                f"expected {meta['sha256']}, got {actual_sha}"
            )


def _validate_source_registry(
    registry: Any,
    source_files: dict[str, dict[str, Any]],
) -> int:
    """Validate models/models.json structure and return the index of the Thor model entry."""
    if not isinstance(registry, dict):
        raise ValueError("Source models/models.json must be a JSON object")
    if (
        not _is_strict_int(registry.get("schema_version"))
        or registry.get("schema_version") != EXPECTED_SCHEMA_VERSION
    ):
        raise ValueError(
            f"Unsupported registry schema_version: {registry.get('schema_version')!r}"
        )
    if registry.get("payload_profile") != EXPECTED_PROFILE:
        raise ValueError(
            f"Unsupported registry payload_profile: {registry.get('payload_profile')!r}"
        )

    models = registry.get("models")
    if not isinstance(models, list) or len(models) != EXPECTED_MODEL_COUNT:
        got_count = len(models) if isinstance(models, list) else type(models).__name__
        raise ValueError(
            f"Expected {EXPECTED_MODEL_COUNT} models in registry, got {got_count}"
        )

    seen_ids: set[str] = set()
    thor_index: int | None = None

    for index, model in enumerate(models):
        if not isinstance(model, dict):
            raise ValueError(f"Registry models[{index}] must be an object")
        model_id = model.get("id")
        if not isinstance(model_id, str) or not model_id:
            raise ValueError(f"Registry models[{index}] has invalid id: {model_id!r}")
        if model_id in seen_ids:
            raise ValueError(f"Duplicate model id in registry: {model_id!r}")
        seen_ids.add(model_id)

        environment = model.get("environment")
        if not isinstance(environment, dict) or not environment:
            raise ValueError(f"Model {model_id!r} has invalid environment map")
        for env_key, payload_path in environment.items():
            if not isinstance(env_key, str) or not env_key:
                raise ValueError(f"Model {model_id!r} has invalid environment key: {env_key!r}")
            if not isinstance(payload_path, str) or payload_path not in source_files:
                raise ValueError(
                    f"Model {model_id!r} binding {env_key!r} references undeclared path "
                    f"{payload_path!r}"
                )
            if payload_path == EXPECTED_REGISTRY_PATH:
                raise ValueError(
                    f"Model {model_id!r} binding {env_key!r} must not point to registry"
                )

        required_formats = model.get("required_formats")
        if (
            not isinstance(required_formats, list)
            or not required_formats
            or any(not isinstance(item, str) or not item for item in required_formats)
        ):
            raise ValueError(f"Model {model_id!r} has invalid required_formats")

        if model_id == THOR_MODEL_ID:
            thor_index = index

    if thor_index is None:
        raise ValueError(f"Registry is missing required {THOR_MODEL_ID!r} model entry")

    thor_model = models[thor_index]
    if "thor_socket" in thor_model:
        raise ValueError("Source Thor model already declares thor_socket")

    thor_env = thor_model["environment"]
    for required_key, expected_format in (
        (THOR_MESH_KEY, "BWMESH2"),
        (THOR_LOD1_MESH_KEY, "BWMESH2"),
        (THOR_SURFACE_MATERIALS_KEY, "BWSFM1"),
        (THOR_TEXTURES_KEY, "BWTEX1"),
    ):
        if required_key not in thor_env:
            raise ValueError(f"Source Thor model is missing environment key {required_key!r}")
        bound_path = thor_env[required_key]
        bound_format = source_files[bound_path].get("format")
        if bound_format != expected_format:
            raise ValueError(
                f"Source Thor {required_key} format mismatch: "
                f"expected {expected_format!r}, got {bound_format!r}"
            )

    if "BWMESH2" not in thor_model["required_formats"]:
        raise ValueError("Source Thor required_formats must include 'BWMESH2'")

    headlights = thor_model.get("replacement_headlights")
    if not isinstance(headlights, dict):
        raise ValueError("Source Thor model is missing replacement_headlights object")
    if not isinstance(headlights.get("lamps"), list):
        raise ValueError("Source Thor replacement_headlights is missing lamps list")
    old_lod0_sha = source_files[thor_env[THOR_MESH_KEY]]["sha256"]
    headlight_mesh_sha = headlights.get("mesh_sha256")
    if not isinstance(headlight_mesh_sha, str) or headlight_mesh_sha.lower() != old_lod0_sha:
        raise ValueError(
            f"Source Thor replacement_headlights.mesh_sha256 mismatch: "
            f"expected {old_lod0_sha!r}, got {headlight_mesh_sha!r}"
        )

    return thor_index


def _load_fit_artifacts(fit_dir: Path) -> dict[str, Any]:
    """Read and validate the four fit_thor_arm.py artifacts from FIT."""
    _reject_links(fit_dir)
    if not fit_dir.is_dir():
        raise FileNotFoundError(f"FIT directory not found: {fit_dir}")

    fit_resolved = fit_dir.resolve(strict=True)
    paths = {
        "lod0": fit_dir / FIT_LOD0_FILENAME,
        "lod1": fit_dir / FIT_LOD1_FILENAME,
        "materials": fit_dir / FIT_MATERIALS_FILENAME,
        "socket": fit_dir / FIT_SOCKET_FILENAME,
    }

    for label, path in paths.items():
        _reject_links(path)
        if not path.is_file():
            raise FileNotFoundError(f"Missing FIT artifact ({label}): {path}")
        if not path.resolve(strict=True).is_relative_to(fit_resolved):
            raise ValueError(f"FIT artifact escapes FIT directory: {path}")

    lod0_bytes = paths["lod0"].read_bytes()
    lod1_bytes = paths["lod1"].read_bytes()
    materials_bytes = paths["materials"].read_bytes()
    socket_data = _read_strict_json(paths["socket"], FIT_SOCKET_FILENAME)

    if not lod0_bytes.startswith(b"BWMESH6\x00"):
        raise ValueError(f"{FIT_LOD0_FILENAME} does not have BWMESH6 magic")
    if not lod1_bytes.startswith(b"BWMESH6\x00"):
        raise ValueError(f"{FIT_LOD1_FILENAME} does not have BWMESH6 magic")
    if not materials_bytes.startswith(b"BWSFM1\x00\x00"):
        raise ValueError(f"{FIT_MATERIALS_FILENAME} does not have BWSFM1 magic")

    lod0_sha = hashlib.sha256(lod0_bytes).hexdigest()
    lod1_sha = hashlib.sha256(lod1_bytes).hexdigest()
    materials_sha = hashlib.sha256(materials_bytes).hexdigest()

    if lod0_sha == lod1_sha:
        raise ValueError("Fitted Thor LOD0 and LOD1 payloads must have distinct SHA-256 digests")

    return {
        "lod0_path": paths["lod0"],
        "lod1_path": paths["lod1"],
        "materials_path": paths["materials"],
        "lod0_bytes": lod0_bytes,
        "lod1_bytes": lod1_bytes,
        "materials_bytes": materials_bytes,
        "lod0_sha": lod0_sha,
        "lod1_sha": lod1_sha,
        "materials_sha": materials_sha,
        "socket_data": socket_data,
    }


def _build_updated_metadata(
    source_manifest: dict[str, Any],
    source_registry: dict[str, Any],
    thor_index: int,
    fit: dict[str, Any],
    source_dir: Path,
) -> tuple[dict[str, Any], dict[str, Any], bytes, bytes, set[str]]:
    """Build and validate updated models.json and pack.json without touching disk."""
    prepared_mech_packs, surface_materials = _import_launcher_modules()

    new_registry = copy.deepcopy(source_registry)
    new_manifest = copy.deepcopy(source_manifest)

    thor_model = new_registry["models"][thor_index]
    thor_env = thor_model["environment"]

    old_lod0_path = thor_env[THOR_MESH_KEY]
    old_lod1_path = thor_env[THOR_LOD1_MESH_KEY]
    old_materials_path = thor_env[THOR_SURFACE_MATERIALS_KEY]
    thor_textures_path = thor_env[THOR_TEXTURES_KEY]

    # Validate the fitted surface materials sidecar against fitted LOD0 and original Thor textures.
    source_textures_file = source_dir.joinpath(*thor_textures_path.split("/"))
    lod0_uv_identity = surface_materials.mesh_uv_identity(fit["lod0_bytes"])
    expected_batch_materials = surface_materials.texture_batch_materials_file(source_textures_file)
    surface_materials.read_surface_materials(
        fit["materials_bytes"],
        expected_asset_id="thor:close",
        expected_mesh_uv_hash=lod0_uv_identity,
        expected_batch_materials=expected_batch_materials,
    )

    new_lod0_path = f"payload/{fit['lod0_sha']}.bin"
    new_lod1_path = f"payload/{fit['lod1_sha']}.bin"
    new_materials_path = f"payload/{fit['materials_sha']}.bin"

    thor_env[THOR_MESH_KEY] = new_lod0_path
    thor_env[THOR_LOD1_MESH_KEY] = new_lod1_path
    thor_env[THOR_SURFACE_MATERIALS_KEY] = new_materials_path

    # Replace BWMESH2 with BWMESH6 in Thor's required_formats without duplicating BWMESH6.
    updated_formats: list[str] = []
    for fmt in thor_model["required_formats"]:
        candidate = "BWMESH6" if fmt == "BWMESH2" else fmt
        if candidate not in updated_formats:
            updated_formats.append(candidate)
    thor_model["required_formats"] = updated_formats

    thor_model["replacement_headlights"]["mesh_sha256"] = fit["lod0_sha"]
    thor_model["thor_socket"] = copy.deepcopy(fit["socket_data"])

    new_registry_bytes = _serialize_canonical_json(new_registry)
    new_registry_sha = hashlib.sha256(new_registry_bytes).hexdigest()

    # Retain any old Thor payload still referenced by another model or binding.
    referenced_payloads = {
        payload_path
        for model in new_registry["models"]
        for payload_path in model["environment"].values()
    }
    replaced_old_paths = {old_lod0_path, old_lod1_path, old_materials_path}
    obsolete_paths = replaced_old_paths - referenced_payloads

    new_files: dict[str, dict[str, Any]] = {}
    for rel_path, entry in source_manifest["files"].items():
        if rel_path in obsolete_paths:
            continue
        new_files[rel_path] = copy.deepcopy(entry)

    new_payload_entries = {
        new_lod0_path: {
            "bytes": len(fit["lod0_bytes"]),
            "sha256": fit["lod0_sha"],
            "format": "BWMESH6",
        },
        new_lod1_path: {
            "bytes": len(fit["lod1_bytes"]),
            "sha256": fit["lod1_sha"],
            "format": "BWMESH6",
        },
        new_materials_path: {
            "bytes": len(fit["materials_bytes"]),
            "sha256": fit["materials_sha"],
            "format": "BWSFM1",
        },
    }
    for rel_path, expected_entry in new_payload_entries.items():
        existing = new_files.get(rel_path)
        if existing is not None and existing != expected_entry:
            raise ValueError(
                f"Content-addressed path collision for {rel_path!r}: "
                f"existing={existing!r}, new={expected_entry!r}"
            )
        new_files[rel_path] = expected_entry

    new_files[EXPECTED_REGISTRY_PATH] = {
        "bytes": len(new_registry_bytes),
        "sha256": new_registry_sha,
    }

    new_manifest["version"] = TARGET_OUTPUT_VERSION
    new_manifest["native_payload"]["required_capabilities"][THOR_CAPABILITY_NAME] = (
        THOR_CAPABILITY_VERSION
    )
    new_manifest["files"] = new_files

    _validate_files_table(new_manifest["files"], EXPECTED_REGISTRY_PATH)

    # Validate thor_socket against the new manifest, capability, and fitted BWMESH6 files.
    prepared_mech_packs.validate_thor_socket(
        new_manifest,
        new_manifest["native_payload"],
        thor_model,
        (new_lod0_path, new_lod1_path),
        (fit["lod0_path"], fit["lod1_path"]),
    )

    new_manifest_bytes = _serialize_canonical_json(new_manifest)
    retained_source_paths = {
        rel_path
        for rel_path in source_manifest["files"]
        if rel_path != EXPECTED_REGISTRY_PATH
        and rel_path not in obsolete_paths
        and rel_path not in new_payload_entries
    }
    return (
        new_manifest,
        new_registry,
        new_manifest_bytes,
        new_registry_bytes,
        retained_source_paths,
    )


def _resolve_nonexistent_path(path: Path) -> Path:
    """Resolve an output path that does not exist yet via its nearest existing ancestor."""
    absolute = path.absolute()
    tail_parts: list[str] = []
    current = absolute
    while not current.exists():
        tail_parts.append(current.name)
        parent = current.parent
        if parent == current:
            break
        current = parent
    resolved_ancestor = current.resolve(strict=True)
    for part in reversed(tail_parts):
        resolved_ancestor = resolved_ancestor / part
    return resolved_ancestor


def _validate_output_target(
    output_dir: Path,
    source_dir: Path,
    fit_dir: Path,
    required_bytes: int,
) -> None:
    """Ensure OUTPUT is unused, link-free, non-overlapping, and has sufficient disk space."""
    _reject_links(output_dir)
    if output_dir.exists() or _is_reparse_point(output_dir):
        raise FileExistsError(f"Output directory already exists: {output_dir}")

    source_resolved = source_dir.resolve(strict=True)
    fit_resolved = fit_dir.resolve(strict=True)
    output_resolved = _resolve_nonexistent_path(output_dir)

    for label, other in (("source", source_resolved), ("fit", fit_resolved)):
        if (
            output_resolved == other
            or output_resolved.is_relative_to(other)
            or other.is_relative_to(output_resolved)
        ):
            raise ValueError(f"Output directory must not overlap {label} directory")

    # Find the nearest existing ancestor to query available disk space.
    disk_probe = output_dir.absolute().parent
    while not disk_probe.exists():
        parent = disk_probe.parent
        if parent == disk_probe:
            break
        disk_probe = parent
    _reject_links(disk_probe)

    headroom = max(MIN_DISK_HEADROOM_BYTES, required_bytes // 100)
    needed_bytes = required_bytes + headroom
    free_bytes = shutil.disk_usage(disk_probe).free
    if free_bytes < needed_bytes:
        raise OSError(
            f"Insufficient disk space at {disk_probe}: "
            f"need {needed_bytes} bytes, only {free_bytes} bytes free"
        )


def _copy_verified_file(
    src_path: Path,
    dst_path: Path,
    expected_sha256: str,
    expected_bytes: int,
) -> None:
    """Copy a file in chunks while verifying its exact byte count and SHA-256 digest."""
    _reject_links(src_path)
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    _reject_links(dst_path.parent)

    hasher = hashlib.sha256()
    copied_bytes = 0
    with src_path.open("rb") as reader, dst_path.open("xb") as writer:
        while True:
            chunk = reader.read(COPY_CHUNK_BYTES)
            if not chunk:
                break
            hasher.update(chunk)
            writer.write(chunk)
            copied_bytes += len(chunk)

    actual_sha = hasher.hexdigest()
    if copied_bytes != expected_bytes:
        raise ValueError(
            f"Byte count changed during copy of {src_path}: "
            f"expected {expected_bytes}, copied {copied_bytes}"
        )
    if actual_sha != expected_sha256:
        raise ValueError(
            f"SHA-256 changed during copy of {src_path}: "
            f"expected {expected_sha256}, copied {actual_sha}"
        )


def _write_verified_bytes(dst_path: Path, data: bytes, expected_sha256: str) -> None:
    """Write brand-new bytes exclusively and confirm digest matches before writing."""
    actual_sha = hashlib.sha256(data).hexdigest()
    if actual_sha != expected_sha256:
        raise ValueError(
            f"SHA-256 mismatch before writing {dst_path}: "
            f"expected {expected_sha256}, got {actual_sha}"
        )
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    _reject_links(dst_path.parent)
    with dst_path.open("xb") as writer:
        written = writer.write(data)
    if written != len(data):
        raise OSError(f"Short write to {dst_path}: wrote {written} of {len(data)} bytes")


def _verify_output_snapshot(
    output_dir: Path,
    expected_manifest: dict[str, Any],
    expected_registry: dict[str, Any],
    thor_index: int,
) -> None:
    """Re-read and verify the entire written output snapshot from disk."""
    prepared_mech_packs, surface_materials = _import_launcher_modules()

    output_files_on_disk = _scan_pack_tree(output_dir)
    expected_files = expected_manifest["files"]
    expected_disk_set = {"pack.json"} | set(expected_files.keys())
    if output_files_on_disk != expected_disk_set:
        raise ValueError("Output snapshot file closure mismatch after copy")

    written_manifest = _read_strict_json(output_dir / "pack.json", "output pack.json")
    if written_manifest != expected_manifest:
        raise ValueError("Output pack.json content mismatch after write")

    written_registry = _read_strict_json(
        output_dir.joinpath(*EXPECTED_REGISTRY_PATH.split("/")),
        "output models/models.json",
    )
    if written_registry != expected_registry:
        raise ValueError("Output models/models.json content mismatch after write")

    for rel_path in sorted(expected_files):
        meta = expected_files[rel_path]
        dst_path = output_dir.joinpath(*rel_path.split("/"))
        actual_sha, actual_bytes = _hash_and_size_file(dst_path)
        if actual_bytes != meta["bytes"]:
            raise ValueError(
                f"Post-copy size mismatch for {rel_path!r}: "
                f"expected {meta['bytes']}, got {actual_bytes}"
            )
        if actual_sha != meta["sha256"]:
            raise ValueError(
                f"Post-copy SHA-256 mismatch for {rel_path!r}: "
                f"expected {meta['sha256']}, got {actual_sha}"
            )

    thor_model = written_registry["models"][thor_index]
    thor_env = thor_model["environment"]
    prepared_mech_packs.validate_thor_socket(
        written_manifest,
        written_manifest["native_payload"],
        thor_model,
        (thor_env[THOR_MESH_KEY], thor_env[THOR_LOD1_MESH_KEY]),
        pack_root=output_dir,
    )

    written_mesh_path = output_dir.joinpath(*thor_env[THOR_MESH_KEY].split("/"))
    written_tex_path = output_dir.joinpath(*thor_env[THOR_TEXTURES_KEY].split("/"))
    written_mat_path = output_dir.joinpath(*thor_env[THOR_SURFACE_MATERIALS_KEY].split("/"))
    surface_materials.read_surface_materials_file(
        written_mat_path,
        expected_asset_id="thor:close",
        expected_mesh_uv_hash=surface_materials.mesh_uv_identity_file(written_mesh_path),
        expected_batch_materials=surface_materials.texture_batch_materials_file(written_tex_path),
    )


def update_thor_pack(source_dir: Path, fit_dir: Path, output_dir: Path) -> dict[str, Any]:
    """Rebuild a verified 1.5.6 model pack into an unused 1.5.7 raw output directory."""
    source_dir = Path(source_dir)
    fit_dir = Path(fit_dir)
    output_dir = Path(output_dir)

    _reject_links(source_dir)
    _reject_links(fit_dir)

    source_manifest_raw = _read_strict_json(source_dir / "pack.json", "source pack.json")
    source_manifest, source_files = _validate_source_manifest(source_manifest_raw)

    # Verify every declared source file's exact size and SHA-256 before copying.
    _verify_source_tree_and_hashes(source_dir, source_files)

    source_registry = _read_strict_json(
        source_dir.joinpath(*EXPECTED_REGISTRY_PATH.split("/")),
        "source models/models.json",
    )
    thor_index = _validate_source_registry(source_registry, source_files)

    fit = _load_fit_artifacts(fit_dir)

    (
        new_manifest,
        new_registry,
        new_manifest_bytes,
        new_registry_bytes,
        retained_source_paths,
    ) = _build_updated_metadata(
        source_manifest=source_manifest,
        source_registry=source_registry,
        thor_index=thor_index,
        fit=fit,
        source_dir=source_dir,
    )

    total_output_bytes = len(new_manifest_bytes) + sum(
        entry["bytes"] for entry in new_manifest["files"].values()
    )
    _validate_output_target(output_dir, source_dir, fit_dir, total_output_bytes)

    created_output = False
    try:
        output_dir.mkdir(parents=True, exist_ok=False)
        created_output = True
        _reject_links(output_dir)

        for rel_path in sorted(retained_source_paths):
            meta = new_manifest["files"][rel_path]
            src_path = source_dir.joinpath(*rel_path.split("/"))
            dst_path = output_dir.joinpath(*rel_path.split("/"))
            _copy_verified_file(src_path, dst_path, meta["sha256"], meta["bytes"])

        new_payload_writes = (
            (f"payload/{fit['lod0_sha']}.bin", fit["lod0_bytes"], fit["lod0_sha"]),
            (f"payload/{fit['lod1_sha']}.bin", fit["lod1_bytes"], fit["lod1_sha"]),
            (
                f"payload/{fit['materials_sha']}.bin",
                fit["materials_bytes"],
                fit["materials_sha"],
            ),
        )
        for rel_path, data, expected_sha in new_payload_writes:
            dst_path = output_dir.joinpath(*rel_path.split("/"))
            _write_verified_bytes(dst_path, data, expected_sha)

        registry_dst = output_dir.joinpath(*EXPECTED_REGISTRY_PATH.split("/"))
        _write_verified_bytes(
            registry_dst,
            new_registry_bytes,
            new_manifest["files"][EXPECTED_REGISTRY_PATH]["sha256"],
        )

        manifest_sha = hashlib.sha256(new_manifest_bytes).hexdigest()
        _write_verified_bytes(output_dir / "pack.json", new_manifest_bytes, manifest_sha)

        _verify_output_snapshot(output_dir, new_manifest, new_registry, thor_index)
    except Exception:
        if created_output and output_dir.exists():
            shutil.rmtree(output_dir, ignore_errors=True)
        raise

    return {
        "output_dir": str(output_dir),
        "version": new_manifest["version"],
        "file_count": len(new_manifest["files"]),
        "total_bytes": sum(entry["bytes"] for entry in new_manifest["files"].values()),
        "canonical_manifest_sha256": canonical_manifest_sha256(new_manifest),
        "thor_lod0_sha256": fit["lod0_sha"],
        "thor_lod1_sha256": fit["lod1_sha"],
        "thor_materials_sha256": fit["materials_sha"],
    }


def main(argv: list[str] | None = None) -> int:
    """CLI entrypoint: update_thor_pack.py SOURCE FIT OUTPUT."""
    parser = argparse.ArgumentParser(
        prog="update_thor_pack.py",
        description="Rebuild the 1.5.6 MW3 model pack into an unused 1.5.7 raw folder.",
    )
    parser.add_argument("source", type=Path, help="Verified 1.5.6 source pack root directory")
    parser.add_argument("fit", type=Path, help="FIT directory emitted by fit_thor_arm.py")
    parser.add_argument("output", type=Path, help="Unused destination directory for 1.5.7 pack")
    args = parser.parse_args(argv)

    summary = update_thor_pack(args.source, args.fit, args.output)
    print(
        f"Wrote {summary['output_dir']} (version {summary['version']}): "
        f"{summary['file_count']} files, {summary['total_bytes']} bytes, "
        f"canonical_sha256={summary['canonical_manifest_sha256']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
