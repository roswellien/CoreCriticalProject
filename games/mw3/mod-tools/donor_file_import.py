"""Ordinary-file donor model importer (.glb, .gltf, .obj, .stl, .fbx, .blend).

Produces an immutable project-owned donor run directory containing:
- `donor-import.json` (closed donor-import-v1 schema)
- `exterior.glb` (neutral GLB 2.0 geometry with materials, normals, UVs, weights)
- `skeleton.json` (closed donor-skeleton-v1 schema, when the source has a rig)
- `textures/` (copied approved local textures, when present)

Security & resource guarantees:
- All inputs and dependencies must be ordinary local paths without traversal,
  external absolute references, network/UNC paths, symlinks/reparse points,
  or case collisions.
- Source files are hashed before and after staging to detect concurrent edits.
- Work is staged in a sibling temp directory and published atomically to a new
  non-existent run directory; failures preserve all existing runs.
- Per-LOD 512 MiB budget (`Budget`: 1024 B/source corner + 256 B/prepared corner
  + image/other allocations) is enforced before writing outputs.
- Neutral GLB, glTF, OBJ/MTL and STL work without Blender (with built-in box UV
  projection and plain-colour fallback); .blend, .fbx and Blender UV generation
  require qualified Blender 5.2.2 and static .blend DNA scanning before launch.
"""

from __future__ import annotations

import hashlib
import io
import json
import math
import re
import shutil
import struct
import uuid
from pathlib import Path
from typing import Any, Callable
from urllib.parse import unquote

from donor_blend_scan import (
    WINDOWS_RESERVED_DEVICE_NAMES,
    BlendScanError,
    is_reparse_or_link,
    require_ordinary_local_file,
    scan_blend_dependencies,
)
from donor_blender_import import BlenderImportError, run_blender_import
from mech_model_converter.data import (
    Budget,
    ConversionError,
    identity,
    matrix,
    multiply,
    number,
    require,
    unique_pairs,
)
from mech_model_converter.glb import Glb

SUPPORTED_EXTENSIONS = (".glb", ".gltf", ".obj", ".stl", ".fbx", ".blend")
BLENDER_REQUIRED_EXTENSIONS = (".blend", ".fbx")
VALID_UV_GENERATIONS = ("box", "blender_smart_project", "none")

DEFAULT_PLAIN_COLOR = [0.7, 0.72, 0.75]
MAX_SOURCE_FILE_BYTES = 512 * 1024 * 1024
MAX_DEPENDENCIES = 4096
MAX_TEXT_LINE_BYTES = 65536
MAX_PREVIEW_BYTES = 64 * 1024 * 1024
MAX_SOCKETS = 1024
MAX_JOINTS = 4096
MAX_SCHEMA_MAGNITUDE = 1e12
MAX_RELATIVE_PATH_LEN = 1024
URL_SCHEME_RE = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*:")
FBX_UNSAFE_URI_RE = re.compile(r"^(?:[A-Za-z]:[\\/]|[A-Za-z][A-Za-z0-9+.-]*://|\\\\)")


class DonorFileImportError(ValueError):
    """Structured import error with a bridge context and user-facing detail."""

    def __init__(self, context: str, message: str) -> None:
        super().__init__(f"{context}: {message}")
        self.context = context
        self.detail = message


def _text_lines(path: Path):
    """Bound each text record before decoding or splitting it into Python objects."""
    if path.stat().st_size > MAX_SOURCE_FILE_BYTES:
        raise DonorFileImportError(path.name, "Text input exceeds 512 MiB limit.")
    with path.open("rb") as stream:
        while True:
            raw = stream.readline(MAX_TEXT_LINE_BYTES + 1)
            if not raw:
                return
            if len(raw) > MAX_TEXT_LINE_BYTES:
                raise DonorFileImportError(path.name, "Text record exceeds 64 KiB limit.")
            try:
                yield raw.decode("utf-8")
            except UnicodeDecodeError as error:
                raise DonorFileImportError(path.name, "Input is not valid UTF-8 text.") from error


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(1024 * 1024)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def _sanitize_stable_id(raw: str, prefix: str = "id") -> str:
    cleaned = re.sub(r"[^A-Za-z0-9_.-]", "_", raw.strip())
    if not cleaned or not re.match(r"^[A-Za-z0-9_]", cleaned):
        cleaned = f"{prefix}_{cleaned}" if cleaned else prefix
    return cleaned[:128]


def _make_unique_id(base: str, used: set[str], prefix: str = "id") -> str:
    candidate = _sanitize_stable_id(base, prefix=prefix)
    if candidate not in used:
        used.add(candidate)
        return candidate
    suffix = 2
    while True:
        trimmed = candidate[:120]
        next_id = f"{trimmed}_{suffix}"
        if next_id not in used:
            used.add(next_id)
            return next_id
        suffix += 1


def _require_ordinary_output_path(output: Path) -> Path:
    text = str(output)
    normalized = text.replace("\\", "/")
    if not output.is_absolute() or normalized.startswith("//") or text.startswith("\\\\"):
        raise DonorFileImportError("output", "Output must be an absolute local directory path.")
    if any(ord(ch) < 32 for ch in text):
        raise DonorFileImportError("output", "Output path contains control characters.")
    if output.exists() or is_reparse_or_link(output):
        raise DonorFileImportError(
            "output", f"Output run directory already exists; refusing to overwrite: {output.name}"
        )
    # Check existing ancestor chain for links/reparse points.
    current = Path(output.anchor)
    for part in output.parts[1:]:
        current = current / part
        if current.exists() or is_reparse_or_link(current):
            if is_reparse_or_link(current):
                raise DonorFileImportError("output", f"Output ancestor is a link: {current}")
    return output


def _validate_relative_dep(
    raw_uri: str, base_dir: Path, approved_root: Path, context: str
) -> tuple[Path, str]:
    """Validate and resolve a local relative dependency inside `approved_root`."""
    if not raw_uri or len(raw_uri) > MAX_RELATIVE_PATH_LEN or any(ord(ch) < 32 for ch in raw_uri):
        raise DonorFileImportError(
            context, "Dependency path is empty or contains control characters."
        )
    decoded = unquote(raw_uri)
    if URL_SCHEME_RE.match(decoded):
        if re.match(r"^[A-Za-z]:", decoded):
            raise DonorFileImportError(
                context, f"Absolute or drive-rooted dependency refused: {raw_uri}"
            )
        raise DonorFileImportError(context, f"External or data URI refused: {raw_uri}")
    if decoded.startswith(("/", "\\")) or ":" in decoded:
        raise DonorFileImportError(
            context, f"Absolute or drive-rooted dependency refused: {raw_uri}"
        )
    normalized = decoded.replace("\\", "/")
    segments = normalized.split("/")
    if any(seg in ("", ".", "..") for seg in segments):
        raise DonorFileImportError(context, f"Path traversal refused in dependency: {raw_uri}")
    for seg in segments:
        if (
            seg.endswith((".", " "))
            or seg.split(".", 1)[0].upper() in WINDOWS_RESERVED_DEVICE_NAMES
        ):
            raise DonorFileImportError(
                context, f"Unsafe or reserved Windows path segment refused: {raw_uri}"
            )

    candidate = base_dir.joinpath(*segments)
    try:
        require_ordinary_local_file(candidate, context)
    except BlendScanError as error:
        raise DonorFileImportError(context, error.detail) from error

    resolved_root = approved_root.resolve()
    resolved_candidate = candidate.resolve()
    try:
        resolved_candidate.relative_to(resolved_root)
    except ValueError as error:
        raise DonorFileImportError(
            context, f"Dependency escapes approved source directory: {raw_uri}"
        ) from error

    # Preserve referenced segment casing relative to approved_root so
    # case-collision checks trigger reliably on case-insensitive filesystems.
    base_rel = base_dir.resolve().relative_to(resolved_root)
    logical_rel = base_rel.joinpath(*segments).as_posix()
    if len(f"textures/{logical_rel}") > MAX_RELATIVE_PATH_LEN:
        raise DonorFileImportError(
            context,
            f"Dependency relative path exceeds {MAX_RELATIVE_PATH_LEN} character schema limit.",
        )
    return resolved_candidate, logical_rel


def _read_strict_json(path: Path, context: str, limit: int = 8 * 1024 * 1024) -> Any:
    if path.stat().st_size > limit:
        raise DonorFileImportError(context, "JSON file exceeds size limit.")
    try:
        return json.loads(
            path.read_text(encoding="utf-8"),
            object_pairs_hook=unique_pairs,
            parse_constant=lambda val: number(float(val), context),
        )
    except (ConversionError, ValueError, UnicodeDecodeError) as error:
        raise DonorFileImportError(context, f"Malformed JSON: {error}") from error


def _validate_plain_color(plain_color: list[float] | None) -> list[float] | None:
    if plain_color is None:
        return None
    if not isinstance(plain_color, list) or len(plain_color) != 3:
        raise DonorFileImportError(
            "import_settings", "plain_color must be 3 RGB numbers in [0, 1]."
        )
    result: list[float] = []
    for channel in plain_color:
        if (
            type(channel) not in (int, float)
            or not math.isfinite(channel)
            or not (0.0 <= float(channel) <= 1.0)
        ):
            raise DonorFileImportError(
                "import_settings", "plain_color components must be finite numbers in [0, 1]."
            )
        result.append(float(channel))
    return result


def _validate_uv_generation(uv_generation: str | None) -> str | None:
    if uv_generation is None:
        return None
    if not isinstance(uv_generation, str) or uv_generation not in VALID_UV_GENERATIONS:
        raise DonorFileImportError(
            "import_settings",
            f"Unsupported uv_generation '{uv_generation}'; expected one of {VALID_UV_GENERATIONS}.",
        )
    return uv_generation


def _stage_files_with_toctou_check(
    file_entries: list[tuple[Path, str]],
    stage_source_dir: Path,
    *,
    expected_hashes: dict[str, str] | None = None,
    after_stage_hook: Callable[[Path], None] | None = None,
) -> dict[str, dict[str, Any]]:
    """Copy approved files into `stage_source_dir` while checking for case collisions and edits."""
    if len(file_entries) > MAX_DEPENDENCIES:
        raise DonorFileImportError(
            "staging", f"Too many dependency files (limit {MAX_DEPENDENCIES})."
        )

    seen_casefold: dict[str, str] = {}
    pre_hashes: list[tuple[Path, str, Path, str, int]] = []
    total_source_bytes = 0

    for src_path, rel_path in file_entries:
        if len(f"inputs/{rel_path}") > MAX_RELATIVE_PATH_LEN:
            raise DonorFileImportError(
                rel_path,
                f"Input relative path exceeds {MAX_RELATIVE_PATH_LEN} character schema limit.",
            )
        folded = rel_path.casefold()
        existing = seen_casefold.get(folded)
        if existing is not None and existing != rel_path:
            raise DonorFileImportError(
                "staging", f"Case collision between '{existing}' and '{rel_path}'."
            )
        if existing is not None:
            continue
        seen_casefold[folded] = rel_path

        try:
            require_ordinary_local_file(src_path, rel_path)
        except BlendScanError as error:
            raise DonorFileImportError("staging", error.detail) from error

        size = src_path.stat().st_size
        if size > MAX_SOURCE_FILE_BYTES:
            raise DonorFileImportError(rel_path, "Source file exceeds 512 MiB limit.")
        total_source_bytes += size
        if total_source_bytes > MAX_SOURCE_FILE_BYTES:
            raise DonorFileImportError("staging", "Combined input/dependency bytes exceed 512 MiB.")
        digest_before = _sha256_file(src_path)
        if expected_hashes is not None and rel_path in expected_hashes:
            if digest_before != expected_hashes[rel_path]:
                raise DonorFileImportError(
                    rel_path, "Source file changed between discovery and staging; import aborted."
                )

        dest_path = stage_source_dir.joinpath(*rel_path.split("/"))
        dest_path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src_path, dest_path)
        pre_hashes.append((src_path, rel_path, dest_path, digest_before, size))

    if after_stage_hook is not None:
        after_stage_hook(stage_source_dir)

    inputs_manifest: dict[str, dict[str, Any]] = {}
    used_ids: set[str] = set()
    for src_path, rel_path, dest_path, digest_before, size_before in pre_hashes:
        staged_digest = _sha256_file(dest_path)
        if staged_digest != digest_before or dest_path.stat().st_size != size_before:
            raise DonorFileImportError(
                rel_path, "Source bytes changed during staging; import aborted."
            )
        if not src_path.is_file() or is_reparse_or_link(src_path):
            raise DonorFileImportError(
                rel_path, "Source file changed or became a link during staging."
            )
        digest_after = _sha256_file(src_path)
        if digest_after != digest_before:
            raise DonorFileImportError(
                rel_path, "Source file was modified during staging; import aborted."
            )
        entry_id = _make_unique_id(rel_path.replace("/", "_"), used_ids, prefix="input")
        inputs_manifest[entry_id] = {
            "path": f"inputs/{rel_path}",
            "sha256": staged_digest,
            "bytes": size_before,
        }
    return inputs_manifest


def _copy_verified_inputs_to_publish(
    inputs_manifest: dict[str, dict[str, Any]],
    stage_source_dir: Path,
    stage_publish_dir: Path,
) -> None:
    """Copy already-verified staged sources/dependencies into `publish/inputs/`."""
    seen_casefold: dict[str, str] = {}
    for entry in inputs_manifest.values():
        publish_rel = entry["path"]
        assert publish_rel.startswith("inputs/")
        rel_path = publish_rel[len("inputs/") :]
        folded = publish_rel.casefold()
        existing = seen_casefold.get(folded)
        if existing is not None and existing != publish_rel:
            raise DonorFileImportError(
                "inputs",
                f"Case-insensitive input destination collision between '{existing}' "
                f"and '{publish_rel}'.",
            )
        seen_casefold[folded] = publish_rel

        staged_file = stage_source_dir.joinpath(*rel_path.split("/"))
        if not staged_file.is_file() or is_reparse_or_link(staged_file):
            raise DonorFileImportError(
                rel_path, "Verified staged input disappeared before publish."
            )
        dest_file = stage_publish_dir.joinpath(*publish_rel.split("/"))
        dest_file.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(staged_file, dest_file)
        copied_sha = _sha256_file(dest_file)
        if copied_sha != entry["sha256"] or dest_file.stat().st_size != entry["bytes"]:
            raise DonorFileImportError(
                rel_path, "Published input copy digest mismatch; import aborted."
            )


# ---------------------------------------------------------------------------
# Neutral GLB 2.0 writer (pure Python, zero external dependencies)
# ---------------------------------------------------------------------------


def _pad4(data: bytearray, pad_byte: bytes = b"\x00") -> None:
    rem = len(data) % 4
    if rem:
        data.extend(pad_byte * (4 - rem))


def _pack_floats(fmt: str, values: tuple[float, ...], context: str) -> bytes:
    try:
        packed = struct.pack(fmt, *values)
    except (OverflowError, struct.error) as error:
        raise DonorFileImportError(
            context, "Geometry value exceeds 32-bit floating-point range."
        ) from error
    return packed


def _build_glb_bytes(
    meshes_data: list[dict[str, Any]],
    materials_data: list[dict[str, Any]],
    *,
    scene_extras: dict[str, Any] | None = None,
) -> bytes:
    """Pack triangles, materials and extras into a valid GLB 2.0 binary."""
    binary = bytearray()
    buffer_views: list[dict[str, Any]] = []
    accessors: list[dict[str, Any]] = []
    gltf_meshes: list[dict[str, Any]] = []
    gltf_nodes: list[dict[str, Any]] = []
    scene_nodes: list[int] = []

    def append_buffer_view(raw: bytes) -> int:
        _pad4(binary)
        offset = len(binary)
        binary.extend(raw)
        bv_index = len(buffer_views)
        buffer_views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(raw)})
        return bv_index

    def add_accessor(
        raw: bytes,
        component_type: int,
        count: int,
        acc_type: str,
        *,
        min_vals: list[float] | None = None,
        max_vals: list[float] | None = None,
    ) -> int:
        bv_index = append_buffer_view(raw)
        acc: dict[str, Any] = {
            "bufferView": bv_index,
            "componentType": component_type,
            "count": count,
            "type": acc_type,
        }
        if min_vals is not None:
            acc["min"] = min_vals
        if max_vals is not None:
            acc["max"] = max_vals
        acc_index = len(accessors)
        accessors.append(acc)
        return acc_index

    gltf_materials: list[dict[str, Any]] = []
    mat_index_map: dict[str, int] = {}
    for mat in materials_data:
        name = mat["name"]
        color = mat.get("base_color", DEFAULT_PLAIN_COLOR)
        mat_index_map[name] = len(gltf_materials)
        gltf_materials.append(
            {
                "name": name,
                "pbrMetallicRoughness": {
                    "baseColorFactor": [float(color[0]), float(color[1]), float(color[2]), 1.0],
                    "metallicFactor": 0.1,
                    "roughnessFactor": 0.75,
                },
            }
        )
    if not gltf_materials:
        mat_index_map["default"] = 0
        gltf_materials.append(
            {
                "name": "default",
                "pbrMetallicRoughness": {
                    "baseColorFactor": [0.7, 0.72, 0.75, 1.0],
                    "metallicFactor": 0.1,
                    "roughnessFactor": 0.75,
                },
            }
        )

    for mesh_entry in meshes_data:
        primitives: list[dict[str, Any]] = []
        for prim in mesh_entry["primitives"]:
            positions: list[list[float]] = prim["positions"]
            normals: list[list[float]] = prim["normals"]
            uvs: list[list[float]] | None = prim.get("uvs")
            indices: list[int] = prim["indices"]
            vcount = len(positions)

            pos_bytes = bytearray()
            min_p = [float("inf"), float("inf"), float("inf")]
            max_p = [float("-inf"), float("-inf"), float("-inf")]
            for px, py, pz in positions:
                pos_bytes.extend(_pack_floats("<3f", (px, py, pz), mesh_entry["name"]))
                min_p[0] = min(min_p[0], px)
                min_p[1] = min(min_p[1], py)
                min_p[2] = min(min_p[2], pz)
                max_p[0] = max(max_p[0], px)
                max_p[1] = max(max_p[1], py)
                max_p[2] = max(max_p[2], pz)

            norm_bytes = bytearray()
            for nx, ny, nz in normals:
                norm_bytes.extend(_pack_floats("<3f", (nx, ny, nz), mesh_entry["name"]))

            attrs: dict[str, int] = {
                "POSITION": add_accessor(
                    bytes(pos_bytes), 5126, vcount, "VEC3", min_vals=min_p, max_vals=max_p
                ),
                "NORMAL": add_accessor(bytes(norm_bytes), 5126, vcount, "VEC3"),
            }
            if uvs is not None:
                uv_bytes = bytearray()
                for u, v in uvs:
                    # glTF V=0 is top; flip back from Blender/MW3 bottom-left convention on write.
                    uv_bytes.extend(_pack_floats("<2f", (u, 1.0 - v), mesh_entry["name"]))
                attrs["TEXCOORD_0"] = add_accessor(bytes(uv_bytes), 5126, vcount, "VEC2")

            idx_bytes = bytearray()
            if vcount <= 65535:
                for idx in indices:
                    idx_bytes.extend(struct.pack("<H", idx))
                idx_acc = add_accessor(bytes(idx_bytes), 5123, len(indices), "SCALAR")
            else:
                for idx in indices:
                    idx_bytes.extend(struct.pack("<I", idx))
                idx_acc = add_accessor(bytes(idx_bytes), 5125, len(indices), "SCALAR")

            mat_idx = mat_index_map.get(prim["material"], 0)
            prim_obj: dict[str, Any] = {
                "attributes": attrs,
                "indices": idx_acc,
                "material": mat_idx,
            }
            if prim.get("extras"):
                prim_obj["extras"] = prim["extras"]
            primitives.append(prim_obj)

        mesh_idx = len(gltf_meshes)
        mesh_obj: dict[str, Any] = {"name": mesh_entry["name"], "primitives": primitives}
        if mesh_entry.get("extras"):
            mesh_obj["extras"] = mesh_entry["extras"]
        gltf_meshes.append(mesh_obj)

        node_idx = len(gltf_nodes)
        node_obj: dict[str, Any] = {"name": mesh_entry["name"], "mesh": mesh_idx}
        gltf_nodes.append(node_obj)
        scene_nodes.append(node_idx)

    _pad4(binary)
    doc: dict[str, Any] = {
        "asset": {"version": "2.0", "generator": "Core Critical donor_file_import"},
        "scene": 0,
        "scenes": [{"name": "DonorScene", "nodes": scene_nodes}],
        "nodes": gltf_nodes,
        "meshes": gltf_meshes,
        "materials": gltf_materials,
        "buffers": [{"byteLength": len(binary)}],
        "bufferViews": buffer_views,
        "accessors": accessors,
    }
    if scene_extras:
        doc["scenes"][0]["extras"] = scene_extras

    json_bytes = bytearray(json.dumps(doc, separators=(",", ":"), allow_nan=False).encode("utf-8"))
    _pad4(json_bytes, b" ")

    total_length = 12 + 8 + len(json_bytes) + 8 + len(binary)
    out = bytearray()
    out.extend(struct.pack("<4sII", b"glTF", 2, total_length))
    out.extend(struct.pack("<II", len(json_bytes), 0x4E4F534A))
    out.extend(json_bytes)
    out.extend(struct.pack("<II", len(binary), 0x004E4942))
    out.extend(binary)
    return bytes(out)


# ---------------------------------------------------------------------------
# Geometry & topology helpers (connected islands, normals, box UVs, weights)
# ---------------------------------------------------------------------------


def _compute_face_normal(p0: list[float], p1: list[float], p2: list[float]) -> list[float]:
    ux, uy, uz = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
    vx, vy, vz = p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]
    nx = uy * vz - uz * vy
    ny = uz * vx - ux * vz
    nz = ux * vy - uy * vx
    length = math.sqrt(nx * nx + ny * ny + nz * nz)
    if not math.isfinite(length) or length <= 1e-12:
        return [0.0, 0.0, 1.0]
    return [nx / length, ny / length, nz / length]


def _quantize_pos(p: list[float]) -> tuple[int, int, int]:
    return (round(p[0] * 10000), round(p[1] * 10000), round(p[2] * 10000))


def _partition_connected_islands(
    triangles: list[tuple[list[float], list[float], list[float], list[float]]],
) -> list[list[int]]:
    """Group triangle indices into deterministic connected islands by shared vertices."""
    face_count = len(triangles)
    if face_count == 0:
        return []
    vertex_to_faces: dict[tuple[int, int, int], list[int]] = {}
    for face_idx, (p0, p1, p2, _) in enumerate(triangles):
        for pt in (p0, p1, p2):
            vertex_to_faces.setdefault(_quantize_pos(pt), []).append(face_idx)

    visited = [False] * face_count
    islands: list[list[int]] = []
    for start in range(face_count):
        if visited[start]:
            continue
        stack = [start]
        visited[start] = True
        component: list[int] = []
        while stack:
            current = stack.pop()
            component.append(current)
            p0, p1, p2, _ = triangles[current]
            for pt in (p0, p1, p2):
                for neighbor in vertex_to_faces[_quantize_pos(pt)]:
                    if not visited[neighbor]:
                        visited[neighbor] = True
                        stack.append(neighbor)
        component.sort()
        islands.append(component)
    islands.sort(key=lambda comp: comp[0])
    return islands


def _box_project_uvs(positions: list[list[float]], normals: list[list[float]]) -> list[list[float]]:
    """Deterministic finite tri-planar/box UV projection normalized to [0, 1]."""
    if not positions:
        return []
    min_x = min(p[0] for p in positions)
    max_x = max(p[0] for p in positions)
    min_y = min(p[1] for p in positions)
    max_y = max(p[1] for p in positions)
    min_z = min(p[2] for p in positions)
    max_z = max(p[2] for p in positions)
    span_x = max(max_x - min_x, 1e-6)
    span_y = max(max_y - min_y, 1e-6)
    span_z = max(max_z - min_z, 1e-6)

    uvs: list[list[float]] = []
    for pos, nrm in zip(positions, normals):
        ax, ay, az = abs(nrm[0]), abs(nrm[1]), abs(nrm[2])
        if az >= ax and az >= ay:
            u = (pos[0] - min_x) / span_x
            v = (pos[1] - min_y) / span_y
        elif ay >= ax and ay >= az:
            u = (pos[0] - min_x) / span_x
            v = (pos[2] - min_z) / span_z
        else:
            u = (pos[1] - min_y) / span_y
            v = (pos[2] - min_z) / span_z
        uvs.append([max(0.0, min(1.0, float(u))), max(0.0, min(1.0, float(v)))])
    return uvs


def _normalize_weights(
    joints: list[int], weights: list[float], context: str
) -> tuple[list[int], list[float]]:
    """Normalize skin weights so positive weights sum to 1 and strongest weight is preserved."""
    merged: dict[int, float] = {}
    for joint_idx, weight in zip(joints, weights):
        if not math.isfinite(weight) or weight < 0:
            raise DonorFileImportError(context, "Skin weights must be finite non-negative numbers.")
        if weight > 0:
            key = int(joint_idx)
            merged[key] = merged.get(key, 0.0) + float(weight)
    cleaned = list(merged.items())
    total = sum(w for _, w in cleaned)
    if total <= 0:
        raise DonorFileImportError(context, "Skinned vertex has zero total bone weight.")
    # Sort descending by weight so strongest influence is always slot 0 (deterministic).
    cleaned.sort(key=lambda item: (-item[1], item[0]))
    top4 = cleaned[:4]
    norm_total = sum(w for _, w in top4)
    out_j = [j for j, _ in top4]
    out_w = [w / norm_total for _, w in top4]
    while len(out_j) < 4:
        out_j.append(0)
        out_w.append(0.0)
    return out_j, out_w


def _validate_schema_matrix(values: list[float], context: str) -> list[float]:
    """Validate an affine row-major matrix and enforce the P01 schema [-1e12, 1e12] bound."""
    try:
        validated = matrix(values, context)
    except ConversionError as error:
        raise DonorFileImportError(context, str(error)) from error
    if any(abs(entry) > MAX_SCHEMA_MAGNITUDE for entry in validated):
        raise DonorFileImportError(
            context, f"Matrix entries exceed schema bound (+/-{MAX_SCHEMA_MAGNITUDE:g})."
        )
    return validated


def _validate_glb_before_staging(glb_path: Path) -> None:
    """Statically verify a GLB has no external buffers or images before staging/Blender."""
    try:
        reader = Glb(glb_path, Budget())
        require(
            not any(
                isinstance(image, dict) and "uri" in image for image in reader.doc.get("images", [])
            ),
            "GLB images",
            "external images unsupported in GLB; embed them or import local glTF sidecars",
        )
    except ConversionError as error:
        raise DonorFileImportError("glb", str(error)) from error


# ---------------------------------------------------------------------------
# Format-specific parsers & neutral importers
# ---------------------------------------------------------------------------


def _extract_glb_metadata_and_skeleton(
    glb_path: Path,
    run_id: str,
    budget: Budget,
    *,
    plain_color: list[float] | None = None,
    uv_generation: str | None = None,
) -> tuple[dict[str, Any], dict[str, Any] | None, dict[str, Any], dict[str, Any]]:
    """Validate a GLB via existing `Glb` reader and extract skeleton, sockets and summary."""
    try:
        preparation, reused_reader = _prepare_neutral_glb(
            glb_path, budget, plain_color, uv_generation
        )
        reader = reused_reader if reused_reader is not None else Glb(glb_path, budget, lazy_accessors=True)
    except ConversionError as error:
        raise DonorFileImportError("glb", str(error)) from error

    doc = reader.doc
    nodes = doc.get("nodes", [])
    meshes = doc.get("meshes", [])
    materials_list = doc.get("materials", [])

    total_prims = 0
    prims_with_uv = 0
    prims_with_material = 0
    for mesh_obj in meshes:
        if not isinstance(mesh_obj, dict):
            continue
        for prim in mesh_obj.get("primitives", []):
            if not isinstance(prim, dict):
                continue
            total_prims += 1
            attrs = prim.get("attributes", {})
            if isinstance(attrs, dict) and "TEXCOORD_0" in attrs:
                prims_with_uv += 1
            if "material" in prim and materials_list:
                prims_with_material += 1

    all_have_uvs = total_prims > 0 and prims_with_uv == total_prims
    any_uvs = prims_with_uv > 0
    has_materials = bool(materials_list) and prims_with_material > 0

    total_corners = 0
    material_names: list[str] = []
    object_names: list[str] = []
    try:
        scene = reader.scene(allow_missing_attributes=True)
    except ConversionError as error:
        raise DonorFileImportError("glb", str(error)) from error
    for obj in scene["objects"]:
        total_corners += len(obj["vertices"])
        if obj["material"] not in material_names:
            material_names.append(obj["material"])
        if obj["name"] not in object_names:
            object_names.append(obj["name"])

    # Import retains a source surface, not converter-prepared/native corners.
    # Conversion independently reserves both representations under its unchanged
    # 512 MiB per-LOD budget after the user has chosen any required reduction.

    worlds: dict[int, list[float]] = {}
    parents: dict[int, int | None] = {}

    def walk(idx: int, parent_idx: int | None, parent_mat: list[float]) -> None:
        node = nodes[idx]
        world = matrix(multiply(parent_mat, reader.local(node)), f"node {idx}")
        worlds[idx] = world
        parents[idx] = parent_idx
        for child in node.get("children", []):
            walk(child, idx, world)

    scene_obj = doc["scenes"][doc.get("scene", 0)]
    for root_idx in scene_obj.get("nodes", []):
        walk(root_idx, None, identity())

    basis = {
        "forward": "-Z",
        "up": "+Y",
        "storage": "row-major",
        "vectors": "column",
        "units": 1.0,
    }

    skeleton_doc: dict[str, Any] | None = None
    joint_node_to_id: dict[int, str] = {}
    skins = doc.get("skins", [])
    if not isinstance(skins, list):
        raise DonorFileImportError("skeleton", "glTF skins must be an array.")
    if len(skins) > 1:
        raise DonorFileImportError(
            "skeleton", "Multiple skins are unsupported; select one rig before importing."
        )
    if skins:
        skin = skins[0]
        if not isinstance(skin, dict) or skin.get("extensions"):
            raise DonorFileImportError("skeleton", "Unsupported or malformed glTF skin entry.")
        joint_nodes = skin.get("joints")
        if not isinstance(joint_nodes, list) or not (0 < len(joint_nodes) <= MAX_JOINTS):
            raise DonorFileImportError(
                "skeleton", f"Skin must list between 1 and {MAX_JOINTS} joint nodes."
            )
        for j_node in joint_nodes:
            if type(j_node) is not int or j_node not in worlds:
                raise DonorFileImportError(
                    "skeleton", "Skin joint node is invalid or outside scene."
                )
        if len(set(joint_nodes)) != len(joint_nodes):
            raise DonorFileImportError("skeleton", "Skin contains duplicate joint node indices.")
        try:
            binds = (
                reader.accessor(skin["inverseBindMatrices"], "MAT4")
                if "inverseBindMatrices" in skin
                else [identity()] * len(joint_nodes)
            )
        except ConversionError as error:
            raise DonorFileImportError("skeleton", str(error)) from error
        if len(binds) < len(joint_nodes):
            raise DonorFileImportError("skeleton", "Skin inverseBindMatrices count mismatch.")
        used_joint_ids: dict[str, str] = {}
        for j_node in joint_nodes:
            j_name = nodes[j_node].get("name") or f"joint_{j_node}"
            stable_id = _sanitize_stable_id(j_name, prefix="joint")
            if stable_id in used_joint_ids:
                raise DonorFileImportError(
                    "skeleton",
                    f"Duplicate or ambiguous stable joint ID '{stable_id}' "
                    f"(from '{used_joint_ids[stable_id]}' and '{j_name}').",
                )
            used_joint_ids[stable_id] = j_name
            joint_node_to_id[j_node] = stable_id

        joints_map: dict[str, Any] = {}
        for j_node, bind_col in zip(joint_nodes, binds):
            jid = joint_node_to_id[j_node]
            p_node = parents.get(j_node)
            parent_id = joint_node_to_id.get(p_node) if p_node is not None else None
            rest_mat = _validate_schema_matrix(worlds[j_node], f"joint {jid} rest")
            bind_row = _validate_schema_matrix(
                [bind_col[c * 4 + r] for r in range(4) for c in range(4)],
                f"joint {jid} inverse_bind",
            )
            joints_map[jid] = {
                "name": nodes[j_node].get("name") or jid,
                "parent": parent_id,
                "rest": rest_mat,
                "inverse_bind": bind_row,
            }
        _validate_skeleton_graph(joints_map)
        skeleton_doc = {
            "version": 1,
            "run": run_id,
            "basis": basis,
            "joints": joints_map,
            "sockets": {},
        }

    sockets: dict[str, Any] = {}
    used_socket_ids: set[str] = set()
    for idx, world in worlds.items():
        node = nodes[idx]
        explicit_kind = node.get("extras", {}).get("donorSocketKind") if isinstance(node.get("extras", {}), dict) else None
        if explicit_kind is not None and explicit_kind not in ("weapon", "cockpit-eye", "other"):
            raise DonorFileImportError("sockets", "Invalid explicit donor socket kind.")
        if "mesh" in node or (idx in joint_node_to_id and explicit_kind is None):
            continue
        raw_name = node.get("name", "")
        lowered = raw_name.lower()
        if not raw_name:
            continue
        if explicit_kind is not None:
            kind = explicit_kind
        elif "cockpit_eye" in lowered or "cockpit-eye" in lowered:
            kind = "cockpit-eye"
        elif any(tok in lowered for tok in ("weapon", "muzzle", "hardpoint")):
            kind = "weapon"
        elif "socket" in lowered:
            kind = "other"
        else:
            continue
        if len(sockets) >= MAX_SOCKETS:
            raise DonorFileImportError(
                "sockets", f"Socket count exceeds schema limit ({MAX_SOCKETS})."
            )
        sid = _make_unique_id(raw_name, used_socket_ids, prefix="socket")
        p_node = parents.get(idx)
        parent_joint = joint_node_to_id.get(idx) if idx in joint_node_to_id else joint_node_to_id.get(p_node)
        sockets[sid] = {
            "joint": parent_joint,
            "transform": _validate_schema_matrix(world, f"socket {sid} transform"),
            "kind": kind,
        }

    if skeleton_doc is not None:
        skeleton_doc["sockets"] = sockets

    summary = {
        "triangles": total_corners // 3,
        "materials": material_names,
        "objects": object_names,
        "has_rig": skeleton_doc is not None,
        "has_uvs": any_uvs,
        "missing_uvs": not all_have_uvs,
        "scene": scene,
        "preparation": preparation,
        "has_materials": has_materials,
        "reader": reader,
    }
    return basis, skeleton_doc, sockets, summary


def _prepare_neutral_glb(path: Path, budget: Budget, plain_color, uv_generation):
    """Preserve supplied attributes; normalize weights and apply selected missing-data fallbacks."""
    reader = Glb(path, budget, lazy_accessors=True)
    doc = reader.doc
    require(
        not any("uri" in image for image in doc.get("images", [])),
        "GLB images",
        "external images unsupported in GLB; embed them or import local glTF sidecars",
    )
    binary = bytearray(reader.binary)
    changed = False
    preparation = {"generated_uvs": False, "missing_materials": False, "missing_normals": False}
    meshes = doc.get("meshes", [])
    require(isinstance(meshes, list) and len(meshes) <= 4096, "meshes", "mesh budget exceeded")
    existing_material_names: set[str] = {
        m.get("name", f"material_{idx}")
        for idx, m in enumerate(doc.get("materials", []))
        if isinstance(m, dict)
    }

    def append_accessor(rows, kind, component=5126, *, count=None):
        nonlocal changed
        width = {"VEC2": 2, "VEC4": 4}[kind]
        row_count = len(rows) if count is None else count
        budget.allocate(row_count * width * 16 + 1024, "neutral attributes")
        _pad4(binary)
        start = len(binary)
        layout = "<" + ("f" if component == 5126 else "H") * width
        for row in rows:
            binary.extend(struct.pack(layout, *row))
        view_index = len(doc.setdefault("bufferViews", []))
        doc["bufferViews"].append(
            {"buffer": 0, "byteOffset": start, "byteLength": len(binary) - start}
        )
        index = len(doc.setdefault("accessors", []))
        doc["accessors"].append(
            {"bufferView": view_index, "componentType": component, "count": row_count, "type": kind}
        )
        changed = True
        return index

    for mesh in meshes:
        for primitive in mesh["primitives"]:
            attributes = primitive["attributes"]
            if "NORMAL" not in attributes:
                preparation["missing_normals"] = True
            if "material" not in primitive:
                preparation["missing_materials"] = True
                if plain_color is not None:
                    materials = doc.setdefault("materials", [])
                    material_index = len(materials)
                    fallback_name = _make_unique_id(
                        f"donor_fallback_{material_index}",
                        existing_material_names,
                        prefix="donor_fallback",
                    )
                    materials.append(
                        {
                            "name": fallback_name,
                            "pbrMetallicRoughness": {"baseColorFactor": [*plain_color, 1.0]},
                        }
                    )
                    primitive["material"] = material_index
                    changed = True
            if "WEIGHTS_0" in attributes:
                require("JOINTS_0" in attributes, "weights", "missing JOINTS_0")
                joints = reader.accessor(attributes["JOINTS_0"], "VEC4", (5121, 5123))
                weights = reader.accessor(attributes["WEIGHTS_0"], "VEC4", (5121, 5123, 5126), True)
                require(len(joints) == len(weights), "weights", "attribute count mismatch")
                # Already canonical float32 weights need neither a duplicate BIN nor
                # a second reader. Validate normalization, then compare the exact bytes
                # that append_accessor would write; no tolerance relaxes the contract.
                canonical = doc["accessors"][attributes["WEIGHTS_0"]]["componentType"] == 5126
                for joint_row, weight_row in zip(joints, weights):
                    normalized_joints, normalized_weights = _normalize_weights(
                        joint_row, weight_row, "weights"
                    )
                    if joint_row != normalized_joints or struct.pack(
                        "<4f", *weight_row
                    ) != struct.pack("<4f", *normalized_weights):
                        canonical = False
                if not canonical:
                    # Stream normalized rows; a scene-sized list of pairs would coexist
                    # with both decoded accessors and defeat their allocation reservations.
                    attributes["JOINTS_0"] = append_accessor(
                        (_normalize_weights(j, w, "weights")[0] for j, w in zip(joints, weights)),
                        "VEC4",
                        5123,
                        count=len(joints),
                    )
                    attributes["WEIGHTS_0"] = append_accessor(
                        (_normalize_weights(j, w, "weights")[1] for j, w in zip(joints, weights)),
                        "VEC4",
                        count=len(joints),
                    )
            if "TEXCOORD_0" not in attributes and uv_generation == "box":
                positions = reader.accessor(attributes["POSITION"], "VEC3")
                if "NORMAL" in attributes:
                    normals = reader.accessor(attributes["NORMAL"], "VEC3")
                else:
                    budget.allocate(len(positions) * 256, "projection normals")
                    normals = [[0.0, 0.0, 0.0] for _ in positions]
                    indices = (
                        [
                            row[0]
                            for row in reader.accessor(
                                primitive["indices"], "SCALAR", (5121, 5123, 5125)
                            )
                        ]
                        if "indices" in primitive
                        else list(range(len(positions)))
                    )
                    require(
                        primitive.get("mode", 4) == 4 and len(indices) % 3 == 0,
                        "UV projection",
                        "only triangles supported",
                    )
                    require(
                        all(0 <= index < len(positions) for index in indices),
                        "UV projection",
                        "invalid triangle index",
                    )
                    for start in range(0, len(indices), 3):
                        face = indices[start : start + 3]
                        face_normal = _compute_face_normal(*(positions[index] for index in face))
                        for index in face:
                            for axis in range(3):
                                normals[index][axis] += face_normal[axis]
                uvs = _box_project_uvs(positions, normals)
                attributes["TEXCOORD_0"] = append_accessor([[u, 1.0 - v] for u, v in uvs], "VEC2")
                preparation["generated_uvs"] = True
    if changed:
        _pad4(binary)
        doc["buffers"] = [{"byteLength": len(binary)}]
        json_bytes = bytearray(
            json.dumps(doc, separators=(",", ":"), allow_nan=False).encode("utf-8")
        )
        _pad4(json_bytes, b" ")
        budget.allocate(len(binary) * 2 + len(json_bytes) * 2, "neutral serialization")
        with path.open("wb") as stream:
            stream.write(struct.pack("<4sII", b"glTF", 2, 28 + len(json_bytes) + len(binary)))
            stream.write(struct.pack("<II", len(json_bytes), 0x4E4F534A))
            stream.write(json_bytes)
            stream.write(struct.pack("<II", len(binary), 0x004E4942))
            stream.write(binary)
    return preparation, (None if changed else reader)


def _write_preview(path: Path, scene: dict, budget: Budget):
    """Stream the validated world-space scene without a second scene-sized JSON string."""
    total = 0
    with path.open("wb") as stream:
        for chunk in json.JSONEncoder(allow_nan=False, separators=(",", ":")).iterencode(scene):
            encoded = chunk.encode("utf-8")
            total += len(encoded)
            require(total <= MAX_PREVIEW_BYTES, "preview", "preview exceeds 64 MiB budget")
            # iterencode emits bounded fragments directly to disk; no complete
            # output string or growing byte array coexists with the source scene.
            stream.write(encoded)
    return {"path": path.name, "sha256": _sha256_file(path), "bytes": total}


def _embedded_textures(reader: Glb, output: Path):
    """Inventory embedded images by their actual material slot and texture role."""
    images = reader.doc.get("images", [])
    require(len(images) <= 256, "textures", "image count exceeds 256")
    roles = {}
    for material in reader.doc.get("materials", []):
        material_id = _sanitize_stable_id(material.get("name", "unassigned"), "material")
        pbr = material.get("pbrMetallicRoughness", {})
        for reference, role in [
            (pbr.get("baseColorTexture"), "base-color"),
            (material.get("normalTexture"), "normal"),
            (pbr.get("metallicRoughnessTexture"), "other"),
        ]:
            if reference is not None:
                texture = reader.item("textures", reference["index"])
                image_index = texture["source"]
                reader.item("images", image_index)
                roles.setdefault(image_index, []).append((material_id, role))
    result = {}
    for index, image in enumerate(images):
        require(
            image.get("mimeType") in ("image/png", "image/jpeg"),
            "image",
            "unsupported embedded image type",
        )
        blob, _ = reader.view(image["bufferView"])
        extension = ".png" if image["mimeType"] == "image/png" else ".jpg"
        relative = f"textures/embedded/image_{index}{extension}"
        target = output / relative
        require(not target.exists(), "textures", "embedded texture destination collision")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(blob)
        for material_id, role in roles.get(index, [("unassigned", "other")]):
            key = _make_unique_id(f"image_{index}_{material_id}_{role}", set(result), "texture")
            result[key] = {
                "path": relative,
                "sha256": _sha256_file(target),
                "role": role,
                "material": material_id,
            }
    return result


def _validate_skeleton_graph(joints: dict[str, Any]) -> None:
    """Reject missing parents, cycles, and singular/non-affine matrices."""
    for jid, joint in joints.items():
        parent = joint["parent"]
        if parent is not None and parent not in joints:
            raise DonorFileImportError(
                "skeleton", f"Joint '{jid}' references missing parent '{parent}'."
            )
        matrix(joint["rest"], f"joint {jid} rest")
        matrix(joint["inverse_bind"], f"joint {jid} inverse_bind")

    for jid in joints:
        seen: set[str] = set()
        curr: str | None = jid
        while curr is not None:
            if curr in seen:
                raise DonorFileImportError(
                    "skeleton", f"Cycle detected in joint hierarchy at '{curr}'."
                )
            seen.add(curr)
            curr = joints[curr]["parent"]


def _pack_gltf_to_glb(staged_gltf: Path, budget: Budget) -> bytes:
    """Pack a staged .gltf and its local .bin buffers into a single GLB 2.0 binary."""
    doc = _read_strict_json(staged_gltf, staged_gltf.name)
    if not isinstance(doc, dict) or doc.get("asset", {}).get("version") != "2.0":
        raise DonorFileImportError(staged_gltf.name, "Unsupported glTF version; expected 2.0.")
    if doc.get("extensionsRequired"):
        raise DonorFileImportError(staged_gltf.name, "Required glTF extensions are unsupported.")

    buffers = doc.get("buffers", [])
    if not isinstance(buffers, list) or not buffers:
        raise DonorFileImportError(staged_gltf.name, "glTF must contain at least one buffer.")

    merged_bin = bytearray()
    buffer_offsets: list[int] = []
    for idx, buf in enumerate(buffers):
        if not isinstance(buf, dict) or "uri" not in buf:
            raise DonorFileImportError(staged_gltf.name, f"Buffer {idx} is missing a local uri.")
        uri = buf["uri"]
        if not isinstance(uri, str):
            raise DonorFileImportError(staged_gltf.name, f"Buffer {idx} uri must be a string.")
        buf_path, _ = _validate_relative_dep(
            uri, staged_gltf.parent, staged_gltf.parent, f"{staged_gltf.name} (buffer {idx})"
        )
        raw = buf_path.read_bytes()
        expected_len = buf.get("byteLength")
        if type(expected_len) is not int or expected_len < 0 or len(raw) < expected_len:
            raise DonorFileImportError(staged_gltf.name, f"Buffer {idx} byteLength mismatch.")
        _pad4(merged_bin)
        buffer_offsets.append(len(merged_bin))
        merged_bin.extend(raw[:expected_len])
        budget.allocate(expected_len, f"buffer {idx}")

    _pad4(merged_bin)

    # Rebase all bufferViews into the single embedded GLB buffer 0.
    packed_doc = json.loads(json.dumps(doc))
    packed_doc["buffers"] = [{"byteLength": len(merged_bin)}]
    for bv in packed_doc.get("bufferViews", []):
        b_idx = bv.get("buffer", 0)
        if type(b_idx) is not int or not (0 <= b_idx < len(buffer_offsets)):
            raise DonorFileImportError(staged_gltf.name, "bufferView references invalid buffer.")
        bv["buffer"] = 0
        bv["byteOffset"] = bv.get("byteOffset", 0) + buffer_offsets[b_idx]

    # Neutral GLB must stay self-contained when its source folder is later moved.
    for image in packed_doc.get("images", []):
        if "uri" not in image:
            continue
        image_path, _ = _validate_relative_dep(
            image["uri"], staged_gltf.parent, staged_gltf.parent, "image"
        )
        image_size = image_path.stat().st_size
        budget.allocate(image_size * 3 + 512, "embedded image")
        raw_image = image_path.read_bytes()
        if raw_image.startswith(b"\x89PNG\r\n\x1a\n"):
            mime_type = "image/png"
        elif raw_image.startswith(b"\xff\xd8"):
            mime_type = "image/jpeg"
        else:
            raise DonorFileImportError("image", "Only PNG and JPEG glTF images are supported.")
        _pad4(merged_bin)
        view_index = len(packed_doc.setdefault("bufferViews", []))
        packed_doc["bufferViews"].append(
            {"buffer": 0, "byteOffset": len(merged_bin), "byteLength": len(raw_image)}
        )
        merged_bin.extend(raw_image)
        image.pop("uri")
        image["bufferView"] = view_index
        image["mimeType"] = mime_type
    _pad4(merged_bin)
    packed_doc["buffers"][0]["byteLength"] = len(merged_bin)

    json_bytes = bytearray(
        json.dumps(packed_doc, separators=(",", ":"), allow_nan=False).encode("utf-8")
    )
    _pad4(json_bytes, b" ")
    total_len = 12 + 8 + len(json_bytes) + 8 + len(merged_bin)
    out = bytearray()
    out.extend(struct.pack("<4sII", b"glTF", 2, total_len))
    out.extend(struct.pack("<II", len(json_bytes), 0x4E4F534A))
    out.extend(json_bytes)
    out.extend(struct.pack("<II", len(merged_bin), 0x004E4942))
    out.extend(merged_bin)
    return bytes(out)


def _discover_gltf_dependencies(
    gltf_path: Path,
) -> tuple[list[tuple[Path, str]], list[tuple[str, str, str]]]:
    """Return approved local dependencies and image texture roles for a .gltf file."""
    doc = _read_strict_json(gltf_path, gltf_path.name)
    if not isinstance(doc, dict) or doc.get("asset", {}).get("version") != "2.0":
        raise DonorFileImportError(gltf_path.name, "Unsupported glTF version; expected 2.0.")
    if doc.get("extensionsRequired"):
        raise DonorFileImportError(gltf_path.name, "Required glTF extensions are unsupported.")
    if len(doc.get("buffers", [])) + len(doc.get("images", [])) >= MAX_DEPENDENCIES:
        raise DonorFileImportError(gltf_path.name, "glTF dependency budget exceeded.")

    approved_root = gltf_path.parent.resolve()
    deps: list[tuple[Path, str]] = [(gltf_path, gltf_path.name)]
    for idx, buf in enumerate(doc.get("buffers", [])):
        uri = buf.get("uri") if isinstance(buf, dict) else None
        if not isinstance(uri, str):
            raise DonorFileImportError(
                gltf_path.name, f"Buffer {idx} requires a local relative uri."
            )
        dep_path, rel = _validate_relative_dep(
            uri, gltf_path.parent, approved_root, f"buffer {idx}"
        )
        deps.append((dep_path, rel))

    textures_info: list[tuple[str, str, str]] = []
    for idx, img in enumerate(doc.get("images", [])):
        if isinstance(img, dict) and "uri" in img:
            uri = img["uri"]
            if not isinstance(uri, str):
                raise DonorFileImportError(gltf_path.name, f"Image {idx} uri must be a string.")
            dep_path, rel = _validate_relative_dep(
                uri, gltf_path.parent, approved_root, f"image {idx}"
            )
            deps.append((dep_path, rel))
            textures_info.append((rel, "base-color", "default"))
    return deps, textures_info


MTL_FILE_DIRECTIVES = frozenset({"bump", "norm", "disp", "decal", "refl"})
MTL_OPTION_ARG_COUNTS: dict[str, int] = {
    "-blendu": 1,
    "-blendv": 1,
    "-cc": 1,
    "-clamp": 1,
    "-mm": 2,
    "-bm": 1,
    "-boost": 1,
    "-imfchan": 1,
    "-type": 1,
    "-texres": 1,
    "-o": 3,
    "-s": 3,
    "-t": 3,
}


def _extract_mtl_map_path(rest: str, context: str) -> str:
    """Extract the file path from an MTL texture directive after stripping known options."""
    tokens = rest.split()
    idx = 0
    while idx < len(tokens) and tokens[idx].startswith("-"):
        opt = tokens[idx].lower()
        if opt in ("-o", "-s", "-t"):
            idx += 1
            consumed = 0
            while idx < len(tokens) and consumed < 3:
                try:
                    float(tokens[idx])
                except ValueError:
                    break
                idx += 1
                consumed += 1
            continue
        arg_count = MTL_OPTION_ARG_COUNTS.get(opt)
        if arg_count is None:
            raise DonorFileImportError(context, f"Unsupported MTL texture option '{tokens[idx]}'.")
        idx += 1 + arg_count
    if idx >= len(tokens):
        raise DonorFileImportError(context, "MTL texture directive is missing a file path.")
    return " ".join(tokens[idx:])


def _parse_mtl_file(
    mtl_path: Path, approved_root: Path
) -> tuple[dict[str, dict[str, Any]], list[tuple[Path, str]], list[tuple[str, str, str]]]:
    """Parse an OBJ .mtl sidecar and validate any referenced local texture maps."""
    materials: dict[str, dict[str, Any]] = {}
    deps: list[tuple[Path, str]] = []
    tex_refs: list[tuple[str, str, str]] = []
    current_name: str | None = None

    for raw_line in _text_lines(mtl_path):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 1)
        if len(parts) < 2:
            continue
        keyword, rest = parts[0], parts[1].strip()
        kw_lower = keyword.lower()
        if kw_lower == "newmtl":
            current_name = rest
            if current_name not in materials and len(materials) >= 4096:
                raise DonorFileImportError(mtl_path.name, "Material slot budget exceeded.")
            materials.setdefault(
                current_name, {"name": current_name, "base_color": list(DEFAULT_PLAIN_COLOR)}
            )
        elif current_name is not None and kw_lower == "kd":
            comps = rest.split()
            if len(comps) != 3:
                raise DonorFileImportError(mtl_path.name, "Expected three diffuse colour values.")
            try:
                rgb = [float(component) for component in comps]
            except ValueError as error:
                raise DonorFileImportError(mtl_path.name, "Invalid diffuse colour.") from error
            if not all(math.isfinite(component) and 0 <= component <= 1 for component in rgb):
                raise DonorFileImportError(
                    mtl_path.name, "Diffuse colour must be finite and in [0, 1]."
                )
            materials[current_name]["base_color"] = rgb
        elif kw_lower.startswith("map_") or kw_lower in MTL_FILE_DIRECTIVES:
            tex_path_str = _extract_mtl_map_path(rest, f"{mtl_path.name} ({keyword})")
            dep_path, rel = _validate_relative_dep(
                tex_path_str, mtl_path.parent, approved_root, f"{mtl_path.name} ({keyword})"
            )
            deps.append((dep_path, rel))
            if kw_lower == "map_kd":
                role = "base-color"
            elif kw_lower in ("map_bump", "bump", "norm"):
                role = "normal"
            else:
                role = "other"
            tex_refs.append((rel, role, current_name or "unassigned"))
            if len(deps) > MAX_DEPENDENCIES:
                raise DonorFileImportError(mtl_path.name, "Material dependency budget exceeded.")
    return materials, deps, tex_refs


def _discover_obj_dependencies(
    obj_path: Path,
) -> tuple[list[tuple[Path, str]], dict[str, dict[str, Any]], list[tuple[str, str, str]]]:
    """Scan an OBJ file for `mtllib` sidecars and their referenced textures."""
    approved_root = obj_path.parent.resolve()
    deps: list[tuple[Path, str]] = [(obj_path, obj_path.name)]
    materials: dict[str, dict[str, Any]] = {}
    tex_refs: list[tuple[str, str, str]] = []

    for raw_line in _text_lines(obj_path):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if parts[0].lower() == "mtllib":
            if len(parts) < 2:
                raise DonorFileImportError(obj_path.name, "mtllib directive is missing a filename.")
            for mtl_rel in parts[1:]:
                mtl_path, rel = _validate_relative_dep(
                    mtl_rel, obj_path.parent, approved_root, "mtllib"
                )
                deps.append((mtl_path, rel))
                parsed_mats, mtl_deps, mtl_tex = _parse_mtl_file(mtl_path, approved_root)
                materials.update(parsed_mats)
                deps.extend(mtl_deps)
                tex_refs.extend(mtl_tex)
                if len(deps) > MAX_DEPENDENCIES or len(materials) > 4096:
                    raise DonorFileImportError(
                        obj_path.name, "OBJ dependency/material budget exceeded."
                    )
    return deps, materials, tex_refs


def _import_obj_to_glb(
    staged_obj: Path,
    materials: dict[str, dict[str, Any]],
    budget: Budget,
    plain_color: list[float] | None,
    uv_generation: str | None,
) -> tuple[bytes, dict[str, Any]]:
    """Parse staged OBJ into neutral GLB, preserving materials, normals and UVs."""
    verts: list[list[float]] = []
    uvs: list[list[float]] = []
    norms: list[list[float]] = []

    current_obj = "mesh_0"
    current_mat = "default"
    # Group faces by (object_name, material_name)
    groups: dict[tuple[str, str], list[list[tuple[int, int | None, int | None]]]] = {}
    saw_uv = False

    def parse_index(token: str, total: int) -> int:
        try:
            idx = int(token)
        except ValueError as error:
            raise DonorFileImportError(
                staged_obj.name, f"Malformed OBJ face index: {token}"
            ) from error
        resolved = idx - 1 if idx > 0 else total + idx
        if not (0 <= resolved < total):
            raise DonorFileImportError(staged_obj.name, f"Face index out of range: {token}")
        return resolved

    def parse_floats(tokens: list[str], label: str) -> list[float]:
        try:
            vals = [float(tok) for tok in tokens]
        except ValueError as error:
            raise DonorFileImportError(staged_obj.name, f"Malformed OBJ {label} number.") from error
        if not all(math.isfinite(v) for v in vals):
            raise DonorFileImportError(staged_obj.name, f"Non-finite {label} in OBJ.")
        return vals

    for raw_line in _text_lines(staged_obj):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        cmd = parts[0]
        if cmd == "v" and len(parts) >= 4:
            vals = parse_floats(parts[1:4], "vertex position")
            budget.allocate(384, "OBJ positions")
            verts.append(vals)
        elif cmd == "vt" and len(parts) >= 3:
            vals = parse_floats(parts[1:3], "UV coordinate")
            budget.allocate(320, "OBJ UVs")
            uvs.append(vals)
        elif cmd == "vn" and len(parts) >= 4:
            vals = parse_floats(parts[1:4], "normal")
            budget.allocate(384, "OBJ normals")
            norms.append(vals)
        elif cmd in ("o", "g") and len(parts) >= 2:
            name_text = line.split(None, 1)[1].strip()
            budget.allocate(len(name_text) * 4 + 256, "OBJ names")
            current_obj = name_text
        elif cmd == "usemtl" and len(parts) >= 2:
            mat_text = line.split(None, 1)[1].strip()
            budget.allocate(len(mat_text) * 4 + 256, "OBJ material names")
            current_mat = mat_text
        elif cmd == "f" and len(parts) >= 4:
            # Reserve both representations before parsing/triangulating the polygon.
            budget.corners((len(parts) - 3) * 3, staged_obj.name, "source")
            budget.corners((len(parts) - 3) * 3, staged_obj.name, "prepared")
            face_corners: list[tuple[int, int | None, int | None]] = []
            for corner in parts[1:]:
                pieces = corner.split("/")
                vi = parse_index(pieces[0], len(verts))
                ti = parse_index(pieces[1], len(uvs)) if len(pieces) > 1 and pieces[1] else None
                ni = parse_index(pieces[2], len(norms)) if len(pieces) > 2 and pieces[2] else None
                if ti is not None:
                    saw_uv = True
                face_corners.append((vi, ti, ni))
            # Fan-triangulate polygons cleanly.
            for k in range(1, len(face_corners) - 1):
                if (current_obj, current_mat) not in groups and len(groups) >= 4096:
                    raise DonorFileImportError(staged_obj.name, "OBJ group budget exceeded.")
                groups.setdefault((current_obj, current_mat), []).append(
                    [face_corners[0], face_corners[k], face_corners[k + 1]]
                )

    if not groups:
        raise DonorFileImportError(staged_obj.name, "OBJ file contains no triangle faces.")

    meshes_by_name: dict[str, list[dict[str, Any]]] = {}
    used_mats: dict[str, dict[str, Any]] = {}
    face_counter = 0
    any_generated_uvs = False

    for (obj_name, mat_name), tris in groups.items():
        if mat_name not in used_mats:
            if mat_name in materials:
                used_mats[mat_name] = materials[mat_name]
            else:
                used_mats[mat_name] = {
                    "name": mat_name,
                    "base_color": list(plain_color or DEFAULT_PLAIN_COLOR),
                }
        positions: list[list[float]] = []
        out_normals: list[list[float]] = []
        out_uvs: list[list[float]] = []
        indices: list[int] = []
        missing_uv_in_group = False

        for tri in tris:
            p0, p1, p2 = verts[tri[0][0]], verts[tri[1][0]], verts[tri[2][0]]
            fallback_n = _compute_face_normal(p0, p1, p2)
            for vi, ti, ni in tri:
                indices.append(len(positions))
                positions.append(verts[vi])
                out_normals.append(norms[ni] if ni is not None else fallback_n)
                if ti is not None:
                    out_uvs.append(uvs[ti])
                else:
                    missing_uv_in_group = True
                    out_uvs.append([0.0, 0.0])
            face_counter += 1

        if missing_uv_in_group:
            if uv_generation == "box":
                final_uvs: list[list[float]] | None = _box_project_uvs(positions, out_normals)
                any_generated_uvs = True
            else:
                final_uvs = None
        else:
            final_uvs = out_uvs

        meshes_by_name.setdefault(obj_name, []).append(
            {
                "material": mat_name,
                "positions": positions,
                "normals": out_normals,
                "uvs": final_uvs,
                "indices": indices,
            }
        )

    meshes_data = [
        {"name": obj_name, "primitives": prims} for obj_name, prims in meshes_by_name.items()
    ]
    glb_bytes = _build_glb_bytes(
        meshes_data,
        list(used_mats.values()),
        scene_extras={"face_count": face_counter, "island_count": len(meshes_data)},
    )
    return glb_bytes, {
        "face_count": face_counter,
        "has_uvs": saw_uv or uv_generation == "box",
        "had_materials": all(material in materials for _, material in groups),
        "generated_uvs": any_generated_uvs,
        "object_count": len(meshes_data),
    }


def _parse_stl_triangles(
    stl_path: Path, budget: Budget
) -> list[tuple[list[float], list[float], list[float], list[float]]]:
    """Reserve triangles before expansion; stream both binary and ASCII records."""
    file_bytes = stl_path.stat().st_size
    triangles = []

    def facet_normal(values, first, second, third):
        length = math.hypot(*values)
        if length > 0:
            return [value / length for value in values]
        return _compute_face_normal(first, second, third)

    with stl_path.open("rb") as stream:
        header = stream.read(84)
        triangle_count = struct.unpack_from("<I", header, 80)[0] if len(header) == 84 else 0
        is_binary = triangle_count > 0 and 84 + 50 * triangle_count == file_bytes
        if is_binary:
            budget.corners(triangle_count * 3, stl_path.name, "source")
            budget.corners(triangle_count * 3, stl_path.name, "prepared")
            for index in range(triangle_count):
                record = stream.read(50)
                if len(record) != 50:
                    raise DonorFileImportError(stl_path.name, "Truncated binary STL.")
                values = struct.unpack("<12fH", record)
                if not all(math.isfinite(value) for value in values[:12]):
                    raise DonorFileImportError(stl_path.name, f"Non-finite STL triangle {index}.")
                first, second, third = [list(values[start : start + 3]) for start in (3, 6, 9)]
                triangles.append(
                    (first, second, third, facet_normal(values[:3], first, second, third))
                )
            return triangles

    current_vertices = []
    current_normal = [0.0, 0.0, 0.0]
    inside_facet = False
    for raw_line in _text_lines(stl_path):
        words = raw_line.strip().split()
        if not words:
            continue
        if words[:2] == ["facet", "normal"]:
            if inside_facet or len(words) != 5:
                raise DonorFileImportError(stl_path.name, "Malformed ASCII STL facet.")
            try:
                parsed_normal = [float(value) for value in words[2:]]
            except ValueError as error:
                raise DonorFileImportError(stl_path.name, "Malformed ASCII STL normal.") from error
            if not all(math.isfinite(value) for value in parsed_normal):
                raise DonorFileImportError(stl_path.name, "Non-finite ASCII STL normal.")
            current_normal = parsed_normal
            budget.corners(3, stl_path.name, "source")
            budget.corners(3, stl_path.name, "prepared")
            inside_facet = True
        elif words[0] == "vertex":
            if not inside_facet or len(words) != 4 or len(current_vertices) >= 3:
                raise DonorFileImportError(stl_path.name, "Malformed ASCII STL vertex.")
            try:
                point = [float(value) for value in words[1:]]
            except ValueError as error:
                raise DonorFileImportError(stl_path.name, "Malformed ASCII STL vertex.") from error
            if not all(math.isfinite(value) for value in point):
                raise DonorFileImportError(stl_path.name, "Non-finite ASCII STL vertex.")
            current_vertices.append(point)
        elif words[0] == "endfacet":
            if not inside_facet or len(current_vertices) != 3:
                raise DonorFileImportError(stl_path.name, "Incomplete ASCII STL facet.")
            first, second, third = current_vertices
            triangles.append(
                (first, second, third, facet_normal(current_normal, first, second, third))
            )
            current_vertices = []
            inside_facet = False
        elif words[0] not in ("solid", "endsolid", "outer", "endloop"):
            raise DonorFileImportError(stl_path.name, "Unsupported ASCII STL record.")
    if inside_facet or current_vertices or not triangles:
        raise DonorFileImportError(stl_path.name, "Incomplete STL or no triangle faces.")
    return triangles


def _import_stl_to_glb(
    staged_stl: Path,
    budget: Budget,
    plain_color: list[float],
    uv_generation: str,
) -> tuple[bytes, dict[str, Any]]:
    """Convert STL to neutral GLB with stable face/island IDs, plain colour and generated UVs."""
    triangles = _parse_stl_triangles(staged_stl, budget)
    islands = _partition_connected_islands(triangles)

    mat_name = "stl_plain_color"
    meshes_data: list[dict[str, Any]] = []
    island_ids: list[str] = []

    for island_idx, face_indices in enumerate(islands):
        island_id = f"island_{island_idx:03d}"
        island_ids.append(island_id)
        positions: list[list[float]] = []
        normals: list[list[float]] = []
        indices: list[int] = []
        face_ids: list[str] = []

        for face_idx in face_indices:
            p0, p1, p2, nrm = triangles[face_idx]
            base = len(positions)
            positions.extend([p0, p1, p2])
            normals.extend([nrm, nrm, nrm])
            indices.extend([base, base + 1, base + 2])
            face_ids.append(f"face_{face_idx:06d}")

        if uv_generation == "box":
            uvs: list[list[float]] | None = _box_project_uvs(positions, normals)
        elif uv_generation == "none":
            uvs = None
        else:
            raise DonorFileImportError(
                "uv_generation",
                f"UV generation method '{uv_generation}' is unavailable without Blender 5.2.2.",
            )

        meshes_data.append(
            {
                "name": island_id,
                "skinned": False,
                "extras": {"island_id": island_id, "face_ids": face_ids},
                "primitives": [
                    {
                        "material": mat_name,
                        "positions": positions,
                        "normals": normals,
                        "uvs": uvs,
                        "indices": indices,
                    }
                ],
            }
        )

    glb_bytes = _build_glb_bytes(
        meshes_data,
        [{"name": mat_name, "base_color": plain_color}],
        scene_extras={
            "face_count": len(triangles),
            "island_count": len(islands),
            "island_ids": island_ids,
        },
    )
    return glb_bytes, {
        "face_count": len(triangles),
        "island_count": len(islands),
        "island_ids": island_ids,
        "has_uvs": uv_generation != "none",
    }


# ---------------------------------------------------------------------------
# Static bounded FBX dependency scanner (Binary & ASCII, before Blender runs)
# ---------------------------------------------------------------------------

FBX_BINARY_MAGIC = b"Kaydara FBX Binary  \x00\x1a\x00"
FBX_MIN_BINARY_VERSION = 7100
FBX_MAX_BINARY_VERSION = 7700
MAX_FBX_NODES = 262_144
MAX_FBX_DEPTH = 64
MAX_FBX_PROPS_PER_NODE = 4096
MAX_FBX_TOTAL_PROPERTIES = 262_144
MAX_FBX_ASCII_BYTES = 64 * 1024 * 1024

FBX_SCALAR_SIZES: dict[int, int] = {
    ord("Y"): 2,
    ord("C"): 1,
    ord("I"): 4,
    ord("F"): 4,
    ord("D"): 8,
    ord("L"): 8,
}
FBX_ARRAY_SIZES: dict[int, int] = {
    ord("f"): 4,
    ord("d"): 8,
    ord("l"): 8,
    ord("i"): 4,
    ord("b"): 1,
}
FBX_PATH_NODE_NAMES = frozenset({"FileName", "Filename", "RelativeFilename", "Media"})
FBX_PATH_PROP_NAMES = frozenset(
    {"FileName", "Filename", "RelativeFilename", "Path", "ExternalFile", "TextureFile", "Media"}
)
FBX_BENIGN_PROP_TOKENS = frozenset(
    {"", "KString", "Url", "XRefUrl", "A", "A+", "U", "N", "H", "L", "C"}
)
FBX_FORBIDDEN_REF_NODES = frozenset({"XRef", "FileReference", "ExternalReference"})
FBX_ASCII_DIRECT_PATH_RE = re.compile(
    r'^\s*(FileName|Filename|RelativeFilename|Media)\s*:\s*"([^"]*)"'
)
FBX_ASCII_PROP_LINE_RE = re.compile(r"^\s*P\s*:")
FBX_ASCII_QUOTED_RE = re.compile(r'"([^"]*)"')
FBX_ASCII_FORBIDDEN_RE = re.compile(r"^\s*(XRef|FileReference|ExternalReference)\s*:")
FBX_ASCII_STRUCTURE_RE = re.compile(r'"(?:\\.|[^"\\])*"|;.*|[A-Za-z_][A-Za-z_0-9]*\s*:|[{}]')


def _fbx_is_source_provenance(parents: tuple[str, ...], property_name: str) -> bool:
    # Blender writes its source .blend here. The FBX importer does not open it;
    # texture paths and arbitrary properties must still pass dependency checks.
    return parents == ("FBXHeaderExtension", "SceneInfo", "Properties70") and property_name in {
        "Original|ApplicationNativeFile",
        "LastSaved|ApplicationNativeFile",
    }


def _fbx_is_media_relation(parents: tuple[str, ...], value: str, *, binary: bool) -> bool:
    # Texture.Media names a Video object, not a file. Only recognize the actual
    # FBX object-reference encoding; a Media field elsewhere remains a path.
    if parents != ("Objects", "Texture"):
        return False
    if binary:
        return value.endswith("\x00\x01Video") and value.count("\x00\x01") == 1
    return value.startswith("Video::")


def _fbx_ascii_update_parents(line: str, parents: list[str], context: str) -> None:
    """Track node scopes without counting braces in quoted strings or comments."""
    pending_name = ""
    for match in FBX_ASCII_STRUCTURE_RE.finditer(line):
        token = match.group()
        if token.startswith(";"):
            break
        if token.startswith('"'):
            continue
        if token.endswith(":"):
            pending_name = token[:-1].strip()
        elif token == "{":
            parents.append(pending_name)
            pending_name = ""
            if len(parents) > MAX_FBX_DEPTH:
                raise DonorFileImportError(context, "FBX node nesting exceeds safety limit.")
        elif token == "}":
            if not parents:
                raise DonorFileImportError(context, "Unbalanced ASCII FBX node scope.")
            parents.pop()


def _extract_fbx_binary_paths(data: bytes, context: str) -> list[tuple[str, str]]:
    """Statically parse binary FBX records and return `(field_name, raw_path)` pairs."""
    if len(data) < 27 or not data.startswith(FBX_BINARY_MAGIC):
        raise DonorFileImportError(context, "Invalid binary FBX header.")
    version = struct.unpack_from("<I", data, 23)[0]
    if not (FBX_MIN_BINARY_VERSION <= version <= FBX_MAX_BINARY_VERSION):
        raise DonorFileImportError(
            context,
            f"Unsupported binary FBX version {version}; supported range is "
            f"{FBX_MIN_BINARY_VERSION}-{FBX_MAX_BINARY_VERSION}.",
        )

    is_64 = version >= 7500
    hdr_fmt = "<QQQB" if is_64 else "<IIIB"
    hdr_size = struct.calcsize(hdr_fmt)
    sentinel_size = hdr_size
    total_len = len(data)
    extracted: list[tuple[str, str]] = []
    node_count = 0
    property_count = 0
    decoded_array_bytes = 0

    def read_properties(
        start: int, prop_end: int, num_props: int, node_name: str
    ) -> list[tuple[int, Any]]:
        nonlocal property_count, decoded_array_bytes
        property_count += num_props
        if property_count > MAX_FBX_TOTAL_PROPERTIES:
            raise DonorFileImportError(context, "FBX total property budget exceeded.")
        if num_props > MAX_FBX_PROPS_PER_NODE:
            raise DonorFileImportError(context, f"FBX node '{node_name}' exceeds property limit.")
        pos = start
        props: list[tuple[int, Any]] = []
        keep_values = node_name in FBX_PATH_NODE_NAMES or node_name == "P"
        for _ in range(num_props):
            if pos >= prop_end:
                raise DonorFileImportError(
                    context, f"Truncated property in FBX node '{node_name}'."
                )
            code = data[pos]
            pos += 1
            if code in FBX_SCALAR_SIZES:
                step = FBX_SCALAR_SIZES[code]
                if pos + step > prop_end:
                    raise DonorFileImportError(
                        context, f"Truncated scalar property in FBX node '{node_name}'."
                    )
                pos += step
                if keep_values:
                    props.append((code, None))
            elif code in FBX_ARRAY_SIZES:
                if pos + 12 > prop_end:
                    raise DonorFileImportError(
                        context, f"Truncated array header in FBX node '{node_name}'."
                    )
                arr_len, encoding, comp_len = struct.unpack_from("<III", data, pos)
                pos += 12
                decoded_array_bytes += arr_len * FBX_ARRAY_SIZES[code]
                if decoded_array_bytes > 512 * 1024 * 1024:
                    raise DonorFileImportError(context, "FBX decoded array budget exceeded.")
                if encoding not in (0, 1):
                    raise DonorFileImportError(
                        context,
                        f"Unsupported FBX array compression encoding ({encoding}) "
                        f"in '{node_name}'.",
                    )
                if encoding == 0 and comp_len != arr_len * FBX_ARRAY_SIZES[code]:
                    raise DonorFileImportError(
                        context, f"Inconsistent uncompressed FBX array length in '{node_name}'."
                    )
                if pos + comp_len > prop_end:
                    raise DonorFileImportError(
                        context, f"Truncated array payload in FBX node '{node_name}'."
                    )
                pos += comp_len
                if keep_values:
                    props.append((code, None))
            elif code in (ord("S"), ord("R")):
                if pos + 4 > prop_end:
                    raise DonorFileImportError(
                        context, f"Truncated string/raw header in FBX node '{node_name}'."
                    )
                str_len = struct.unpack_from("<I", data, pos)[0]
                pos += 4
                if pos + str_len > prop_end:
                    raise DonorFileImportError(
                        context, f"Truncated string/raw payload in FBX node '{node_name}'."
                    )
                if keep_values and code == ord("S"):
                    if str_len > 32767:
                        raise DonorFileImportError(context, "FBX reference string exceeds limit.")
                    text = data[pos : pos + str_len].decode("utf-8", errors="surrogateescape")
                    props.append((code, text))
                elif keep_values:
                    props.append((code, None))
                pos += str_len
            else:
                raise DonorFileImportError(
                    context, f"Unsupported FBX property type code 0x{code:02x} in '{node_name}'."
                )
        if pos != prop_end:
            raise DonorFileImportError(
                context, f"FBX property list length mismatch in node '{node_name}'."
            )
        return props

    def walk_nodes(start: int, limit: int, depth: int, parents: tuple[str, ...]) -> None:
        nonlocal node_count
        if depth > MAX_FBX_DEPTH:
            raise DonorFileImportError(
                context, f"FBX node nesting exceeds limit ({MAX_FBX_DEPTH})."
            )
        pos = start
        while pos < limit:
            if pos + hdr_size > limit:
                raise DonorFileImportError(context, "Truncated binary FBX node record.")
            end_offset, num_props, prop_list_len, name_len = struct.unpack_from(hdr_fmt, data, pos)
            if end_offset == 0 and num_props == 0 and prop_list_len == 0 and name_len == 0:
                return
            node_count += 1
            if node_count > MAX_FBX_NODES:
                raise DonorFileImportError(context, "FBX node count exceeds safety limit.")
            name_start = pos + hdr_size
            prop_start = name_start + name_len
            prop_end = prop_start + prop_list_len
            if end_offset <= pos or end_offset > limit or prop_end > end_offset:
                raise DonorFileImportError(context, "Corrupt binary FBX node bounds.")
            node_name = data[name_start:prop_start].decode("ascii", errors="replace")
            if node_name in FBX_FORBIDDEN_REF_NODES:
                raise DonorFileImportError(
                    context, f"Unsupported external FBX reference node '{node_name}' refused."
                )
            props = read_properties(prop_start, prop_end, num_props, node_name)
            if len(extracted) > MAX_DEPENDENCIES:
                raise DonorFileImportError(context, "FBX dependency budget exceeded.")
            if node_name in FBX_PATH_NODE_NAMES:
                for pcode, pval in props:
                    if pcode == ord("S") and isinstance(pval, str) and pval.strip():
                        if node_name != "Media" or not _fbx_is_media_relation(
                            parents, pval, binary=True
                        ):
                            extracted.append((node_name, pval))
            elif node_name == "P" and len(props) >= 2:
                pname = props[0][1]
                is_path_prop = isinstance(pname, str) and pname in FBX_PATH_PROP_NAMES
                for prop_idx, (pcode, pval) in enumerate(props[1:], start=1):
                    if pcode != ord("S") or not isinstance(pval, str):
                        continue
                    stripped = pval.strip()
                    if not stripped:
                        continue
                    if is_path_prop and (prop_idx >= 4 or stripped not in FBX_BENIGN_PROP_TOKENS):
                        extracted.append((f"P:{pname}", pval))
                    elif FBX_UNSAFE_URI_RE.match(stripped) and not (
                        prop_idx == 4
                        and len(props) == 5
                        and _fbx_is_source_provenance(parents, pname)
                        and [value for _, value in props[1:4]] == ["KString", "", ""]
                    ):
                        raise DonorFileImportError(
                            context, f"Absolute or network FBX property value refused: {pval}"
                        )

            if prop_end < end_offset:
                if end_offset - prop_end < sentinel_size:
                    raise DonorFileImportError(
                        context, f"Malformed nested FBX block in '{node_name}'."
                    )
                walk_nodes(prop_end, end_offset, depth + 1, (*parents, node_name))
            pos = end_offset
        raise DonorFileImportError(
            context, "Truncated binary FBX: missing terminating null record."
        )

    walk_nodes(27, total_len, 0, ())
    return extracted


def _extract_fbx_ascii_paths(data: bytes, context: str) -> list[tuple[str, str]]:
    """Statically scan ASCII FBX text records for external file references."""
    if len(data) > MAX_FBX_ASCII_BYTES:
        raise DonorFileImportError(context, "ASCII FBX exceeds 64 MiB static scan limit.")
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as error:
        raise DonorFileImportError(
            context, "Unsupported FBX encoding or corrupt binary content."
        ) from error

    if "FBXHeaderExtension:" not in text[:8192] and not text.lstrip().startswith("; FBX"):
        raise DonorFileImportError(context, "Unrecognized FBX header or unsupported compression.")

    extracted: list[tuple[str, str]] = []
    parents: list[str] = []
    lines = io.StringIO(text)
    while True:
        raw_line = lines.readline(MAX_TEXT_LINE_BYTES + 1)
        if not raw_line:
            break
        if len(raw_line) > MAX_TEXT_LINE_BYTES:
            raise DonorFileImportError(context, "FBX text record exceeds 64 KiB limit.")
        if len(extracted) >= MAX_DEPENDENCIES:
            raise DonorFileImportError(context, "FBX dependency budget exceeded.")
        if FBX_ASCII_FORBIDDEN_RE.match(raw_line):
            raise DonorFileImportError(
                context, "Unsupported external FBX reference section refused."
            )
        direct_match = FBX_ASCII_DIRECT_PATH_RE.match(raw_line)
        if direct_match is not None:
            field_name, value = direct_match.group(1), direct_match.group(2)
            if value.strip() and (
                field_name != "Media"
                or not _fbx_is_media_relation(tuple(parents), value, binary=False)
            ):
                extracted.append((field_name, value))
        elif FBX_ASCII_PROP_LINE_RE.match(raw_line):
            quoted = FBX_ASCII_QUOTED_RE.findall(raw_line)
            if len(quoted) >= 2:
                prop_name = quoted[0]
                is_path_prop = prop_name in FBX_PATH_PROP_NAMES
                for q_idx, q_val in enumerate(quoted[1:], start=1):
                    stripped = q_val.strip()
                    if not stripped:
                        continue
                    if is_path_prop and (q_idx >= 4 or stripped not in FBX_BENIGN_PROP_TOKENS):
                        extracted.append((f"P:{prop_name}", q_val))
                    elif FBX_UNSAFE_URI_RE.match(stripped) and not (
                        q_idx == 4
                        and len(quoted) == 5
                        and _fbx_is_source_provenance(tuple(parents), prop_name)
                        and quoted[1:4] == ["KString", "", ""]
                    ):
                        raise DonorFileImportError(
                            context, f"Absolute or network FBX property value refused: {q_val}"
                        )
        _fbx_ascii_update_parents(raw_line, parents, context)
    if parents:
        raise DonorFileImportError(context, "Unbalanced ASCII FBX node scope.")
    return extracted


def _discover_fbx_dependencies(
    fbx_path: Path,
) -> tuple[list[tuple[Path, str]], list[tuple[str, str, str]]]:
    """Statically validate an FBX file and discover approved relative sidecars before Blender."""
    context = fbx_path.name
    size = fbx_path.stat().st_size
    if size == 0:
        raise DonorFileImportError(context, "FBX file is empty.")
    if size > 128 * 1024 * 1024:
        raise DonorFileImportError(context, "FBX exceeds the 128 MiB static scan byte budget.")
    raw = fbx_path.read_bytes()

    if raw.startswith(FBX_BINARY_MAGIC):
        raw_refs = _extract_fbx_binary_paths(raw, context)
    else:
        raw_refs = _extract_fbx_ascii_paths(raw, context)

    approved_root = fbx_path.parent.resolve()
    deps: list[tuple[Path, str]] = [(fbx_path, fbx_path.name)]
    texture_refs: list[tuple[str, str, str]] = []
    seen_casefold: dict[str, str] = {}

    for field_name, raw_ref in raw_refs:
        dep_path, rel = _validate_relative_dep(
            raw_ref, fbx_path.parent, approved_root, f"{context} ({field_name})"
        )
        folded = rel.casefold()
        existing = seen_casefold.get(folded)
        if existing is not None and existing != rel:
            raise DonorFileImportError(
                context, f"Case collision between FBX dependencies '{existing}' and '{rel}'."
            )
        if existing is None:
            seen_casefold[folded] = rel
            deps.append((dep_path, rel))
            texture_refs.append((rel, "base-color", "fbx_material"))

    return deps, texture_refs


# ---------------------------------------------------------------------------
# Main entry point
# ---------------------------------------------------------------------------


def import_donor_file(
    input_path: Path,
    output_dir: Path,
    *,
    blender: Path | None = None,
    plain_color: list[float] | None = None,
    uv_generation: str | None = None,
    after_stage_hook: Callable[[Path], None] | None = None,
    write_preview: bool = True,
) -> dict[str, Any]:
    """Import a local model file into a new immutable project-owned donor run directory."""
    try:
        src = require_ordinary_local_file(Path(input_path), "input")
    except BlendScanError as error:
        raise DonorFileImportError("input", error.detail) from error

    out = _require_ordinary_output_path(Path(output_dir))
    ext = src.suffix.lower()
    if ext not in SUPPORTED_EXTENSIONS:
        raise DonorFileImportError(
            "input",
            f"Unsupported donor file format '{ext}'; supported: {', '.join(SUPPORTED_EXTENSIONS)}.",
        )

    validated_color = _validate_plain_color(plain_color)
    validated_uv = _validate_uv_generation(uv_generation)

    needs_blender = ext in BLENDER_REQUIRED_EXTENSIONS or validated_uv == "blender_smart_project"
    if needs_blender and blender is None:
        raise DonorFileImportError(
            "blender",
            "Blender 5.2.2 is required for this format or UV option. "
            "Configure it in File > Set Blender…",
        )

    # Effective settings for STL (explicit defaults recorded in import_settings).
    effective_color = validated_color if validated_color is not None else list(DEFAULT_PLAIN_COLOR)
    effective_uv = validated_uv if validated_uv is not None else ("box" if ext == ".stl" else None)
    settings_canonical = json.dumps(
        {"plain_color": effective_color, "uv_generation": effective_uv},
        separators=(",", ":"),
        sort_keys=True,
        allow_nan=False,
    )
    settings_sha256 = _sha256_bytes(settings_canonical.encode("utf-8"))

    # Record primary source hash before discovery so staging detects edits between
    # dependency scanning and staging copy (TOCTOU).
    src_hash_before = _sha256_file(src)

    # Discover approved local dependencies BEFORE creating any staging directory
    # or spawning Blender (all static security scans fail closed first).
    deps: list[tuple[Path, str]] = [(src, src.name)]
    obj_materials: dict[str, dict[str, Any]] = {}
    texture_refs: list[tuple[str, str, str]] = []
    if ext == ".glb":
        _validate_glb_before_staging(src)
    elif ext == ".gltf":
        deps, texture_refs = _discover_gltf_dependencies(src)
    elif ext == ".obj":
        deps, obj_materials, texture_refs = _discover_obj_dependencies(src)
    elif ext == ".fbx":
        deps, texture_refs = _discover_fbx_dependencies(src)
    elif ext == ".blend":
        try:
            scan_result = scan_blend_dependencies(src)
        except BlendScanError as error:
            raise DonorFileImportError(error.context, error.detail) from error
        deps = [(src, src.name)] + [
            (dep.source_path, dep.relative_path) for dep in scan_result.dependencies
        ]

    # Create sibling staging directory inside output's parent so publish is an atomic rename.
    out.parent.mkdir(parents=True, exist_ok=True)
    staging_root = out.parent / f".donor-import-staging-{uuid.uuid4().hex}"
    stage_source = staging_root / "_source"
    stage_publish = staging_root / "publish"
    staging_root.mkdir(parents=False, exist_ok=False)

    try:
        stage_source.mkdir()
        stage_publish.mkdir()

        inputs_manifest = _stage_files_with_toctou_check(
            deps,
            stage_source,
            expected_hashes={src.name: src_hash_before},
            after_stage_hook=after_stage_hook,
        )
        _copy_verified_inputs_to_publish(inputs_manifest, stage_source, stage_publish)
        staged_main = stage_source / src.name
        if ext == ".glb":
            _validate_glb_before_staging(staged_main)
        elif ext == ".blend":
            try:
                scan_blend_dependencies(staged_main)
            except BlendScanError as error:
                raise DonorFileImportError(error.context, error.detail) from error
        elif ext == ".fbx":
            _, texture_refs = _discover_fbx_dependencies(staged_main)
        elif ext == ".gltf":
            _, texture_refs = _discover_gltf_dependencies(staged_main)
        elif ext == ".obj":
            _, obj_materials, texture_refs = _discover_obj_dependencies(staged_main)

        run_id = _sanitize_stable_id(out.name, prefix="import")
        budget = Budget()
        exterior_path = stage_publish / "exterior.glb"
        omissions: dict[str, dict[str, str]] = {}
        tools: list[dict[str, str]] = [
            {
                "name": "donor_file_import",
                "version": "1.0.0",
                "sha256": _sha256_file(Path(__file__).resolve()),
            }
        ]
        for module_name in ("donor_blend_scan", "donor_blender_import"):
            module_path = Path(__file__).with_name(module_name + ".py")
            tools.append(
                {"name": module_name, "version": "1.0.0", "sha256": _sha256_file(module_path)}
            )
        for module_name in ("glb", "data"):
            module_path = Path(__file__).parent / "mech_model_converter" / (module_name + ".py")
            tools.append(
                {
                    "name": "mech_model_" + module_name,
                    "version": "1.0.0",
                    "sha256": _sha256_file(module_path),
                }
            )
        basis: dict[str, Any] = {
            "forward": "+X",
            "up": "+Z",
            "storage": "row-major",
            "vectors": "column",
            "units": 1.0,
        }
        skeleton_doc: dict[str, Any] | None = None
        sockets: dict[str, Any] = {}
        glb_summary = None

        if needs_blender:
            try:
                blender_meta = run_blender_import(
                    Path(blender),  # type: ignore[arg-type]
                    staged_main,
                    staging_root,
                    ext,
                    plain_color=effective_color,
                    uv_generation=effective_uv,
                )
            except BlenderImportError as error:
                raise DonorFileImportError(error.context, error.detail) from error

            shutil.copyfile(staging_root / "exterior.glb", exterior_path)
            basis, glb_skeleton, glb_sockets, glb_summary = _extract_glb_metadata_and_skeleton(
                exterior_path,
                run_id,
                budget,
                plain_color=effective_color,
                uv_generation=effective_uv,
            )
            raw_units = blender_meta.get("units", 1.0)
            if (
                type(raw_units) not in (int, float)
                or not math.isfinite(float(raw_units))
                or not (0.0 < float(raw_units) <= MAX_SCHEMA_MAGNITUDE)
            ):
                raise DonorFileImportError(
                    "basis",
                    f"Blender scene units must be finite and in (0, {MAX_SCHEMA_MAGNITUDE:g}].",
                )
            basis["units"] = float(raw_units)
            skeleton_doc = glb_skeleton
            sockets = glb_sockets
            tools.append(
                {
                    "name": "blender",
                    "version": str(blender_meta["blender_version"]),
                    "sha256": str(blender_meta["blender_sha256"]),
                }
            )
            if skeleton_doc is None:
                omissions["no_skeleton"] = {
                    "reason": (
                        "Source scene has no armature rig; "
                        "assign rigid parts or face/island pivots during fit."
                    ),
                    "context": src.name,
                }
            if not glb_summary["has_uvs"] or glb_summary["missing_uvs"]:
                omissions["no_uvs"] = {
                    "reason": "Imported Blender scene has missing UV coordinates.",
                    "context": src.name,
                }
            if blender_meta.get("generated_uvs"):
                omissions["generated_uvs"] = {
                    "reason": "Missing source UVs were generated with Blender Smart UV Project.",
                    "context": src.name,
                }
            if (
                blender_meta.get("had_source_materials") is False
                or not glb_summary["has_materials"]
            ):
                omissions["no_materials"] = {
                    "reason": "Imported Blender scene had no source materials.",
                    "context": src.name,
                }
            if (
                blender_meta.get("units_valid") is False
                or blender_meta.get("unit_system") == "NONE"
                or ext == ".stl"
            ):
                omissions["unreliable_units"] = {
                    "reason": (
                        "Source scene did not declare reliable physical units; assumed scale 1.0."
                    ),
                    "context": src.name,
                }
        elif ext == ".glb":
            shutil.copyfile(staged_main, exterior_path)
            basis, skeleton_doc, sockets, glb_summary = _extract_glb_metadata_and_skeleton(
                exterior_path,
                run_id,
                budget,
                plain_color=effective_color,
                uv_generation=effective_uv,
            )
            if skeleton_doc is None:
                omissions["no_skeleton"] = {
                    "reason": (
                        "Rigid GLB has no skin/skeleton; ready for rigid part mapping during fit."
                    ),
                    "context": src.name,
                }
            if not glb_summary["has_uvs"] or glb_summary["missing_uvs"]:
                omissions["no_uvs"] = {
                    "reason": "GLB mesh is missing TEXCOORD_0 UV coordinates.",
                    "context": src.name,
                }
            if not glb_summary["has_materials"]:
                omissions["no_materials"] = {
                    "reason": "GLB mesh has no assigned materials.",
                    "context": src.name,
                }
        elif ext == ".gltf":
            glb_bytes = _pack_gltf_to_glb(staged_main, budget)
            exterior_path.write_bytes(glb_bytes)
            basis, skeleton_doc, sockets, glb_summary = _extract_glb_metadata_and_skeleton(
                exterior_path,
                run_id,
                budget,
                plain_color=effective_color,
                uv_generation=effective_uv,
            )
            if skeleton_doc is None:
                omissions["no_skeleton"] = {
                    "reason": (
                        "Rigid glTF has no skin/skeleton; ready for rigid part mapping during fit."
                    ),
                    "context": src.name,
                }
            if not glb_summary["has_uvs"] or glb_summary["missing_uvs"]:
                omissions["no_uvs"] = {
                    "reason": "glTF mesh is missing TEXCOORD_0 UV coordinates.",
                    "context": src.name,
                }
            if not glb_summary["has_materials"]:
                omissions["no_materials"] = {
                    "reason": "glTF mesh has no assigned materials.",
                    "context": src.name,
                }
        elif ext == ".obj":
            glb_bytes, obj_meta = _import_obj_to_glb(
                staged_main, obj_materials, budget, effective_color, effective_uv
            )
            exterior_path.write_bytes(glb_bytes)
            omissions["no_skeleton"] = {
                "reason": (
                    "OBJ files carry no skeleton; "
                    "ready for rigid part or face/island assignment during fit."
                ),
                "context": src.name,
            }
            if not obj_meta["had_materials"]:
                omissions["no_materials"] = {
                    "reason": "OBJ had no .mtl material library; fallback colour applied.",
                    "context": src.name,
                }
            if not obj_meta["has_uvs"]:
                omissions["no_uvs"] = {
                    "reason": "OBJ had no UV coordinates and UV generation was disabled.",
                    "context": src.name,
                }
            if obj_meta["generated_uvs"]:
                omissions["generated_uvs"] = {
                    "reason": "Missing source UVs were generated with box projection.",
                    "context": src.name,
                }
        elif ext == ".stl":
            glb_bytes, stl_meta = _import_stl_to_glb(
                staged_main,
                budget,
                effective_color or list(DEFAULT_PLAIN_COLOR),
                effective_uv or "box",
            )
            exterior_path.write_bytes(glb_bytes)
            omissions["no_skeleton"] = {
                "reason": (
                    f"STL has no skeleton ({stl_meta['island_count']} connected island(s), "
                    f"{stl_meta['face_count']} face(s)); "
                    "route to explicit face/island/pivot assignment."
                ),
                "context": src.name,
            }
            omissions["no_materials"] = {
                "reason": "STL has no material table; saved plain-colour fallback applied.",
                "context": src.name,
            }
            omissions["unreliable_units"] = {
                "reason": "STL does not declare physical units; assumed 1.0 unit scale.",
                "context": src.name,
            }
            if not stl_meta["has_uvs"]:
                omissions["no_uvs"] = {
                    "reason": "STL has no UV coordinates and UV generation was disabled.",
                    "context": src.name,
                }
            else:
                omissions["generated_uvs"] = {
                    "reason": "Missing source UVs were generated with box projection.",
                    "context": src.name,
                }

        if glb_summary is None:
            _, _, _, glb_summary = _extract_glb_metadata_and_skeleton(exterior_path, run_id, budget)
        preparation = glb_summary["preparation"]
        if glb_summary["missing_uvs"]:
            omissions.setdefault(
                "no_uvs",
                {
                    "reason": "At least one mesh or material batch has no UV coordinates.",
                    "context": src.name,
                },
            )
        if preparation["generated_uvs"]:
            omissions["generated_uvs"] = {
                "reason": "Missing source UVs were generated with box projection.",
                "context": src.name,
            }
        if preparation["missing_materials"]:
            omissions.setdefault(
                "no_materials",
                {
                    "reason": (
                        "Source material slots were absent; use the saved plain-colour fallback."
                    ),
                    "context": src.name,
                },
            )
        if preparation["missing_normals"]:
            omissions["no_normals"] = {
                "reason": "Source normals were absent; the preview uses geometric face normals.",
                "context": src.name,
            }
        if ext == ".obj":
            omissions["unreliable_units"] = {
                "reason": (
                    "OBJ has no declared physical units or axis basis; assumed +Z up, scale 1.0."
                ),
                "context": src.name,
            }
        preview_entry = (_write_preview(stage_publish / "preview.json", glb_summary["scene"], budget)
                         if write_preview else None)

        # Copy approved local textures into publish/textures/ preserving approved
        # relative paths and refusing any case-insensitive destination collisions.
        textures_manifest: dict[str, dict[str, Any]] = {}
        if texture_refs and ext != ".gltf":
            used_tex_ids: set[str] = set()
            seen_tex_dest_casefold: dict[str, str] = {}
            for rel_tex, role, mat_name in texture_refs:
                staged_tex = stage_source.joinpath(*rel_tex.split("/"))
                if not staged_tex.is_file():
                    continue
                dest_rel = f"textures/{rel_tex}"
                folded = dest_rel.casefold()
                existing_dest = seen_tex_dest_casefold.get(folded)
                if existing_dest is not None and existing_dest != dest_rel:
                    raise DonorFileImportError(
                        "textures",
                        f"Case-insensitive texture destination collision between "
                        f"'{existing_dest}' and '{dest_rel}'.",
                    )
                seen_tex_dest_casefold[folded] = dest_rel
                dest_tex = stage_publish.joinpath(*dest_rel.split("/"))
                dest_tex.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(staged_tex, dest_tex)
                tid = _make_unique_id(rel_tex.replace("/", "_"), used_tex_ids, prefix="tex")
                textures_manifest[tid] = {
                    "path": dest_rel,
                    "sha256": _sha256_file(dest_tex),
                    "role": role,
                    "material": _sanitize_stable_id(mat_name, prefix="mat"),
                }

        embedded = _embedded_textures(glb_summary["reader"], stage_publish)
        if ext == ".gltf":
            # The neutral GLB owns these images; its inventory has the exact material roles.
            textures_manifest = embedded
        else:
            for key, value in embedded.items():
                unique_key = _make_unique_id(key, set(textures_manifest), "texture")
                textures_manifest[unique_key] = value
        require(len(textures_manifest) <= 256, "textures", "texture inventory exceeds 256 entries")
        skeleton_entry: dict[str, Any] | None = None
        if skeleton_doc is not None:
            skeleton_path = stage_publish / "skeleton.json"
            skeleton_bytes = (
                json.dumps(skeleton_doc, indent=2, allow_nan=False).encode("utf-8") + b"\n"
            )
            skeleton_path.write_bytes(skeleton_bytes)
            skeleton_entry = {
                "path": "skeleton.json",
                "sha256": _sha256_bytes(skeleton_bytes),
                "bytes": len(skeleton_bytes),
            }

        exterior_bytes = exterior_path.read_bytes()
        import_doc: dict[str, Any] = {
            "version": 1,
            "run": run_id,
            "source_kind": "file",
            "basis": basis,
            "preview": preview_entry,
            "exterior": {
                "path": "exterior.glb",
                "sha256": _sha256_bytes(exterior_bytes),
                "bytes": len(exterior_bytes),
            },
            "cockpit": None,
            "skeleton": skeleton_entry,
            "textures": textures_manifest,
            "sockets": sockets,
            "inputs": inputs_manifest,
            "tools": tools,
            "omissions": omissions,
            "identity": {
                "game": "file",
                "build": ext.lstrip("."),
                "edition": None,
            },
            "import_settings": {
                "plain_color": effective_color,
                "uv_generation": effective_uv,
                "settings_sha256": settings_sha256,
            },
        }
        import_path = stage_publish / "donor-import.json"
        if preview_entry is None:
            # Separate interiors are not the pending-project exterior preview.
            # Keep their full GLB, skeleton and inventory without serializing a
            # second, unused preview surface.
            import_doc.pop("preview")
        import_bytes = json.dumps(import_doc, indent=2, allow_nan=False).encode("utf-8") + b"\n"
        import_path.write_bytes(import_bytes)

        # Atomic publish: refuse if target appeared concurrently.
        if out.exists():
            raise DonorFileImportError(
                "output", f"Output directory appeared concurrently: {out.name}"
            )
        stage_publish.rename(out)
    except ConversionError as error:
        raise DonorFileImportError("budget", str(error)) from error
    finally:
        if staging_root.exists():
            shutil.rmtree(staging_root, ignore_errors=True)

    output_abs = out.absolute()
    return {
        "ok": True,
        "import": str(output_abs / "donor-import.json"),
        "skeleton": str(output_abs / "skeleton.json") if skeleton_doc is not None else None,
        "exterior": str(output_abs / "exterior.glb"),
        "cockpit": None,
    }
