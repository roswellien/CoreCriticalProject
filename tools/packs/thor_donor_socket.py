"""Extract the Thor left-arm weapon socket offset and bind it to BWMESH6 LOD bytes.

This module is pure Python + NumPy (no `bpy` import) so Blender hierarchy
extraction, coordinate conversion, BWMESH6 layout verification, and strict
`thor-socket.json` serialization can all be unit-tested without Blender.
"""

from __future__ import annotations

from collections.abc import Callable, Iterable
from dataclasses import dataclass
import hashlib
import json
import math
import struct

import numpy as np

SOCKET_SCHEMA_VERSION = 1
SOCKET_WEAPON = "LB10XAC"
SOCKET_FIREPOINT = "firepoint03"
SOCKET_OWNER = "lhand"
SOCKET_VISIBILITY = "lhand"
SOCKET_FILENAME = "thor-socket.json"

MOUNT_BONE_NAME = "Forearm_Left"
FIRE_BONE_NAME = "Fire00"
FIRE_BONE_PREFIX = "fire"

MIN_OFFSET_NORM_EXCLUSIVE = 0.0
MAX_OFFSET_NORM_INCLUSIVE = 10.0

EXPECTED_FOREARM_BATCH_INDEX = 4
EXPECTED_LOD0_LHAND_INDICES = (4, 15, 16)
EXPECTED_LOD0_WEAPON_BATCHES = (15, 16)
EXPECTED_LOD1_LHAND_INDICES = (4, 5, 6)
EXPECTED_LOD1_WEAPON_BATCHES = (5, 6)
EXPECTED_WEAPON_VERTEX_COUNTS = (234, 2817)

EXPECTED_TOP_LEVEL_KEYS = (
    "version",
    "weapon",
    "firepoint",
    "owner",
    "visibility",
    "offset",
    "lods",
)
EXPECTED_LOD_ENTRY_KEYS = ("sha256", "batches")

BWMESH6_MAGIC = b"BWMESH6\x00"
HEADER_STRUCT = struct.Struct("<8sI")
BATCH_PREFIX_STRUCT = struct.Struct("<32s32s")
FRAME_RECORD_STRUCT = struct.Struct("<32s3f")
BATCH_META_STRUCT = struct.Struct("<II")
FRAME_RECORDS_PER_BATCH = 3
FRAME_BLOCK_SIZE = FRAME_RECORDS_PER_BATCH * FRAME_RECORD_STRUCT.size
VERTEX_STRIDE_BYTES = 32


@dataclass(frozen=True)
class Bwmesh6BatchSummary:
    """Header summary for one batch parsed from a BWMESH6 payload."""

    index: int
    owner_name: str
    visibility_name: str
    vertex_count: int
    color: int


@dataclass(frozen=True)
class DonorSocketExtraction:
    """Validated weapon socket offset extracted from the donor Blender rig."""

    weapon_armature_name: str
    fire_bone_name: str
    offset_native: tuple[float, float, float]
    offset_norm: float


@dataclass(frozen=True)
class LodSocketBinding:
    """Verified SHA-256 digest and mounted weapon batch indices for one BWMESH6 LOD."""

    sha256: str
    batches: tuple[int, int]


def _decode_nul_padded_ascii(raw_bytes: bytes, field_name: str) -> str:
    """Decode a 32-byte NUL-padded ASCII field up to the first NUL byte."""
    if len(raw_bytes) != 32:
        raise ValueError(f"Expected 32 bytes for {field_name}, got {len(raw_bytes)}")
    trimmed = raw_bytes.split(b"\x00", 1)[0]
    try:
        return trimmed.decode("ascii")
    except UnicodeDecodeError as exc:
        raise ValueError(f"Non-ASCII bytes in {field_name}: {raw_bytes!r}") from exc


def validate_socket_offset(offset_native: np.ndarray) -> tuple[tuple[float, float, float], float]:
    """Validate that a native socket offset is finite with Euclidean norm in `(0, 10]`."""
    vector = np.asarray(offset_native, dtype=np.float64)
    if vector.shape != (3,):
        raise ValueError(f"Socket offset must have shape (3,), got {vector.shape}")
    if not np.all(np.isfinite(vector)):
        raise ValueError(f"Socket offset contains non-finite values: {vector.tolist()!r}")

    norm = float(np.linalg.norm(vector))
    if not math.isfinite(norm) or not (
        MIN_OFFSET_NORM_EXCLUSIVE < norm <= MAX_OFFSET_NORM_INCLUSIVE
    ):
        raise ValueError(
            f"Socket offset norm {norm:.6g} is outside allowed range "
            f"({MIN_OFFSET_NORM_EXCLUSIVE:g}, {MAX_OFFSET_NORM_INCLUSIVE:g}]"
        )

    return (float(vector[0]), float(vector[1]), float(vector[2])), norm


def _to_xyz_vector(point: object, label: str) -> np.ndarray:
    """Convert a Blender `Vector` or 3-element sequence into a finite float64 `(3,)` array."""
    if hasattr(point, "x") and hasattr(point, "y") and hasattr(point, "z"):
        vector = np.array([float(point.x), float(point.y), float(point.z)], dtype=np.float64)
    else:
        vector = np.asarray(point, dtype=np.float64)
        if vector.shape != (3,):
            raise ValueError(f"Expected 3D point for {label}, got shape {vector.shape}")
    if not np.all(np.isfinite(vector)):
        raise ValueError(f"Non-finite coordinates in {label}: {vector.tolist()!r}")
    return vector


def _transform_point(matrix_world: object, local_point: object, label: str) -> np.ndarray:
    """Apply a 4x4 world matrix to a local 3D point (supports Blender mathutils and NumPy)."""
    if isinstance(matrix_world, np.ndarray):
        matrix = np.asarray(matrix_world, dtype=np.float64)
        if matrix.shape != (4, 4) or not np.all(np.isfinite(matrix)):
            raise ValueError(f"Invalid 4x4 matrix_world for {label}")
        local_xyz = _to_xyz_vector(local_point, label)
        homogeneous = np.array([local_xyz[0], local_xyz[1], local_xyz[2], 1.0], dtype=np.float64)
        world_xyz = (matrix @ homogeneous)[:3]
        return _to_xyz_vector(world_xyz, label)

    world_point = matrix_world @ local_point
    return _to_xyz_vector(world_point, label)


def _iter_armature_bones(armature_obj: object) -> list[object]:
    """Return the list of rest bones on an armature object, rejecting missing bone data."""
    armature_name = getattr(armature_obj, "name", repr(armature_obj))
    armature_data = getattr(armature_obj, "data", None)
    bones = getattr(armature_data, "bones", None)
    if armature_data is None or bones is None:
        raise ValueError(f"Armature '{armature_name}' has no armature bone data")
    if isinstance(bones, dict):
        return list(bones.values())
    return list(bones)


def _get_bone_by_name(armature_obj: object, bone_name: str) -> object | None:
    """Look up a rest bone by exact name on an armature object."""
    armature_data = getattr(armature_obj, "data", None)
    bones = getattr(armature_data, "bones", None)
    if bones is None:
        return None
    if hasattr(bones, "get"):
        return bones.get(bone_name)
    for bone in bones:
        if getattr(bone, "name", None) == bone_name:
            return bone
    return None


def _find_ancestor_chain_to_rig(obj: object, rig: object) -> list[object] | None:
    """Return `[obj, ..., direct_child_of_rig]` if `obj` descends from `rig`, else `None`."""
    if obj is rig:
        return None

    chain: list[object] = []
    visited: set[int] = set()
    current: object | None = obj

    while current is not None:
        object_id = id(current)
        if object_id in visited:
            obj_name = getattr(obj, "name", repr(obj))
            raise ValueError(f"Cycle detected in parent hierarchy for object '{obj_name}'")
        visited.add(object_id)

        chain.append(current)
        parent = getattr(current, "parent", None)
        if parent is rig:
            return chain
        current = parent

    return None


def extract_donor_weapon_socket(
    objects: Iterable[object],
    rig: object,
    donor_to_native_fn: Callable[[np.ndarray], np.ndarray],
    depsgraph: object | None = None,
) -> DonorSocketExtraction:
    """Extract the unnormalized native offset from `Forearm_Left` to the mounted `Fire00` bone.

    Expects the caller to have already reset the main rig pose and updated the
    Blender view layer so evaluated world transforms reflect rest pose.
    """
    rig_name = getattr(rig, "name", repr(rig))
    if getattr(rig, "type", None) != "ARMATURE":
        raise ValueError(f"Expected ARMATURE rig '{rig_name}', got {getattr(rig, 'type', None)!r}")

    forearm_bone = _get_bone_by_name(rig, MOUNT_BONE_NAME)
    if forearm_bone is None:
        raise ValueError(f"Required mount bone '{MOUNT_BONE_NAME}' not found in rig '{rig_name}'")

    mounted_candidates: list[object] = []
    misparented_mounts: list[str] = []

    for obj in objects:
        if obj is rig or getattr(obj, "type", None) != "ARMATURE":
            continue

        obj_name = getattr(obj, "name", repr(obj))
        obj_parent_bone = getattr(obj, "parent_bone", "")
        ancestor_chain = _find_ancestor_chain_to_rig(obj, rig)

        if ancestor_chain is None:
            if obj_parent_bone == MOUNT_BONE_NAME:
                misparented_mounts.append(
                    f"'{obj_name}' has parent_bone='{MOUNT_BONE_NAME}' "
                    f"but is not a descendant of '{rig_name}'"
                )
            continue

        rig_child = ancestor_chain[-1]
        rig_child_name = getattr(rig_child, "name", repr(rig_child))
        rig_child_parent_type = getattr(rig_child, "parent_type", None)
        rig_child_parent_bone = getattr(rig_child, "parent_bone", "")

        if rig_child_parent_bone == MOUNT_BONE_NAME:
            if rig_child_parent_type != "BONE":
                misparented_mounts.append(
                    f"'{obj_name}' (via '{rig_child_name}') has parent_bone='{MOUNT_BONE_NAME}' "
                    f"with parent_type={rig_child_parent_type!r} (expected 'BONE')"
                )
                continue
            mounted_candidates.append(obj)
        elif obj is not rig_child and obj_parent_bone == MOUNT_BONE_NAME:
            misparented_mounts.append(
                f"'{obj_name}' has parent_bone='{MOUNT_BONE_NAME}' on a non-'{MOUNT_BONE_NAME}' "
                f"branch under '{rig_name}' (mounted via '{rig_child_name}' "
                f"parent_bone={rig_child_parent_bone!r})"
            )

    if misparented_mounts:
        raise ValueError(
            f"Invalid/misparented '{MOUNT_BONE_NAME}' weapon mount(s): "
            + "; ".join(misparented_mounts)
        )
    if not mounted_candidates:
        raise ValueError(
            f"No descendant weapon ARMATURE found mounted to '{rig_name}' bone '{MOUNT_BONE_NAME}'"
        )
    if len(mounted_candidates) > 1:
        candidate_names = ", ".join(getattr(obj, "name", repr(obj)) for obj in mounted_candidates)
        raise ValueError(
            f"Ambiguous descendant weapon ARMATURE objects mounted to '{MOUNT_BONE_NAME}': "
            f"{candidate_names}"
        )

    weapon_armature = mounted_candidates[0]
    weapon_name = getattr(weapon_armature, "name", repr(weapon_armature))
    weapon_bones = _iter_armature_bones(weapon_armature)

    fire_bones = [
        bone
        for bone in weapon_bones
        if getattr(bone, "name", "").lower().startswith(FIRE_BONE_PREFIX)
    ]
    if not fire_bones:
        raise ValueError(
            f"Weapon armature '{weapon_name}' is missing required '{FIRE_BONE_NAME}' bone"
        )
    if len(fire_bones) > 1:
        fire_names = ", ".join(getattr(bone, "name", repr(bone)) for bone in fire_bones)
        raise ValueError(
            f"Ambiguous Fire* bones in weapon armature '{weapon_name}': {fire_names}"
        )

    fire_bone = fire_bones[0]
    fire_bone_name = getattr(fire_bone, "name", "")
    if fire_bone_name != FIRE_BONE_NAME:
        raise ValueError(
            f"Weapon armature '{weapon_name}' has Fire* bone '{fire_bone_name}', "
            f"expected exact '{FIRE_BONE_NAME}'"
        )

    eval_rig = rig.evaluated_get(depsgraph) if depsgraph is not None else rig
    eval_weapon = (
        weapon_armature.evaluated_get(depsgraph) if depsgraph is not None else weapon_armature
    )

    forearm_head_world = _transform_point(
        eval_rig.matrix_world,
        forearm_bone.head_local,
        label=f"{rig_name}.{MOUNT_BONE_NAME}.head_local",
    )
    fire_head_world = _transform_point(
        eval_weapon.matrix_world,
        fire_bone.head_local,
        label=f"{weapon_name}.{FIRE_BONE_NAME}.head_local",
    )

    delta_donor = fire_head_world - forearm_head_world
    offset_native_vec = donor_to_native_fn(delta_donor)
    offset_native, offset_norm = validate_socket_offset(offset_native_vec)

    return DonorSocketExtraction(
        weapon_armature_name=weapon_name,
        fire_bone_name=fire_bone_name,
        offset_native=offset_native,
        offset_norm=offset_norm,
    )


def parse_bwmesh6(data: bytes) -> list[Bwmesh6BatchSummary]:
    """Parse a little-endian BWMESH6 payload and validate exact byte coverage."""
    if len(data) < HEADER_STRUCT.size:
        raise ValueError(
            f"BWMESH6 payload too small ({len(data)} bytes); need at least {HEADER_STRUCT.size}"
        )

    magic, batch_count = HEADER_STRUCT.unpack_from(data, 0)
    if magic != BWMESH6_MAGIC:
        raise ValueError(f"Invalid BWMESH6 magic: expected {BWMESH6_MAGIC!r}, got {magic!r}")
    if batch_count == 0:
        raise ValueError("BWMESH6 payload has zero batches")

    offset = HEADER_STRUCT.size
    batch_header_size = BATCH_PREFIX_STRUCT.size + FRAME_BLOCK_SIZE + BATCH_META_STRUCT.size
    batches: list[Bwmesh6BatchSummary] = []

    for batch_index in range(batch_count):
        if offset + batch_header_size > len(data):
            raise ValueError(
                f"BWMESH6 truncated while reading header for batch {batch_index} at offset {offset}"
            )

        owner_raw, visibility_raw = BATCH_PREFIX_STRUCT.unpack_from(data, offset)
        offset += BATCH_PREFIX_STRUCT.size

        owner_name = _decode_nul_padded_ascii(owner_raw, field_name=f"batch[{batch_index}].owner")
        visibility_name = _decode_nul_padded_ascii(
            visibility_raw, field_name=f"batch[{batch_index}].visibility"
        )

        for record_index in range(FRAME_RECORDS_PER_BATCH):
            frame_name_raw, offset_x, offset_y, offset_z = FRAME_RECORD_STRUCT.unpack_from(
                data, offset
            )
            offset += FRAME_RECORD_STRUCT.size
            _decode_nul_padded_ascii(
                frame_name_raw,
                field_name=f"batch[{batch_index}].frame[{record_index}].name",
            )
            if not (
                math.isfinite(offset_x) and math.isfinite(offset_y) and math.isfinite(offset_z)
            ):
                raise ValueError(
                    f"BWMESH6 batch {batch_index} frame {record_index} has non-finite offset "
                    f"({offset_x}, {offset_y}, {offset_z})"
                )

        vertex_count, color = BATCH_META_STRUCT.unpack_from(data, offset)
        offset += BATCH_META_STRUCT.size

        vertex_byte_length = vertex_count * VERTEX_STRIDE_BYTES
        if offset + vertex_byte_length > len(data):
            raise ValueError(
                f"BWMESH6 truncated while reading {vertex_count} vertices "
                f"({vertex_byte_length} bytes) for batch {batch_index} at offset {offset}"
            )
        offset += vertex_byte_length

        batches.append(
            Bwmesh6BatchSummary(
                index=batch_index,
                owner_name=owner_name,
                visibility_name=visibility_name,
                vertex_count=vertex_count,
                color=color,
            )
        )

    if offset != len(data):
        trailing_bytes = len(data) - offset
        raise ValueError(
            f"BWMESH6 has {trailing_bytes} unexpected trailing byte(s) after {batch_count} batches"
        )

    return batches


def bind_bwmesh6_lod_socket(
    bwmesh6_bytes: bytes,
    lod_label: str,
    expected_lhand_indices: tuple[int, ...],
    expected_weapon_batches: tuple[int, int],
) -> LodSocketBinding:
    """Validate one corrected BWMESH6 LOD's `lhand` layout and bind its exact SHA-256 digest."""
    batches = parse_bwmesh6(bwmesh6_bytes)

    owner_lhand_indices = tuple(
        batch.index for batch in batches if batch.owner_name == SOCKET_OWNER
    )
    if owner_lhand_indices != expected_lhand_indices:
        raise ValueError(
            f"{lod_label}: expected '{SOCKET_OWNER}' owner on batch indices "
            f"{list(expected_lhand_indices)}, found {list(owner_lhand_indices)}"
        )

    visibility_lhand_indices = tuple(
        batch.index for batch in batches if batch.visibility_name == SOCKET_VISIBILITY
    )
    if visibility_lhand_indices != expected_lhand_indices:
        raise ValueError(
            f"{lod_label}: expected '{SOCKET_VISIBILITY}' visibility on batch indices "
            f"{list(expected_lhand_indices)}, found {list(visibility_lhand_indices)}"
        )

    forearm_batch = batches[EXPECTED_FOREARM_BATCH_INDEX]
    if forearm_batch.vertex_count <= 0:
        raise ValueError(
            f"{lod_label}: forearm batch {EXPECTED_FOREARM_BATCH_INDEX} has zero vertices"
        )

    weapon_vertex_counts = tuple(batches[index].vertex_count for index in expected_weapon_batches)
    if weapon_vertex_counts != EXPECTED_WEAPON_VERTEX_COUNTS:
        raise ValueError(
            f"{lod_label}: expected mounted weapon batches {list(expected_weapon_batches)} "
            f"to have ordered vertex counts {list(EXPECTED_WEAPON_VERTEX_COUNTS)}, "
            f"got {list(weapon_vertex_counts)}"
        )

    digest = hashlib.sha256(bwmesh6_bytes).hexdigest()
    return LodSocketBinding(sha256=digest, batches=expected_weapon_batches)


def build_thor_socket_payload(
    offset_native: np.ndarray | tuple[float, float, float],
    lod0_bwmesh6: bytes,
    lod1_bwmesh6: bytes,
) -> dict[str, object]:
    """Build the strict `thor-socket.json` dictionary bound to corrected LOD0/LOD1 BWMESH6 bytes."""
    offset_tuple, _offset_norm = validate_socket_offset(np.asarray(offset_native, dtype=np.float64))

    lod0_binding = bind_bwmesh6_lod_socket(
        lod0_bwmesh6,
        lod_label="LOD0",
        expected_lhand_indices=EXPECTED_LOD0_LHAND_INDICES,
        expected_weapon_batches=EXPECTED_LOD0_WEAPON_BATCHES,
    )
    lod1_binding = bind_bwmesh6_lod_socket(
        lod1_bwmesh6,
        lod_label="LOD1",
        expected_lhand_indices=EXPECTED_LOD1_LHAND_INDICES,
        expected_weapon_batches=EXPECTED_LOD1_WEAPON_BATCHES,
    )

    return {
        "version": SOCKET_SCHEMA_VERSION,
        "weapon": SOCKET_WEAPON,
        "firepoint": SOCKET_FIREPOINT,
        "owner": SOCKET_OWNER,
        "visibility": SOCKET_VISIBILITY,
        "offset": [offset_tuple[0], offset_tuple[1], offset_tuple[2]],
        "lods": [
            {"sha256": lod0_binding.sha256, "batches": list(lod0_binding.batches)},
            {"sha256": lod1_binding.sha256, "batches": list(lod1_binding.batches)},
        ],
    }


def serialize_thor_socket_json(payload: dict[str, object]) -> bytes:
    """Validate strict schema keys and encode `thor-socket.json` as UTF-8 bytes."""
    if tuple(payload.keys()) != EXPECTED_TOP_LEVEL_KEYS:
        raise ValueError(
            f"thor-socket.json keys mismatch: expected {list(EXPECTED_TOP_LEVEL_KEYS)}, "
            f"got {list(payload.keys())}"
        )

    lods = payload["lods"]
    if not isinstance(lods, list) or len(lods) != 2:
        raise ValueError(f"thor-socket.json 'lods' must be a 2-element list, got {lods!r}")
    for lod_index, entry in enumerate(lods):
        if not isinstance(entry, dict) or tuple(entry.keys()) != EXPECTED_LOD_ENTRY_KEYS:
            raise ValueError(
                f"thor-socket.json lods[{lod_index}] keys mismatch: "
                f"expected {list(EXPECTED_LOD_ENTRY_KEYS)}, got {entry!r}"
            )

    encoded = json.dumps(payload, indent=2, allow_nan=False) + "\n"
    return encoded.encode("utf-8")
