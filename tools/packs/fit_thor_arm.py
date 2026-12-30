"""Fit the Thor left-arm geometry and BWMESH6 placement anchors from a donor blend.

This is a standalone offline Blender Python stage with a pure-NumPy core so all
binary parsing, linear-map fitting, normal recovery, and BWMESH6 serialization
logic can be unit-tested without Blender (`bpy` is imported lazily).

Usage under Blender:
    blender --background --factory-startup --python tools/packs/fit_thor_arm.py -- \\
        <donor.blend> <pack_root> <output_dir> <tx> <ty> <tz>

Where `(tx, ty, tz)` is the original native `larm` translation relative to
`torso` at stand pose (in native coordinates).
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import math
from pathlib import Path
import struct
import sys

import numpy as np

# Temporarily add this script's directory so sibling helper modules import under Blender.
_script_dir = str(Path(__file__).resolve().parent)
_added_script_dir = _script_dir not in sys.path
if _added_script_dir:
    sys.path.insert(0, _script_dir)
try:
    import thor_donor_socket  # noqa: E402
finally:
    if _added_script_dir and _script_dir in sys.path:
        sys.path.remove(_script_dir)

BWMESH2_MAGIC = b"BWMESH2\x00"
BWMESH6_MAGIC = b"BWMESH6\x00"

# Checksum pins for the two input payload files inside <pack_root>/payload/.
LOD0_SHA256 = "ea1b22c5fc215a1c219fa79f0e290160efe615bd3a24c2a5f313260c5722b4ef"
LOD1_SHA256 = "d82988d05bf06c5756673c58270a616065b45f9d0dff80d54a5d3c3ae9ecbd2f"

EXPECTED_DONOR_LARM_CORNERS = 9789
EXPECTED_LARM_BATCH_COUNT = 1
EXPECTED_LHAND_BATCH_COUNT = 3
MAX_ABS_RESIDUAL_LIMIT = 1e-4

DONOR_LARM_VERTEX_GROUP = "Upperarm_Left_DM0"
BONE_UPPERARM_LEFT = "Upperarm_Left"
BONE_ELBOW_LEFT = "Elbow_Left"
BONE_FOREARM_LEFT = "Forearm_Left"
BONE_TORSO_TWIST = "Torso_Twist"

# Little-endian binary layouts shared by BWMESH2 and BWMESH6.
# Header: 8-byte magic + uint32 batch_count.
HEADER_STRUCT = struct.Struct("<8sI")
# Batch prefix: owner[32] + visibility[32] NUL-padded ASCII.
BATCH_PREFIX_STRUCT = struct.Struct("<32s32s")
# Each BWMESH6 frame record: name[32] NUL-padded ASCII + 3 float32 coordinates.
FRAME_RECORD_STRUCT = struct.Struct("<32s3f")
# Batch metadata after prefix (and after the 3 frame records in BWMESH6):
# uint32 vertex_count + uint32 color.
BATCH_META_STRUCT = struct.Struct("<II")

FRAME_RECORDS_PER_BATCH = 3
FRAME_BLOCK_SIZE = FRAME_RECORDS_PER_BATCH * FRAME_RECORD_STRUCT.size  # 132 bytes
EMPTY_FRAME_BLOCK = b"\x00" * FRAME_BLOCK_SIZE

# Each vertex stores 8 little-endian float32 values: xyz, normal_xyz, uv.
VERTEX_FLOATS = 8
VERTEX_STRIDE_BYTES = VERTEX_FLOATS * 4
FLOAT32_LE = np.dtype("<f4")


@dataclass(frozen=True)
class MeshBatch:
    """One batch parsed from a BWMESH2 file."""

    owner_raw: bytes
    visibility_raw: bytes
    vertex_count: int
    color: int
    vertex_bytes: bytes

    @property
    def owner_name(self) -> str:
        return decode_nul_padded_ascii(self.owner_raw, field_name="owner")

    @property
    def visibility_name(self) -> str:
        return decode_nul_padded_ascii(self.visibility_raw, field_name="visibility")


@dataclass(frozen=True)
class FrameRecord:
    """One `<32s3f` frame/offset record in a BWMESH6 batch header."""

    name: str
    offset: tuple[float, float, float]

    def pack(self) -> bytes:
        name_bytes = encode_nul_padded_ascii(self.name, field_name="frame name")
        offset_x, offset_y, offset_z = self.offset
        for component in (offset_x, offset_y, offset_z):
            if not math.isfinite(component):
                raise ValueError(
                    f"Frame record '{self.name}' has non-finite offset {self.offset}"
                )
        return FRAME_RECORD_STRUCT.pack(name_bytes, offset_x, offset_y, offset_z)


@dataclass(frozen=True)
class BatchPlacementRecords:
    """The three `<32s3f` records inserted per batch in BWMESH6.

    Runtime placement evaluates:
        owner origin
        + placement_frame rotation * placement_offset
        + joint_frame rotation * joint_offset
        + (placement_frame world point(anchor_position) - anchor_control origin)
    """

    placement: FrameRecord
    joint: FrameRecord
    anchor: FrameRecord

    def pack(self) -> bytes:
        packed = self.placement.pack() + self.joint.pack() + self.anchor.pack()
        if len(packed) != FRAME_BLOCK_SIZE:
            raise AssertionError(
                f"Expected {FRAME_BLOCK_SIZE}-byte frame block, got {len(packed)}"
            )
        return packed


@dataclass(frozen=True)
class DonorJoints:
    """Rest-pose donor rig head positions in native coordinates."""

    shoulder: np.ndarray  # S: Upperarm_Left
    elbow: np.ndarray  # E: Elbow_Left
    forearm: np.ndarray  # F: Forearm_Left
    torso: np.ndarray  # T: Torso_Twist


@dataclass(frozen=True)
class LinearFitResult:
    """Row-vector linear map `L` where `donor_rel_s @ L ~= installed_larm_xyz`."""

    matrix: np.ndarray
    inverse: np.ndarray
    determinant: float
    rank: int
    singular_values: np.ndarray
    max_abs_residual: float
    rms_residual: float


def decode_nul_padded_ascii(raw_bytes: bytes, field_name: str) -> str:
    """Decode a 32-byte NUL-padded ASCII field up to the first NUL byte."""
    if len(raw_bytes) != 32:
        raise ValueError(f"Expected 32 bytes for {field_name}, got {len(raw_bytes)}")
    trimmed = raw_bytes.split(b"\x00", 1)[0]
    try:
        return trimmed.decode("ascii")
    except UnicodeDecodeError as exc:
        raise ValueError(f"Non-ASCII bytes in {field_name}: {raw_bytes!r}") from exc


def encode_nul_padded_ascii(text: str, field_name: str) -> bytes:
    """Encode an ASCII string for a 32-byte NUL-padded field."""
    try:
        encoded = text.encode("ascii")
    except UnicodeEncodeError as exc:
        raise ValueError(f"Non-ASCII text in {field_name}: {text!r}") from exc
    if len(encoded) >= 32:
        raise ValueError(
            f"{field_name} '{text}' is {len(encoded)} bytes; must be < 32 bytes"
        )
    return encoded


def donor_to_native(points: np.ndarray) -> np.ndarray:
    """Map donor Blender world coordinates `(x, y, z)` to native `(-y, z, -x)`."""
    array = np.asarray(points, dtype=np.float64)
    if array.ndim == 1:
        if array.shape != (3,):
            raise ValueError(f"Expected 3D vector of shape (3,), got {array.shape}")
        return np.array([-array[1], array[2], -array[0]], dtype=np.float64)
    if array.ndim == 2 and array.shape[1] == 3:
        return np.column_stack((-array[:, 1], array[:, 2], -array[:, 0]))
    raise ValueError(f"Expected shape (3,) or (N, 3), got {array.shape}")


def parse_bwmesh2(data: bytes) -> list[MeshBatch]:
    """Parse a little-endian BWMESH2 payload and validate exact byte coverage."""
    if len(data) < HEADER_STRUCT.size:
        raise ValueError(
            f"BWMESH2 payload too small ({len(data)} bytes); need at least {HEADER_STRUCT.size}"
        )

    magic, batch_count = HEADER_STRUCT.unpack_from(data, 0)
    if magic != BWMESH2_MAGIC:
        raise ValueError(f"Invalid BWMESH2 magic: expected {BWMESH2_MAGIC!r}, got {magic!r}")
    if batch_count == 0:
        raise ValueError("BWMESH2 payload has zero batches")

    offset = HEADER_STRUCT.size
    batches: list[MeshBatch] = []

    for batch_index in range(batch_count):
        batch_header_size = BATCH_PREFIX_STRUCT.size + BATCH_META_STRUCT.size
        if offset + batch_header_size > len(data):
            raise ValueError(
                f"BWMESH2 truncated while reading header for batch {batch_index} at offset {offset}"
            )

        owner_raw, visibility_raw = BATCH_PREFIX_STRUCT.unpack_from(data, offset)
        offset += BATCH_PREFIX_STRUCT.size
        vertex_count, color = BATCH_META_STRUCT.unpack_from(data, offset)
        offset += BATCH_META_STRUCT.size

        # Validate that owner and visibility are valid ASCII while keeping raw bytes intact.
        decode_nul_padded_ascii(owner_raw, field_name=f"batch[{batch_index}].owner")
        decode_nul_padded_ascii(visibility_raw, field_name=f"batch[{batch_index}].visibility")

        vertex_byte_length = vertex_count * VERTEX_STRIDE_BYTES
        if offset + vertex_byte_length > len(data):
            raise ValueError(
                f"BWMESH2 truncated while reading {vertex_count} vertices "
                f"({vertex_byte_length} bytes) for batch {batch_index} at offset {offset}"
            )

        vertex_bytes = data[offset : offset + vertex_byte_length]
        offset += vertex_byte_length

        batches.append(
            MeshBatch(
                owner_raw=owner_raw,
                visibility_raw=visibility_raw,
                vertex_count=vertex_count,
                color=color,
                vertex_bytes=vertex_bytes,
            )
        )

    if offset != len(data):
        trailing_bytes = len(data) - offset
        raise ValueError(
            f"BWMESH2 has {trailing_bytes} unexpected trailing byte(s) after {batch_count} batches"
        )

    return batches


def extract_batch_positions_and_normals(batch: MeshBatch) -> tuple[np.ndarray, np.ndarray]:
    """Return `(xyz, normals)` float64 arrays of shape `(vertex_count, 3)` for a batch."""
    expected_bytes = batch.vertex_count * VERTEX_STRIDE_BYTES
    if len(batch.vertex_bytes) != expected_bytes:
        raise ValueError(
            f"Batch '{batch.owner_name}' vertex_bytes length {len(batch.vertex_bytes)} "
            f"does not match vertex_count {batch.vertex_count} * {VERTEX_STRIDE_BYTES}"
        )

    if batch.vertex_count == 0:
        empty = np.empty((0, 3), dtype=np.float64)
        return empty, empty

    floats = np.frombuffer(batch.vertex_bytes, dtype=FLOAT32_LE).reshape(
        batch.vertex_count, VERTEX_FLOATS
    )
    positions = floats[:, 0:3].astype(np.float64, copy=True)
    normals = floats[:, 3:6].astype(np.float64, copy=True)
    return positions, normals


def fit_larm_linear_map(
    donor_corners_rel_s: np.ndarray,
    installed_larm_xyz: np.ndarray,
    max_abs_residual_limit: float = MAX_ABS_RESIDUAL_LIMIT,
) -> LinearFitResult:
    """Fit row-vector 3x3 linear map `L` from donor `larm` corners (relative S) to installed xyz.

    Enforces full rank (3), positive determinant, and max absolute residual
    strictly below `max_abs_residual_limit`.
    """
    donor_points = np.asarray(donor_corners_rel_s, dtype=np.float64)
    installed_points = np.asarray(installed_larm_xyz, dtype=np.float64)

    if donor_points.ndim != 2 or donor_points.shape[1] != 3:
        raise ValueError(
            f"Expected donor_corners_rel_s shape (N, 3), got {donor_points.shape}"
        )
    if installed_points.ndim != 2 or installed_points.shape[1] != 3:
        raise ValueError(
            f"Expected installed_larm_xyz shape (N, 3), got {installed_points.shape}"
        )
    if donor_points.shape != installed_points.shape:
        raise ValueError(
            f"Point count mismatch: donor has {donor_points.shape[0]} corners, "
            f"installed LOD0 larm has {installed_points.shape[0]} vertices"
        )
    if donor_points.shape[0] < 3:
        raise ValueError(
            f"Need at least 3 points to fit a 3x3 linear map, got {donor_points.shape[0]}"
        )
    if not np.all(np.isfinite(donor_points)):
        raise ValueError("Donor larm corner positions contain non-finite values")
    if not np.all(np.isfinite(installed_points)):
        raise ValueError("Installed LOD0 larm positions contain non-finite values")

    matrix, _sum_sq_residuals, input_rank, singular_values = np.linalg.lstsq(
        donor_points, installed_points, rcond=None
    )
    if input_rank != 3:
        raise ValueError(
            f"Donor larm points are rank-deficient (rank={input_rank}, expected 3)"
        )

    matrix_rank = int(np.linalg.matrix_rank(matrix))
    if matrix_rank != 3:
        raise ValueError(
            f"Fitted linear map L is not full rank (rank={matrix_rank}, expected 3)"
        )

    determinant = float(np.linalg.det(matrix))
    if not math.isfinite(determinant) or determinant <= 0.0:
        raise ValueError(
            f"Fitted linear map L must have positive determinant, got {determinant:.6g}"
        )

    predicted = donor_points @ matrix
    residuals = predicted - installed_points
    max_abs_residual = float(np.max(np.abs(residuals)))
    rms_residual = float(np.sqrt(np.mean(residuals * residuals)))

    if not math.isfinite(max_abs_residual) or max_abs_residual >= max_abs_residual_limit:
        raise ValueError(
            f"Fitted linear map L residual too large: max_abs_residual={max_abs_residual:.6g} "
            f"(limit < {max_abs_residual_limit:.6g})"
        )

    inverse = np.linalg.inv(matrix)
    if not np.all(np.isfinite(inverse)):
        raise ValueError("Inverse of fitted linear map L contains non-finite values")

    return LinearFitResult(
        matrix=matrix,
        inverse=inverse,
        determinant=determinant,
        rank=matrix_rank,
        singular_values=singular_values,
        max_abs_residual=max_abs_residual,
        rms_residual=rms_residual,
    )


def recover_larm_vertex_bytes(
    vertex_bytes: bytes,
    vertex_count: int,
    fit: LinearFitResult,
) -> bytes:
    """Recover rigid `larm` positions (`xyz @ inv(L)`) and normals (`normals @ L.T`), keeping UVs.

    UV bytes (the trailing 8 bytes of each 32-byte vertex record) are copied
    verbatim without float conversion so bit patterns are preserved exactly.
    """
    expected_bytes = vertex_count * VERTEX_STRIDE_BYTES
    if len(vertex_bytes) != expected_bytes:
        raise ValueError(
            f"Vertex buffer size mismatch: got {len(vertex_bytes)} bytes, expected {expected_bytes}"
        )
    if vertex_count == 0:
        return b""

    raw_rows = np.frombuffer(vertex_bytes, dtype=np.uint8).reshape(
        vertex_count, VERTEX_STRIDE_BYTES
    )
    floats = np.frombuffer(vertex_bytes, dtype=FLOAT32_LE).reshape(vertex_count, VERTEX_FLOATS)
    installed_xyz = floats[:, 0:3].astype(np.float64)
    installed_normals = floats[:, 3:6].astype(np.float64)

    recovered_xyz = installed_xyz @ fit.inverse
    transformed_normals = installed_normals @ fit.matrix.T

    # Renormalize non-zero normals; preserve exact zero normals without dividing by zero.
    normal_lengths = np.linalg.norm(transformed_normals, axis=1, keepdims=True)
    recovered_normals = np.zeros_like(transformed_normals)
    nonzero_mask = normal_lengths[:, 0] > 0.0
    recovered_normals[nonzero_mask] = (
        transformed_normals[nonzero_mask] / normal_lengths[nonzero_mask]
    )

    if not np.all(np.isfinite(recovered_xyz)):
        raise ValueError("Recovered larm vertex positions contain non-finite values")
    if not np.all(np.isfinite(recovered_normals)):
        raise ValueError("Recovered larm vertex normals contain non-finite values")

    out_rows = np.empty((vertex_count, VERTEX_STRIDE_BYTES), dtype=np.uint8)
    out_rows[:, 0:12] = np.ascontiguousarray(recovered_xyz, dtype=FLOAT32_LE).view(np.uint8)
    out_rows[:, 12:24] = np.ascontiguousarray(recovered_normals, dtype=FLOAT32_LE).view(np.uint8)
    # Copy UV bytes verbatim to preserve exact bit patterns.
    out_rows[:, 24:32] = raw_rows[:, 24:32]
    return out_rows.tobytes()


def build_larm_placement_records(joints: DonorJoints) -> BatchPlacementRecords:
    """Build BWMESH6 placement records for `larm`.

    - placement_frame = `torso`, offset = (0, 0, 0)
    - joint_frame = `` (blank), offset = (0, 0, 0)
    - anchor_control = `larm`, position = S - T
    """
    shoulder_rel_torso = joints.shoulder - joints.torso
    return BatchPlacementRecords(
        placement=FrameRecord("torso", (0.0, 0.0, 0.0)),
        joint=FrameRecord("", (0.0, 0.0, 0.0)),
        anchor=FrameRecord(
            "larm",
            (
                float(shoulder_rel_torso[0]),
                float(shoulder_rel_torso[1]),
                float(shoulder_rel_torso[2]),
            ),
        ),
    )


def build_lhand_placement_records(
    joints: DonorJoints,
    native_larm_rel_torso: np.ndarray,
) -> BatchPlacementRecords:
    """Build BWMESH6 placement records for every `lhand` batch.

    - placement_frame = `larm`, offset = (0, 0, 0)
    - joint_frame = `torso`, offset = (S - T) - native_larm_rel_torso
    - anchor_control = `lhand`, position = F - S
    """
    native_larm_vec = np.asarray(native_larm_rel_torso, dtype=np.float64)
    if native_larm_vec.shape != (3,) or not np.all(np.isfinite(native_larm_vec)):
        raise ValueError(
            f"native_larm_rel_torso must be a finite 3D vector, got {native_larm_vec!r}"
        )

    shoulder_rel_torso = joints.shoulder - joints.torso
    joint_offset = shoulder_rel_torso - native_larm_vec
    forearm_rel_shoulder = joints.forearm - joints.shoulder

    return BatchPlacementRecords(
        placement=FrameRecord("larm", (0.0, 0.0, 0.0)),
        joint=FrameRecord(
            "torso",
            (float(joint_offset[0]), float(joint_offset[1]), float(joint_offset[2])),
        ),
        anchor=FrameRecord(
            "lhand",
            (
                float(forearm_rel_shoulder[0]),
                float(forearm_rel_shoulder[1]),
                float(forearm_rel_shoulder[2]),
            ),
        ),
    )


def validate_lod_batches(
    batches: list[MeshBatch],
    lod_label: str,
    expected_larm_vertices: int | None = None,
) -> MeshBatch:
    """Validate expected `larm` and `lhand` batch counts and return the single `larm` batch."""
    larm_batches = [batch for batch in batches if batch.owner_name == "larm"]
    lhand_batches = [batch for batch in batches if batch.owner_name == "lhand"]

    if len(larm_batches) != EXPECTED_LARM_BATCH_COUNT:
        raise ValueError(
            f"{lod_label}: expected {EXPECTED_LARM_BATCH_COUNT} 'larm' batch, "
            f"found {len(larm_batches)}"
        )
    if len(lhand_batches) != EXPECTED_LHAND_BATCH_COUNT:
        raise ValueError(
            f"{lod_label}: expected {EXPECTED_LHAND_BATCH_COUNT} 'lhand' batches, "
            f"found {len(lhand_batches)}"
        )

    larm_batch = larm_batches[0]
    if larm_batch.vertex_count == 0:
        raise ValueError(f"{lod_label}: 'larm' batch has zero vertices")
    if expected_larm_vertices is not None and larm_batch.vertex_count != expected_larm_vertices:
        raise ValueError(
            f"{lod_label}: 'larm' vertex count {larm_batch.vertex_count} does not match "
            f"expected {expected_larm_vertices}"
        )

    return larm_batch


def convert_lod_bwmesh2_to_bwmesh6(
    bwmesh2_bytes: bytes,
    fit: LinearFitResult,
    larm_records: BatchPlacementRecords,
    lhand_records: BatchPlacementRecords,
    lod_label: str,
    expected_larm_vertices: int | None = None,
) -> tuple[bytes, int]:
    """Convert one LOD from BWMESH2 to BWMESH6, recovering only `larm` geometry."""
    batches = parse_bwmesh2(bwmesh2_bytes)
    validate_lod_batches(batches, lod_label=lod_label, expected_larm_vertices=expected_larm_vertices)

    larm_frame_block = larm_records.pack()
    lhand_frame_block = lhand_records.pack()

    chunks: list[bytes] = [HEADER_STRUCT.pack(BWMESH6_MAGIC, len(batches))]

    for batch in batches:
        owner_name = batch.owner_name
        if owner_name == "larm":
            frame_block = larm_frame_block
            output_vertex_bytes = recover_larm_vertex_bytes(
                batch.vertex_bytes, batch.vertex_count, fit
            )
        elif owner_name == "lhand":
            frame_block = lhand_frame_block
            output_vertex_bytes = batch.vertex_bytes
        else:
            frame_block = EMPTY_FRAME_BLOCK
            output_vertex_bytes = batch.vertex_bytes

        chunks.append(batch.owner_raw)
        chunks.append(batch.visibility_raw)
        chunks.append(frame_block)
        chunks.append(BATCH_META_STRUCT.pack(batch.vertex_count, batch.color))
        chunks.append(output_vertex_bytes)

    bwmesh6_bytes = b"".join(chunks)
    expected_output_size = len(bwmesh2_bytes) + len(batches) * FRAME_BLOCK_SIZE
    if len(bwmesh6_bytes) != expected_output_size:
        raise AssertionError(
            f"{lod_label}: output size {len(bwmesh6_bytes)} != expected {expected_output_size}"
        )
    return bwmesh6_bytes, len(batches)


def fit_and_convert_lods(
    lod0_bwmesh2: bytes,
    lod1_bwmesh2: bytes,
    donor_larm_corners_native: np.ndarray,
    donor_joints_native: DonorJoints,
    native_larm_rel_torso: np.ndarray,
) -> tuple[bytes, bytes, LinearFitResult, int, int]:
    """Fit `L` from donor LOD0 `larm` corners to installed LOD0 `larm` and convert both LODs."""
    donor_corners = np.asarray(donor_larm_corners_native, dtype=np.float64)
    if donor_corners.ndim != 2 or donor_corners.shape[1] != 3:
        raise ValueError(
            f"Expected donor_larm_corners_native shape (N, 3), got {donor_corners.shape}"
        )

    lod0_batches = parse_bwmesh2(lod0_bwmesh2)
    lod0_larm_batch = validate_lod_batches(
        lod0_batches,
        lod_label="LOD0",
        expected_larm_vertices=donor_corners.shape[0],
    )

    installed_lod0_larm_xyz, _ = extract_batch_positions_and_normals(lod0_larm_batch)
    donor_corners_rel_s = donor_corners - donor_joints_native.shoulder

    fit = fit_larm_linear_map(donor_corners_rel_s, installed_lod0_larm_xyz)
    larm_records = build_larm_placement_records(donor_joints_native)
    lhand_records = build_lhand_placement_records(donor_joints_native, native_larm_rel_torso)

    lod0_bwmesh6, lod0_batch_count = convert_lod_bwmesh2_to_bwmesh6(
        lod0_bwmesh2,
        fit=fit,
        larm_records=larm_records,
        lhand_records=lhand_records,
        lod_label="LOD0",
        expected_larm_vertices=donor_corners.shape[0],
    )
    lod1_bwmesh6, lod1_batch_count = convert_lod_bwmesh2_to_bwmesh6(
        lod1_bwmesh2,
        fit=fit,
        larm_records=larm_records,
        lhand_records=lhand_records,
        lod_label="LOD1",
        expected_larm_vertices=None,
    )

    return lod0_bwmesh6, lod1_bwmesh6, fit, lod0_batch_count, lod1_batch_count


def read_verified_payload(pack_root: Path, expected_sha256: str, label: str) -> bytes:
    """Read `<pack_root>/payload/<expected_sha256>.bin` and verify its SHA-256 digest."""
    payload_path = pack_root / "payload" / f"{expected_sha256}.bin"
    if not payload_path.is_file():
        raise FileNotFoundError(f"Missing {label} payload file: {payload_path}")

    data = payload_path.read_bytes()
    actual_sha256 = hashlib.sha256(data).hexdigest()
    if actual_sha256 != expected_sha256:
        raise ValueError(
            f"{label} payload SHA-256 mismatch for {payload_path}: "
            f"expected {expected_sha256}, got {actual_sha256}"
        )
    return data


def prepare_fresh_output_dir(output_dir: Path) -> None:
    """Ensure `output_dir` is a fresh directory (non-existent or empty) so nothing is overwritten."""
    if output_dir.exists():
        if not output_dir.is_dir():
            raise FileExistsError(f"Output path exists and is not a directory: {output_dir}")
        existing_entries = list(output_dir.iterdir())
        if existing_entries:
            raise FileExistsError(
                f"Output directory is not fresh (contains {len(existing_entries)} item(s)): "
                f"{output_dir}"
            )
    else:
        output_dir.mkdir(parents=True, exist_ok=False)


def write_new_file(path: Path, data: bytes) -> None:
    """Write a brand-new file using exclusive creation (`xb`) to prevent overwrites."""
    with path.open("xb") as handle:
        handle.write(data)


def extract_cli_args(argv: list[str]) -> list[str]:
    """Return arguments after `--` when launched under Blender, or `argv[1:]` directly."""
    if "--" in argv:
        separator_index = argv.index("--")
        return argv[separator_index + 1 :]
    return argv[1:]


def parse_cli_args(argv: list[str]) -> argparse.Namespace:
    """Parse CLI arguments after `--`."""
    parser = argparse.ArgumentParser(
        prog="fit_thor_arm.py",
        description=(
            "Fit Thor left-arm BWMESH6 geometry and anchor placement from a donor .blend "
            "and installed BWMESH2 pack payloads."
        ),
    )
    parser.add_argument("donor_blend", type=Path, help="Path to original donor .blend file")
    parser.add_argument("pack_root", type=Path, help="Path to installed pack root directory")
    parser.add_argument("output_dir", type=Path, help="Path to fresh output directory")
    parser.add_argument(
        "native_larm_rel_torso_x",
        type=float,
        help="Original native larm translation relative to torso (X, native coordinates)",
    )
    parser.add_argument(
        "native_larm_rel_torso_y",
        type=float,
        help="Original native larm translation relative to torso (Y, native coordinates)",
    )
    parser.add_argument(
        "native_larm_rel_torso_z",
        type=float,
        help="Original native larm translation relative to torso (Z, native coordinates)",
    )

    args = parser.parse_args(extract_cli_args(argv))
    translation = (
        args.native_larm_rel_torso_x,
        args.native_larm_rel_torso_y,
        args.native_larm_rel_torso_z,
    )
    if not all(math.isfinite(value) for value in translation):
        raise ValueError(
            f"Native larm relative torso translation must be finite, got {translation}"
        )
    return args


def _find_lod0_mesh_object(bpy_module: object) -> object:
    """Locate the donor LOD0 mesh carrying `Upperarm_Left_DM0` with an armature parent."""
    candidates = [
        obj
        for obj in bpy_module.data.objects
        if obj.type == "MESH"
        and DONOR_LARM_VERTEX_GROUP in obj.vertex_groups
        and obj.parent is not None
        and obj.parent.type == "ARMATURE"
    ]
    if not candidates:
        raise ValueError(
            f"No MESH object found with vertex group '{DONOR_LARM_VERTEX_GROUP}' "
            "and an ARMATURE parent"
        )
    if len(candidates) == 1:
        return candidates[0]

    lod0_named = [obj for obj in candidates if "lod0" in obj.name.lower()]
    if len(lod0_named) == 1:
        return lod0_named[0]

    candidate_names = ", ".join(obj.name for obj in candidates)
    raise ValueError(
        f"Ambiguous donor LOD0 mesh candidates with '{DONOR_LARM_VERTEX_GROUP}': "
        f"{candidate_names}"
    )


def load_donor_blend_data(
    blend_path: Path,
) -> tuple[np.ndarray, DonorJoints, str, str, thor_donor_socket.DonorSocketExtraction]:
    """Open the donor `.blend` read-only with scripts disabled and extract native geometry/joints.

    Imports `bpy` and `mathutils` lazily so the rest of this module remains
    importable in standard Python without Blender.
    """
    if not blend_path.is_file():
        raise FileNotFoundError(f"Donor .blend file not found: {blend_path}")

    import bpy  # noqa: PLC0415
    from mathutils import Matrix  # noqa: PLC0415

    # Load read-only with scripts disabled; this tool never saves the donor .blend.
    bpy.ops.wm.open_mainfile(filepath=str(blend_path), load_ui=False, use_scripts=False)

    lod0_mesh_obj = _find_lod0_mesh_object(bpy)
    rig = lod0_mesh_obj.parent
    if rig is None or rig.type != "ARMATURE":
        raise ValueError(f"LOD0 mesh '{lod0_mesh_obj.name}' has no ARMATURE parent")

    # Clear animation and reset pose bone transforms to identity before evaluating rest state.
    if rig.animation_data is not None:
        rig.animation_data_clear()
    if lod0_mesh_obj.animation_data is not None:
        lod0_mesh_obj.animation_data_clear()

    identity_matrix = Matrix.Identity(4)
    if rig.pose is not None:
        for pose_bone in rig.pose.bones:
            pose_bone.matrix_basis = identity_matrix.copy()

    bpy.context.view_layer.update()

    # Read rest bone heads in world space: rig.matrix_world @ bone.head_local.
    required_bones = (
        BONE_UPPERARM_LEFT,
        BONE_ELBOW_LEFT,
        BONE_FOREARM_LEFT,
        BONE_TORSO_TWIST,
    )
    world_heads_donor: dict[str, np.ndarray] = {}
    for bone_name in required_bones:
        bone = rig.data.bones.get(bone_name)
        if bone is None:
            raise ValueError(
                f"Required bone '{bone_name}' not found in armature '{rig.name}'"
            )
        head_world = rig.matrix_world @ bone.head_local
        world_heads_donor[bone_name] = np.array(
            [float(head_world.x), float(head_world.y), float(head_world.z)],
            dtype=np.float64,
        )

    donor_joints_native = DonorJoints(
        shoulder=donor_to_native(world_heads_donor[BONE_UPPERARM_LEFT]),
        elbow=donor_to_native(world_heads_donor[BONE_ELBOW_LEFT]),
        forearm=donor_to_native(world_heads_donor[BONE_FOREARM_LEFT]),
        torso=donor_to_native(world_heads_donor[BONE_TORSO_TWIST]),
    )

    # Extract evaluated weapon socket offset and ordered world-space triangle corners.
    depsgraph = bpy.context.evaluated_depsgraph_get()
    donor_socket = thor_donor_socket.extract_donor_weapon_socket(
        objects=bpy.data.objects,
        rig=rig,
        depsgraph=depsgraph,
        donor_to_native_fn=donor_to_native,
    )
    eval_obj = lod0_mesh_obj.evaluated_get(depsgraph)
    eval_mesh = eval_obj.to_mesh()
    try:
        vertex_group = eval_obj.vertex_groups.get(DONOR_LARM_VERTEX_GROUP)
        if vertex_group is None:
            raise ValueError(
                f"Evaluated mesh '{eval_obj.name}' is missing vertex group "
                f"'{DONOR_LARM_VERTEX_GROUP}'"
            )
        group_index = vertex_group.index

        member_vertex_indices = {
            vertex.index
            for vertex in eval_mesh.vertices
            if any(
                entry.group == group_index and entry.weight > 0.0
                for entry in vertex.groups
            )
        }

        eval_mesh.calc_loop_triangles()
        world_matrix = eval_obj.matrix_world
        corners_donor: list[tuple[float, float, float]] = []
        for tri in eval_mesh.loop_triangles:
            for vertex_index in tri.vertices:
                if vertex_index in member_vertex_indices:
                    world_co = world_matrix @ eval_mesh.vertices[vertex_index].co
                    corners_donor.append(
                        (float(world_co.x), float(world_co.y), float(world_co.z))
                    )
    finally:
        eval_obj.to_mesh_clear()

    if len(corners_donor) != EXPECTED_DONOR_LARM_CORNERS:
        raise ValueError(
            f"Unexpected '{DONOR_LARM_VERTEX_GROUP}' triangle corner count: "
            f"expected {EXPECTED_DONOR_LARM_CORNERS}, got {len(corners_donor)}"
        )

    donor_corners_native = donor_to_native(np.asarray(corners_donor, dtype=np.float64))
    return donor_corners_native, donor_joints_native, rig.name, lod0_mesh_obj.name, donor_socket


def refit_surface_materials(pack_root: Path, original_mesh: bytes, fitted_mesh: bytes) -> bytes:
    """Refit surface materials for a mesh, preserving all bytes except offset 24:32."""

    # Load the pinned sidecar
    sidecar_data = read_verified_payload(
        pack_root,
        expected_sha256='bf7aadf4e3705bd408ea6bb6dd7694ce8d29a8e465345d5bd3b611456ccab473',
        label='surface_materials'
    )

    # Temporarily add the path to the remaster-launcher module
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "remaster-launcher"))
    try:
        import surface_materials
    finally:
        sys.path.pop(0)

    # Get mesh identities
    original_identity = surface_materials.mesh_uv_identity(original_mesh)
    fitted_identity = surface_materials.mesh_uv_identity(fitted_mesh)

    # Validate original sidecar
    surface_materials.read_surface_materials(
        sidecar_data,
        expected_asset_id='thor:close',
        expected_mesh_uv_hash=original_identity
    )

    # Construct new sidecar data with the new identity
    new_sidecar_data = (
        sidecar_data[:24] +
        struct.pack('<Q', fitted_identity) +
        sidecar_data[32:]
    )

    # Validate updated sidecar against new identity
    surface_materials.read_surface_materials(
        new_sidecar_data,
        expected_asset_id='thor:close',
        expected_mesh_uv_hash=fitted_identity
    )

    return new_sidecar_data


def main(argv: list[str] | None = None) -> int:
    """CLI entrypoint for offline Blender fitting."""
    args = parse_cli_args(sys.argv if argv is None else argv)
    native_larm_rel_torso = np.array(
        [
            args.native_larm_rel_torso_x,
            args.native_larm_rel_torso_y,
            args.native_larm_rel_torso_z,
        ],
        dtype=np.float64,
    )

    prepare_fresh_output_dir(args.output_dir)

    lod0_bwmesh2 = read_verified_payload(args.pack_root, LOD0_SHA256, label="LOD0")
    lod1_bwmesh2 = read_verified_payload(args.pack_root, LOD1_SHA256, label="LOD1")

    (
        donor_corners_native,
        donor_joints_native,
        rig_name,
        mesh_name,
        donor_socket,
    ) = load_donor_blend_data(args.donor_blend)

    lod0_bwmesh6, lod1_bwmesh6, fit, lod0_batches, lod1_batches = fit_and_convert_lods(
        lod0_bwmesh2=lod0_bwmesh2,
        lod1_bwmesh2=lod1_bwmesh2,
        donor_larm_corners_native=donor_corners_native,
        donor_joints_native=donor_joints_native,
        native_larm_rel_torso=native_larm_rel_torso,
    )

    lod0_output_path = args.output_dir / "thor-lod0.bin"
    lod1_output_path = args.output_dir / "thor-lod1.bin"
    socket_output_path = args.output_dir / thor_donor_socket.SOCKET_FILENAME
    materials = refit_surface_materials(args.pack_root, lod0_bwmesh2, lod0_bwmesh6)
    socket_payload = thor_donor_socket.build_thor_socket_payload(
        offset_native=donor_socket.offset_native,
        lod0_bwmesh6=lod0_bwmesh6,
        lod1_bwmesh6=lod1_bwmesh6,
    )
    socket_json_bytes = thor_donor_socket.serialize_thor_socket_json(socket_payload)
    write_new_file(args.output_dir / "thor-materials.bin", materials)
    write_new_file(lod0_output_path, lod0_bwmesh6)
    write_new_file(lod1_output_path, lod1_bwmesh6)
    write_new_file(socket_output_path, socket_json_bytes)

    larm_records = build_larm_placement_records(donor_joints_native)
    lhand_records = build_lhand_placement_records(donor_joints_native, native_larm_rel_torso)

    lod0_out_sha = hashlib.sha256(lod0_bwmesh6).hexdigest()
    lod1_out_sha = hashlib.sha256(lod1_bwmesh6).hexdigest()
    socket_out_sha = hashlib.sha256(socket_json_bytes).hexdigest()

    print(f"Donor blend: {args.donor_blend}")
    print(f"Donor rig: {rig_name} | LOD0 mesh: {mesh_name}")
    print(f"Donor {DONOR_LARM_VERTEX_GROUP} corners: {donor_corners_native.shape[0]}")
    print(f"Native joint S (Upperarm_Left): {donor_joints_native.shoulder.tolist()}")
    print(f"Native joint E (Elbow_Left):    {donor_joints_native.elbow.tolist()}")
    print(f"Native joint F (Forearm_Left):  {donor_joints_native.forearm.tolist()}")
    print(f"Native joint T (Torso_Twist):   {donor_joints_native.torso.tolist()}")
    print(f"Native larm rel torso input:    {native_larm_rel_torso.tolist()}")
    print(f"Fitted L (row-vector):\n{fit.matrix}")
    print(
        f"Fit metrics: rank={fit.rank}, det={fit.determinant:.8f}, "
        f"max_abs_residual={fit.max_abs_residual:.3e}, "
        f"rms_residual={fit.rms_residual:.3e}, "
        f"singular_values={fit.singular_values.tolist()}"
    )
    print(
        f"larm records: placement=({larm_records.placement.name!r}, {larm_records.placement.offset}), "
        f"joint=({larm_records.joint.name!r}, {larm_records.joint.offset}), "
        f"anchor=({larm_records.anchor.name!r}, {larm_records.anchor.offset})"
    )
    print(
        f"lhand records: placement=({lhand_records.placement.name!r}, "
        f"{lhand_records.placement.offset}), "
        f"joint=({lhand_records.joint.name!r}, {lhand_records.joint.offset}), "
        f"anchor=({lhand_records.anchor.name!r}, {lhand_records.anchor.offset})"
    )
    print(
        f"Donor weapon socket: armature={donor_socket.weapon_armature_name!r}, "
        f"bone={donor_socket.fire_bone_name!r}, "
        f"offset={list(donor_socket.offset_native)}, "
        f"norm={donor_socket.offset_norm:.6f}"
    )
    print(
        f"Wrote {lod0_output_path}: {len(lod0_bwmesh6)} bytes, "
        f"{lod0_batches} batches, sha256={lod0_out_sha}"
    )
    print(
        f"Wrote {lod1_output_path}: {len(lod1_bwmesh6)} bytes, "
        f"{lod1_batches} batches, sha256={lod1_out_sha}"
    )
    print(
        f"Wrote {socket_output_path}: {len(socket_json_bytes)} bytes, "
        f"sha256={socket_out_sha}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
