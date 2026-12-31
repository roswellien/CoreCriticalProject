"""Unit tests for the pure-NumPy core of `tools/packs/fit_thor_arm.py`."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import fit_thor_arm as fta  # noqa: E402
import thor_donor_socket as tds  # noqa: E402


def _pack_vertex_buffer(
    positions: np.ndarray,
    normals: np.ndarray,
    uv_raw_bytes: bytes | None = None,
) -> bytes:
    """Pack `(positions, normals)` and optional raw 8-byte UVs into BWMESH vertex bytes."""
    count = positions.shape[0]
    rows = np.empty((count, fta.VERTEX_STRIDE_BYTES), dtype=np.uint8)
    rows[:, 0:12] = np.ascontiguousarray(positions, dtype=fta.FLOAT32_LE).view(np.uint8)
    rows[:, 12:24] = np.ascontiguousarray(normals, dtype=fta.FLOAT32_LE).view(np.uint8)
    if uv_raw_bytes is None:
        default_uv = np.zeros((count, 2), dtype=fta.FLOAT32_LE)
        rows[:, 24:32] = default_uv.view(np.uint8)
    else:
        rows[:, 24:32] = np.frombuffer(uv_raw_bytes, dtype=np.uint8).reshape(count, 8)
    return rows.tobytes()


def _pack_bwmesh2(batches: list[tuple[bytes, bytes, int, int, bytes]]) -> bytes:
    """Build a synthetic little-endian BWMESH2 payload."""
    chunks: list[bytes] = [fta.HEADER_STRUCT.pack(fta.BWMESH2_MAGIC, len(batches))]
    for owner_raw, visibility_raw, vertex_count, color, vertex_bytes in batches:
        chunks.append(owner_raw)
        chunks.append(visibility_raw)
        chunks.append(fta.BATCH_META_STRUCT.pack(vertex_count, color))
        chunks.append(vertex_bytes)
    return b"".join(chunks)


def _pad32(name: str, extra_tail: bytes = b"") -> bytes:
    """Create a 32-byte NUL-padded ASCII field, optionally with bytes after the NUL."""
    encoded = name.encode("ascii") + b"\x00" + extra_tail
    if len(encoded) > 32:
        raise ValueError("Field exceeds 32 bytes")
    return encoded.ljust(32, b"\x00")


def _parse_bwmesh6(data: bytes) -> list[dict[str, object]]:
    """Parse a BWMESH6 payload into dicts for test assertions."""
    magic, batch_count = fta.HEADER_STRUCT.unpack_from(data, 0)
    if magic != fta.BWMESH6_MAGIC:
        raise AssertionError(f"Expected BWMESH6 magic, got {magic!r}")

    offset = fta.HEADER_STRUCT.size
    parsed: list[dict[str, object]] = []
    for _ in range(batch_count):
        owner_raw, visibility_raw = fta.BATCH_PREFIX_STRUCT.unpack_from(data, offset)
        offset += fta.BATCH_PREFIX_STRUCT.size

        frame_block = data[offset : offset + fta.FRAME_BLOCK_SIZE]
        records: list[tuple[str, tuple[float, float, float]]] = []
        for record_index in range(fta.FRAME_RECORDS_PER_BATCH):
            rec_offset = offset + record_index * fta.FRAME_RECORD_STRUCT.size
            name_raw, ox, oy, oz = fta.FRAME_RECORD_STRUCT.unpack_from(data, rec_offset)
            records.append((name_raw.split(b"\x00", 1)[0].decode("ascii"), (ox, oy, oz)))
        offset += fta.FRAME_BLOCK_SIZE

        vertex_count, color = fta.BATCH_META_STRUCT.unpack_from(data, offset)
        offset += fta.BATCH_META_STRUCT.size

        byte_len = vertex_count * fta.VERTEX_STRIDE_BYTES
        vertex_bytes = data[offset : offset + byte_len]
        offset += byte_len

        parsed.append(
            {
                "owner_raw": owner_raw,
                "owner_name": owner_raw.split(b"\x00", 1)[0].decode("ascii"),
                "visibility_raw": visibility_raw,
                "frame_block": frame_block,
                "records": records,
                "vertex_count": vertex_count,
                "color": color,
                "vertex_bytes": vertex_bytes,
            }
        )

    if offset != len(data):
        raise AssertionError(f"BWMESH6 trailing bytes: {len(data) - offset}")
    return parsed


def _make_tetrahedron_triangles() -> tuple[np.ndarray, np.ndarray]:
    """Return 4 triangles (12 corners) and their unit face normals in rigid space."""
    v0 = np.array([0.0, 0.0, 0.0], dtype=np.float64)
    v1 = np.array([1.2, 0.1, -0.2], dtype=np.float64)
    v2 = np.array([-0.3, 1.5, 0.4], dtype=np.float64)
    v3 = np.array([0.2, 0.3, 1.7], dtype=np.float64)

    tris = [
        (v0, v1, v2),
        (v0, v3, v1),
        (v0, v2, v3),
        (v1, v3, v2),
    ]
    positions: list[np.ndarray] = []
    normals: list[np.ndarray] = []
    for a, b, c in tris:
        face_normal = np.cross(b - a, c - a)
        face_normal = face_normal / np.linalg.norm(face_normal)
        positions.extend([a, b, c])
        normals.extend([face_normal, face_normal, face_normal])

    return np.asarray(positions, dtype=np.float64), np.asarray(normals, dtype=np.float64)


class TestFitThorArm(unittest.TestCase):
    """Tests covering affine recovery, normals, anchors, byte preservation, and rejections."""

    def test_donor_to_native_mapping(self) -> None:
        donor_vec = np.array([1.5, -2.25, 3.75], dtype=np.float64)
        native_vec = fta.donor_to_native(donor_vec)
        np.testing.assert_allclose(native_vec, [2.25, 3.75, -1.5])

        donor_batch = np.array([[1.0, 2.0, 3.0], [-4.0, 5.0, -6.0]], dtype=np.float64)
        native_batch = fta.donor_to_native(donor_batch)
        np.testing.assert_allclose(
            native_batch,
            [[-2.0, 3.0, -1.0], [-5.0, -6.0, 4.0]],
        )

    def test_synthetic_linear_recovery_normals_anchors_and_byte_preservation(self) -> None:
        # Build a positive-determinant linear map with rotation, anisotropic scale, and shear.
        linear_map_true = np.array(
            [
                [1.15, 0.22, -0.18],
                [-0.14, 0.88, 0.31],
                [0.25, -0.19, 1.07],
            ],
            dtype=np.float64,
        )
        self.assertGreater(np.linalg.det(linear_map_true), 0.0)

        # Donor joints in native coordinates.
        joints = fta.DonorJoints(
            shoulder=np.array([-1.8, 3.6, 0.4], dtype=np.float64),
            elbow=np.array([-2.1, 2.4, 0.9], dtype=np.float64),
            forearm=np.array([-2.3, 1.9, 1.8], dtype=np.float64),
            torso=np.array([0.0, 3.1, -0.2], dtype=np.float64),
        )
        native_larm_rel_torso = np.array([-1.5, 0.35, 0.25], dtype=np.float64)

        # Synthetic LOD0 and LOD1 rigid larm geometry relative to S.
        lod0_rigid_rel_s, lod0_rigid_normals = _make_tetrahedron_triangles()
        lod0_donor_world_native = lod0_rigid_rel_s + joints.shoulder

        # LOD1 has a different vertex count (6 corners) transformed by the same linear map L.
        lod1_rigid_rel_s = lod0_rigid_rel_s[:6] * 0.8 + np.array([0.05, -0.1, 0.02])
        lod1_rigid_normals = lod0_rigid_normals[:6].copy()
        # Include an exact zero normal on one vertex to verify no NaN during renormalization.
        lod1_rigid_normals[5] = np.array([0.0, 0.0, 0.0], dtype=np.float64)

        # Forward-transform installed positions (p @ L) and normals (normalize(n @ inv(L).T)).
        forward_normal_matrix = np.linalg.inv(linear_map_true).T
        lod0_installed_xyz = lod0_rigid_rel_s @ linear_map_true
        lod0_installed_normals = lod0_rigid_normals @ forward_normal_matrix
        lod0_installed_normals /= np.linalg.norm(lod0_installed_normals, axis=1, keepdims=True)

        lod1_installed_xyz = lod1_rigid_rel_s @ linear_map_true
        lod1_installed_normals = lod1_rigid_normals @ forward_normal_matrix
        lod1_lengths = np.linalg.norm(lod1_installed_normals, axis=1, keepdims=True)
        lod1_nonzero = lod1_lengths[:, 0] > 0.0
        lod1_installed_normals[lod1_nonzero] /= lod1_lengths[lod1_nonzero]

        # Distinctive UV bit patterns (including -0.0 = 0x80000000) to verify exact bit preservation.
        lod0_larm_uv = b"".join(
            struct.pack("<II", 0x80000000 if idx % 2 == 0 else 0x3F000000 + idx, 0x3E800000 + idx)
            for idx in range(lod0_rigid_rel_s.shape[0])
        )
        lod1_larm_uv = b"".join(
            struct.pack("<II", 0x80000000 + idx, 0x3F400000 + idx)
            for idx in range(lod1_rigid_rel_s.shape[0])
        )

        # Unrelated batches with distinctive raw bytes (including post-NUL padding bytes).
        torso_bytes = bytes(range(64))  # 2 vertices * 32 bytes
        rarm_bytes = bytes(reversed(range(32)))  # 1 vertex * 32 bytes
        lhand_bytes_a = bytes((i * 7 + 3) % 256 for i in range(32))
        lhand_bytes_b = bytes((i * 11 + 5) % 256 for i in range(64))
        lhand_bytes_c = bytes((i * 13 + 9) % 256 for i in range(32))

        lod0_batches_in = [
            (_pad32("torso", b"XY"), _pad32("torso_vis", b"Z"), 2, 0x11223344, torso_bytes),
            (
                _pad32("larm", b"AB"),
                _pad32("larm_vis"),
                lod0_rigid_rel_s.shape[0],
                0xAABBCCDD,
                _pack_vertex_buffer(lod0_installed_xyz, lod0_installed_normals, lod0_larm_uv),
            ),
            (_pad32("lhand"), _pad32("lhand_a"), 1, 0x01020304, lhand_bytes_a),
            (_pad32("lhand"), _pad32("lhand_b"), 2, 0x05060708, lhand_bytes_b),
            (_pad32("lhand"), _pad32("lhand_c"), 1, 0x090A0B0C, lhand_bytes_c),
            (_pad32("rarm"), _pad32("rarm_vis"), 1, 0x55667788, rarm_bytes),
        ]
        lod1_batches_in = [
            (_pad32("torso"), _pad32("torso_vis"), 2, 0x11223344, torso_bytes),
            (
                _pad32("larm"),
                _pad32("larm_vis"),
                lod1_rigid_rel_s.shape[0],
                0xAABBCCDD,
                _pack_vertex_buffer(lod1_installed_xyz, lod1_installed_normals, lod1_larm_uv),
            ),
            (_pad32("lhand"), _pad32("lhand_a"), 1, 0x01020304, lhand_bytes_a),
            (_pad32("lhand"), _pad32("lhand_b"), 2, 0x05060708, lhand_bytes_b),
            (_pad32("lhand"), _pad32("lhand_c"), 1, 0x090A0B0C, lhand_bytes_c),
        ]

        lod0_bwmesh2 = _pack_bwmesh2(lod0_batches_in)
        lod1_bwmesh2 = _pack_bwmesh2(lod1_batches_in)

        lod0_bwmesh6, lod1_bwmesh6, fit, lod0_count, lod1_count = fta.fit_and_convert_lods(
            lod0_bwmesh2=lod0_bwmesh2,
            lod1_bwmesh2=lod1_bwmesh2,
            donor_larm_corners_native=lod0_donor_world_native,
            donor_joints_native=joints,
            native_larm_rel_torso=native_larm_rel_torso,
        )

        self.assertEqual(lod0_count, len(lod0_batches_in))
        self.assertEqual(lod1_count, len(lod1_batches_in))
        self.assertEqual(
            len(lod0_bwmesh6), len(lod0_bwmesh2) + len(lod0_batches_in) * fta.FRAME_BLOCK_SIZE
        )
        self.assertEqual(
            len(lod1_bwmesh6), len(lod1_bwmesh2) + len(lod1_batches_in) * fta.FRAME_BLOCK_SIZE
        )

        # Verify fitted linear map matches L_true and passes quality metrics.
        np.testing.assert_allclose(fit.matrix, linear_map_true, atol=1e-6)
        self.assertEqual(fit.rank, 3)
        self.assertGreater(fit.determinant, 0.0)
        self.assertLess(fit.max_abs_residual, fta.MAX_ABS_RESIDUAL_LIMIT)

        # Parse output BWMESH6 files and check every batch.
        lod0_out = _parse_bwmesh6(lod0_bwmesh6)
        lod1_out = _parse_bwmesh6(lod1_bwmesh6)

        expected_s_minus_t = joints.shoulder - joints.torso
        expected_lhand_joint = expected_s_minus_t - native_larm_rel_torso
        expected_f_minus_s = joints.forearm - joints.shoulder

        for batches_in, batches_out in ((lod0_batches_in, lod0_out), (lod1_batches_in, lod1_out)):
            self.assertEqual(len(batches_out), len(batches_in))
            for orig, out in zip(batches_in, batches_out):
                owner_raw, vis_raw, vcount, color, orig_vbytes = orig
                self.assertEqual(out["owner_raw"], owner_raw)
                self.assertEqual(out["visibility_raw"], vis_raw)
                self.assertEqual(out["vertex_count"], vcount)
                self.assertEqual(out["color"], color)

                owner_name = out["owner_name"]
                records = out["records"]
                if owner_name == "larm":
                    self.assertEqual(records[0][0], "torso")
                    np.testing.assert_allclose(records[0][1], (0.0, 0.0, 0.0), atol=1e-7)
                    self.assertEqual(records[1][0], "")
                    np.testing.assert_allclose(records[1][1], (0.0, 0.0, 0.0), atol=1e-7)
                    self.assertEqual(records[2][0], "larm")
                    np.testing.assert_allclose(records[2][1], expected_s_minus_t, atol=1e-6)
                elif owner_name == "lhand":
                    self.assertEqual(records[0][0], "larm")
                    np.testing.assert_allclose(records[0][1], (0.0, 0.0, 0.0), atol=1e-7)
                    self.assertEqual(records[1][0], "torso")
                    np.testing.assert_allclose(records[1][1], expected_lhand_joint, atol=1e-6)
                    self.assertEqual(records[2][0], "lhand")
                    np.testing.assert_allclose(records[2][1], expected_f_minus_s, atol=1e-6)
                else:
                    self.assertEqual(out["frame_block"], fta.EMPTY_FRAME_BLOCK)
                    self.assertEqual(out["vertex_bytes"], orig_vbytes)

        # Verify recovered larm geometry, normals, and exact UV bit preservation for LOD0 and LOD1.
        for out_batch, expected_xyz, expected_normals, expected_uv in (
            (lod0_out[1], lod0_rigid_rel_s, lod0_rigid_normals, lod0_larm_uv),
            (lod1_out[1], lod1_rigid_rel_s, lod1_rigid_normals, lod1_larm_uv),
        ):
            vbytes = out_batch["vertex_bytes"]
            count = out_batch["vertex_count"]
            floats = np.frombuffer(vbytes, dtype=fta.FLOAT32_LE).reshape(count, fta.VERTEX_FLOATS)
            np.testing.assert_allclose(floats[:, 0:3], expected_xyz, atol=1e-5)
            np.testing.assert_allclose(floats[:, 3:6], expected_normals, atol=1e-5)

            raw_rows = np.frombuffer(vbytes, dtype=np.uint8).reshape(count, fta.VERTEX_STRIDE_BYTES)
            actual_uv_bytes = raw_rows[:, 24:32].tobytes()
            self.assertEqual(actual_uv_bytes, expected_uv)

        # Verify lhand vertex bytes are untouched across all 3 batches.
        self.assertEqual(lod0_out[2]["vertex_bytes"], lhand_bytes_a)
        self.assertEqual(lod0_out[3]["vertex_bytes"], lhand_bytes_b)
        self.assertEqual(lod0_out[4]["vertex_bytes"], lhand_bytes_c)

    def test_runtime_placement_equation_with_animated_rotations(self) -> None:
        """Verify the BWMESH6 anchor records keep larm at S-T and lhand at F-S under rotation."""
        joints = fta.DonorJoints(
            shoulder=np.array([-1.8, 3.6, 0.4], dtype=np.float64),
            elbow=np.array([-2.1, 2.4, 0.9], dtype=np.float64),
            forearm=np.array([-2.3, 1.9, 1.8], dtype=np.float64),
            torso=np.array([0.0, 3.1, -0.2], dtype=np.float64),
        )
        native_larm_rel_torso = np.array([-1.5, 0.35, 0.25], dtype=np.float64)

        larm_rec = fta.build_larm_placement_records(joints)
        lhand_rec = fta.build_lhand_placement_records(joints, native_larm_rel_torso)

        # Arbitrary 3D rotations for torso (around Y) and larm (around X).
        theta_t = 0.42
        r_torso = np.array(
            [
                [np.cos(theta_t), 0.0, np.sin(theta_t)],
                [0.0, 1.0, 0.0],
                [-np.sin(theta_t), 0.0, np.cos(theta_t)],
            ]
        )
        theta_a = -0.73
        r_larm = np.array(
            [
                [1.0, 0.0, 0.0],
                [0.0, np.cos(theta_a), -np.sin(theta_a)],
                [0.0, np.sin(theta_a), np.cos(theta_a)],
            ]
        )

        o_torso = np.array([10.0, 2.0, -5.0], dtype=np.float64)
        # Native shoulder translation relative to torso is constant during gameplay.
        o_larm = o_torso + r_torso @ native_larm_rel_torso
        o_lhand = np.array([7.5, -1.0, 3.0], dtype=np.float64)

        # Runtime placement for larm:
        larm_world = (
            o_larm
            + r_torso @ np.array(larm_rec.placement.offset)
            + (o_torso + r_torso @ np.array(larm_rec.anchor.offset) - o_larm)
        )
        expected_larm_world = o_torso + r_torso @ (joints.shoulder - joints.torso)
        np.testing.assert_allclose(larm_world, expected_larm_world, atol=1e-6)

        # Runtime placement for lhand:
        lhand_world = (
            o_lhand
            + r_larm @ np.array(lhand_rec.placement.offset)
            + r_torso @ np.array(lhand_rec.joint.offset)
            + (o_larm + r_larm @ np.array(lhand_rec.anchor.offset) - o_lhand)
        )
        expected_lhand_world = expected_larm_world + r_larm @ (joints.forearm - joints.shoulder)
        np.testing.assert_allclose(lhand_world, expected_lhand_world, atol=1e-6)

    def test_reject_rank_deficient_donor_points(self) -> None:
        coplanar = np.array(
            [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [1.0, 1.0, 0.0]],
            dtype=np.float64,
        )
        with self.assertRaisesRegex(ValueError, "rank-deficient"):
            fta.fit_larm_linear_map(coplanar, coplanar)

    def test_reject_rank_deficient_fitted_matrix(self) -> None:
        donor, _ = _make_tetrahedron_triangles()
        singular_map = np.array(
            [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 0.0]], dtype=np.float64
        )
        with self.assertRaisesRegex(ValueError, "full rank"):
            fta.fit_larm_linear_map(donor, donor @ singular_map)

    def test_reject_negative_determinant(self) -> None:
        donor, _ = _make_tetrahedron_triangles()
        reflection = np.diag([-1.0, 1.0, 1.0])
        with self.assertRaisesRegex(ValueError, "positive determinant"):
            fta.fit_larm_linear_map(donor, donor @ reflection)

    def test_reject_high_residual(self) -> None:
        donor, _ = _make_tetrahedron_triangles()
        installed = donor.copy()
        installed[0, 0] += 5e-4  # Exceeds 1e-4 limit.
        with self.assertRaisesRegex(ValueError, "residual too large"):
            fta.fit_larm_linear_map(donor, installed)

    def test_reject_invalid_bwmesh2_and_batch_counts(self) -> None:
        with self.assertRaisesRegex(ValueError, "Invalid BWMESH2 magic"):
            fta.parse_bwmesh2(b"BWMESH6\x00" + struct.pack("<I", 1))

        valid_batch = (_pad32("larm"), _pad32("vis"), 1, 0, b"\x00" * 32)
        bwmesh2 = _pack_bwmesh2([valid_batch])
        with self.assertRaisesRegex(ValueError, "trailing byte"):
            fta.parse_bwmesh2(bwmesh2 + b"\x00")

        with self.assertRaisesRegex(ValueError, "truncated"):
            fta.parse_bwmesh2(bwmesh2[:-1])

        # Missing lhand batches (0 instead of 3).
        batches = fta.parse_bwmesh2(bwmesh2)
        with self.assertRaisesRegex(ValueError, "expected 3 'lhand' batches"):
            fta.validate_lod_batches(batches, lod_label="LOD0")

    def test_payload_hash_verification_and_fresh_output_dir(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_str:
            tmp_root = Path(tmp_str)
            pack_root = tmp_root / "pack"
            payload_dir = pack_root / "payload"
            payload_dir.mkdir(parents=True)

            sample_bytes = b"sample-payload-data"
            good_sha = hashlib.sha256(sample_bytes).hexdigest()
            payload_path = payload_dir / f"{good_sha}.bin"
            payload_path.write_bytes(sample_bytes)

            self.assertEqual(
                fta.read_verified_payload(pack_root, good_sha, label="TEST"),
                sample_bytes,
            )

            # Corrupt the file under the same hash filename -> must fail.
            payload_path.write_bytes(b"corrupted-payload-data")
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                fta.read_verified_payload(pack_root, good_sha, label="TEST")

            # Fresh non-existent output dir succeeds.
            fresh_dir = tmp_root / "fresh_out"
            fta.prepare_fresh_output_dir(fresh_dir)
            self.assertTrue(fresh_dir.is_dir())

            # Writing a new file succeeds; preparing again when non-empty fails.
            out_file = fresh_dir / "thor-lod0.bin"
            fta.write_new_file(out_file, b"abc")
            with self.assertRaises(FileExistsError):
                fta.write_new_file(out_file, b"def")
            with self.assertRaisesRegex(FileExistsError, "not fresh"):
                fta.prepare_fresh_output_dir(fresh_dir)

    def test_cli_arg_parsing_with_blender_separator_and_negative_floats(self) -> None:
        argv = [
            "blender",
            "--background",
            "--python",
            "fit_thor_arm.py",
            "--",
            "donor.blend",
            "pack_root",
            "out_dir",
            "-1.25",
            "0.5",
            "-0.75",
        ]
        args = fta.parse_cli_args(argv)
        self.assertEqual(args.donor_blend, Path("donor.blend"))
        self.assertEqual(args.pack_root, Path("pack_root"))
        self.assertEqual(args.output_dir, Path("out_dir"))
        self.assertAlmostEqual(args.native_larm_rel_torso_x, -1.25)
        self.assertAlmostEqual(args.native_larm_rel_torso_y, 0.5)
        self.assertAlmostEqual(args.native_larm_rel_torso_z, -0.75)

        with self.assertRaisesRegex(ValueError, "must be finite"):
            fta.parse_cli_args(["fit_thor_arm.py", "a.blend", "pack", "out", "nan", "0", "0"])


class _FakeBone:
    """Synthetic Blender-like rest bone with `name` and `head_local`."""

    def __init__(self, name: str, head_local: tuple[float, float, float]) -> None:
        self.name = name
        self.head_local = np.array(head_local, dtype=np.float64)


class _FakeBoneCollection:
    """Synthetic Blender-like `armature.data.bones` supporting iteration and `.get()`."""

    def __init__(self, bones: list[_FakeBone]) -> None:
        self._bones = list(bones)
        self._by_name = {bone.name: bone for bone in self._bones}

    def get(self, name: str) -> _FakeBone | None:
        return self._by_name.get(name)

    def __iter__(self):
        return iter(self._bones)


class _FakeArmatureData:
    """Synthetic Blender-like `armature.data`."""

    def __init__(self, bones: list[_FakeBone]) -> None:
        self.bones = _FakeBoneCollection(bones)


class _FakeBlenderObject:
    """Synthetic Blender-like object with parent hierarchy and `evaluated_get`."""

    def __init__(
        self,
        name: str,
        obj_type: str,
        matrix_world: np.ndarray,
        parent: _FakeBlenderObject | None = None,
        parent_type: str = "OBJECT",
        parent_bone: str = "",
        data: object | None = None,
        eval_matrix_world: np.ndarray | None = None,
    ) -> None:
        self.name = name
        self.type = obj_type
        self.matrix_world = np.asarray(matrix_world, dtype=np.float64)
        self.parent = parent
        self.parent_type = parent_type
        self.parent_bone = parent_bone
        self.data = data
        self._eval_matrix_world = (
            self.matrix_world
            if eval_matrix_world is None
            else np.asarray(eval_matrix_world, dtype=np.float64)
        )

    def evaluated_get(self, depsgraph: object) -> _FakeBlenderObject:
        if depsgraph is None:
            raise AssertionError("Expected non-None depsgraph when evaluated_get is called")
        return _FakeBlenderObject(
            name=self.name,
            obj_type=self.type,
            matrix_world=self._eval_matrix_world,
            parent=self.parent,
            parent_type=self.parent_type,
            parent_bone=self.parent_bone,
            data=self.data,
        )


def _translation_matrix(tx: float, ty: float, tz: float) -> np.ndarray:
    """Return a 4x4 homogeneous translation matrix."""
    matrix = np.eye(4, dtype=np.float64)
    matrix[0:3, 3] = [tx, ty, tz]
    return matrix


def _rotation_z_translation_matrix(angle_rad: float, tx: float, ty: float, tz: float) -> np.ndarray:
    """Return a 4x4 rigid transform with Z rotation and translation."""
    cos_a = np.cos(angle_rad)
    sin_a = np.sin(angle_rad)
    matrix = np.eye(4, dtype=np.float64)
    matrix[0, 0] = cos_a
    matrix[0, 1] = -sin_a
    matrix[1, 0] = sin_a
    matrix[1, 1] = cos_a
    matrix[0:3, 3] = [tx, ty, tz]
    return matrix


def _make_synthetic_thor_lod_bwmesh2(
    total_batches: int,
    larm_index: int,
    larm_xyz: np.ndarray,
    larm_normals: np.ndarray,
    lhand_specs: dict[int, tuple[str, int]],
) -> bytes:
    """Build a synthetic BWMESH2 payload with caller-specified `lhand` batch indices/counts."""
    batches: list[tuple[bytes, bytes, int, int, bytes]] = []
    for index in range(total_batches):
        if index == larm_index:
            vertex_count = larm_xyz.shape[0]
            batches.append(
                (
                    _pad32("larm"),
                    _pad32("larm"),
                    vertex_count,
                    0x20000000 + index,
                    _pack_vertex_buffer(larm_xyz, larm_normals),
                )
            )
        elif index in lhand_specs:
            visibility_name, vertex_count = lhand_specs[index]
            batches.append(
                (
                    _pad32("lhand"),
                    _pad32(visibility_name),
                    vertex_count,
                    0x30000000 + index,
                    b"\x00" * (vertex_count * fta.VERTEX_STRIDE_BYTES),
                )
            )
        else:
            batches.append(
                (
                    _pad32("torso"),
                    _pad32("torso"),
                    3,
                    0x10000000 + index,
                    b"\x00" * (3 * fta.VERTEX_STRIDE_BYTES),
                )
            )
    return _pack_bwmesh2(batches)


class TestThorDonorSocket(unittest.TestCase):
    """Tests for `tools/packs/thor_donor_socket.py` without `bpy`."""

    def test_extract_donor_weapon_socket_direct_and_coordinate_conversion(self) -> None:
        # Use non-identity transforms on both rig and weapon armature, plus unrelated weapons.
        rig_eval_world = _rotation_z_translation_matrix(0.5, 1.0, -2.0, 0.75)
        weapon_eval_world = _rotation_z_translation_matrix(-0.35, 0.4, 1.5, 2.2)

        forearm_local = (0.3, -0.4, 1.1)
        fire_local = (0.25, 1.6, -0.15)

        rig = _FakeBlenderObject(
            name="MechRig",
            obj_type="ARMATURE",
            # Unevaluated matrix intentionally differs to verify evaluated_get(depsgraph) is used.
            matrix_world=_translation_matrix(99.0, 99.0, 99.0),
            eval_matrix_world=rig_eval_world,
            data=_FakeArmatureData([_FakeBone("Forearm_Left", forearm_local)]),
        )
        left_weapon = _FakeBlenderObject(
            name="LeftWeaponRig",
            obj_type="ARMATURE",
            matrix_world=_translation_matrix(-50.0, -50.0, -50.0),
            eval_matrix_world=weapon_eval_world,
            parent=rig,
            parent_type="BONE",
            parent_bone="Forearm_Left",
            data=_FakeArmatureData(
                [_FakeBone("Root", (0.0, 0.0, 0.0)), _FakeBone("Fire00", fire_local)]
            ),
        )
        # Unrelated weapons on other bones (including multiple Fire* on torso) must be ignored.
        right_weapon = self._make_weapon_armature(
            "RightWeaponRig",
            rig,
            [_FakeBone("Fire00", (1.0, 0.0, 0.0))],
            ty=0.0,
            parent_bone="Forearm_Right",
        )
        torso_weapon = self._make_weapon_armature(
            "TorsoLauncherRig",
            rig,
            [_FakeBone("Fire00", (0.0, 1.0, 0.0)), _FakeBone("Fire01", (0.0, 2.0, 0.0))],
            ty=0.0,
            parent_bone="Torso_Twist",
        )

        extraction = tds.extract_donor_weapon_socket(
            objects=[rig, right_weapon, torso_weapon, left_weapon],
            rig=rig,
            depsgraph=object(),
            donor_to_native_fn=fta.donor_to_native,
        )

        forearm_world = (rig_eval_world @ np.array([*forearm_local, 1.0]))[:3]
        fire_world = (weapon_eval_world @ np.array([*fire_local, 1.0]))[:3]
        expected_native = fta.donor_to_native(fire_world - forearm_world)
        expected_norm = float(np.linalg.norm(expected_native))

        self.assertEqual(extraction.weapon_armature_name, "LeftWeaponRig")
        self.assertEqual(extraction.fire_bone_name, "Fire00")
        np.testing.assert_allclose(extraction.offset_native, expected_native, atol=1e-12)
        self.assertAlmostEqual(extraction.offset_norm, expected_norm, places=12)
        # Confirm vector is NOT normalized to unit length.
        self.assertGreater(abs(extraction.offset_norm - 1.0), 0.1)

    def test_extract_donor_weapon_socket_indirect_descendant(self) -> None:
        rig = _FakeBlenderObject(
            name="MechRig",
            obj_type="ARMATURE",
            matrix_world=_translation_matrix(0.5, 0.25, 1.0),
            data=_FakeArmatureData([_FakeBone("Forearm_Left", (0.0, 0.0, 0.0))]),
        )
        mount_empty = _FakeBlenderObject(
            name="LeftArmMount",
            obj_type="EMPTY",
            matrix_world=_translation_matrix(0.5, 0.25, 1.0),
            parent=rig,
            parent_type="BONE",
            parent_bone="Forearm_Left",
        )
        weapon = _FakeBlenderObject(
            name="MountedWeapon",
            obj_type="ARMATURE",
            matrix_world=_translation_matrix(1.25, -1.75, 1.5),
            parent=mount_empty,
            parent_type="OBJECT",
            parent_bone="",
            data=_FakeArmatureData([_FakeBone("Fire00", (0.0, 0.5, 0.25))]),
        )

        extraction = tds.extract_donor_weapon_socket(
            objects=[rig, mount_empty, weapon],
            rig=rig,
            depsgraph=object(),
            donor_to_native_fn=fta.donor_to_native,
        )
        # Delta donor = (1.25, -1.25, 1.75) - (0.5, 0.25, 1.0) = (0.75, -1.5, 0.75)
        # donor_to_native((0.75, -1.5, 0.75)) = (1.5, 0.75, -0.75)
        np.testing.assert_allclose(extraction.offset_native, (1.5, 0.75, -0.75), atol=1e-12)

    def _make_rig(
        self,
        name: str = "MechRig",
        bone_name: str = "Forearm_Left",
    ) -> _FakeBlenderObject:
        return _FakeBlenderObject(
            name=name,
            obj_type="ARMATURE",
            matrix_world=np.eye(4),
            data=_FakeArmatureData([_FakeBone(bone_name, (0.0, 0.0, 0.0))]),
        )

    def _make_weapon_armature(
        self,
        name: str,
        parent: _FakeBlenderObject,
        bones: list[_FakeBone],
        *,
        ty: float = 1.0,
        parent_type: str = "BONE",
        parent_bone: str = "Forearm_Left",
    ) -> _FakeBlenderObject:
        return _FakeBlenderObject(
            name=name,
            obj_type="ARMATURE",
            matrix_world=_translation_matrix(0.0, ty, 0.0),
            parent=parent,
            parent_type=parent_type,
            parent_bone=parent_bone,
            data=_FakeArmatureData(bones),
        )

    def _build_fitted_thor_lods(self) -> dict[str, object]:
        linear_map_true = np.array(
            [
                [1.1, 0.15, -0.1],
                [-0.08, 0.92, 0.2],
                [0.12, -0.14, 1.05],
            ],
            dtype=np.float64,
        )
        joints = fta.DonorJoints(
            shoulder=np.array([-1.2, 3.0, 0.3], dtype=np.float64),
            elbow=np.array([-1.4, 2.2, 0.7], dtype=np.float64),
            forearm=np.array([-1.5, 1.8, 1.4], dtype=np.float64),
            torso=np.array([0.0, 2.6, -0.1], dtype=np.float64),
        )
        native_larm_rel_torso = np.array([-1.1, 0.3, 0.2], dtype=np.float64)

        lod0_rigid_rel_s, lod0_rigid_normals = _make_tetrahedron_triangles()
        forward_normal_matrix = np.linalg.inv(linear_map_true).T

        lod0_installed_xyz = lod0_rigid_rel_s @ linear_map_true
        lod0_installed_normals = lod0_rigid_normals @ forward_normal_matrix
        lod0_installed_normals /= np.linalg.norm(lod0_installed_normals, axis=1, keepdims=True)

        lod1_installed_xyz = (lod0_rigid_rel_s[:6] * 0.9) @ linear_map_true
        lod1_installed_normals = lod0_rigid_normals[:6] @ forward_normal_matrix
        lod1_installed_normals /= np.linalg.norm(lod1_installed_normals, axis=1, keepdims=True)

        lod0_bwmesh2 = _make_synthetic_thor_lod_bwmesh2(
            total_batches=17,
            larm_index=1,
            larm_xyz=lod0_installed_xyz,
            larm_normals=lod0_installed_normals,
            lhand_specs={4: ("lhand", 120), 15: ("lhand", 234), 16: ("lhand", 2817)},
        )
        lod1_bwmesh2 = _make_synthetic_thor_lod_bwmesh2(
            total_batches=7,
            larm_index=1,
            larm_xyz=lod1_installed_xyz,
            larm_normals=lod1_installed_normals,
            lhand_specs={
                4: ("lhand", 48),
                5: ("lhand", 234),
                6: ("lhand", 2817),
            },
        )
        lod0_bwmesh6, lod1_bwmesh6, fit, _c0, _c1 = fta.fit_and_convert_lods(
            lod0_bwmesh2=lod0_bwmesh2,
            lod1_bwmesh2=lod1_bwmesh2,
            donor_larm_corners_native=lod0_rigid_rel_s + joints.shoulder,
            donor_joints_native=joints,
            native_larm_rel_torso=native_larm_rel_torso,
        )
        return {
            "lod0_xyz": lod0_installed_xyz,
            "lod0_normals": lod0_installed_normals,
            "lod1_xyz": lod1_installed_xyz,
            "lod1_normals": lod1_installed_normals,
            "lod0_bwmesh2": lod0_bwmesh2,
            "lod1_bwmesh2": lod1_bwmesh2,
            "lod0_bwmesh6": lod0_bwmesh6,
            "lod1_bwmesh6": lod1_bwmesh6,
            "fit": fit,
            "larm_rec": fta.build_larm_placement_records(joints),
            "lhand_rec": fta.build_lhand_placement_records(joints, native_larm_rel_torso),
        }

    def test_reject_missing_and_ambiguous_bones(self) -> None:
        rig_no_forearm = self._make_rig(bone_name="Upperarm_Left")
        with self.assertRaisesRegex(ValueError, "Forearm_Left"):
            tds.extract_donor_weapon_socket(
                [rig_no_forearm], rig=rig_no_forearm, donor_to_native_fn=fta.donor_to_native
            )

        rig = self._make_rig()
        bone_cases = [
            ([_FakeBone("Root", (0.0, 0.0, 0.0))], "missing required 'Fire00'"),
            (
                [_FakeBone("Fire00", (0.0, 0.5, 0.0)), _FakeBone("Fire01", (0.0, 1.0, 0.0))],
                "Ambiguous Fire\\*",
            ),
            (
                [_FakeBone("Fire00", (0.0, 0.5, 0.0)), _FakeBone("fire_aux", (0.0, 1.0, 0.0))],
                "Ambiguous Fire\\*",
            ),
            ([_FakeBone("Fire01", (0.0, 0.5, 0.0))], "expected exact 'Fire00'"),
            ([_FakeBone("fire00", (0.0, 0.5, 0.0))], "expected exact 'Fire00'"),
        ]
        for bones, pattern in bone_cases:
            weapon = self._make_weapon_armature("WeaponRig", rig, bones)
            with self.assertRaisesRegex(ValueError, pattern):
                tds.extract_donor_weapon_socket([rig, weapon], rig, fta.donor_to_native)

    def test_reject_missing_ambiguous_and_misparented_mount(self) -> None:
        rig = self._make_rig()
        fire_bones = [_FakeBone("Fire00", (0.0, 0.5, 0.0))]

        # Missing mount.
        with self.assertRaisesRegex(ValueError, "No descendant weapon ARMATURE"):
            tds.extract_donor_weapon_socket([rig], rig, fta.donor_to_native)

        # Ambiguous: two weapon armatures on Forearm_Left.
        weapon_a = self._make_weapon_armature("WeaponA", rig, fire_bones, ty=1.0)
        weapon_b = self._make_weapon_armature("WeaponB", rig, fire_bones, ty=1.2)
        with self.assertRaisesRegex(ValueError, "Ambiguous descendant weapon ARMATURE"):
            tds.extract_donor_weapon_socket([rig, weapon_a, weapon_b], rig, fta.donor_to_native)

        # Misparented: parent_bone set to Forearm_Left but parent_type is OBJECT, not BONE.
        weapon_bad_type = self._make_weapon_armature(
            "WrongParentType", rig, fire_bones, parent_type="OBJECT"
        )
        with self.assertRaisesRegex(ValueError, "Invalid/misparented"):
            tds.extract_donor_weapon_socket([rig, weapon_bad_type], rig, fta.donor_to_native)

        # Misparented: parent_bone Forearm_Left on an armature not descending from rig.
        other_rig = self._make_rig(name="OtherRig")
        weapon_other = self._make_weapon_armature("DetachedWeapon", other_rig, fire_bones)
        with self.assertRaisesRegex(ValueError, "Invalid/misparented"):
            tds.extract_donor_weapon_socket(
                [rig, other_rig, weapon_other], rig, fta.donor_to_native
            )

    def test_offset_bounds_and_nonfinite_rejection(self) -> None:
        # Exact upper boundary norm == 10.0 is allowed.
        offset_tuple, norm = tds.validate_socket_offset(np.array([6.0, 8.0, 0.0]))
        self.assertEqual(offset_tuple, (6.0, 8.0, 0.0))
        self.assertAlmostEqual(norm, 10.0)

        # Norm == 0.0 is rejected (strictly positive required).
        with self.assertRaisesRegex(ValueError, "outside allowed range"):
            tds.validate_socket_offset(np.array([0.0, 0.0, 0.0]))

        # Norm > 10.0 is rejected.
        with self.assertRaisesRegex(ValueError, "outside allowed range"):
            tds.validate_socket_offset(np.array([10.01, 0.0, 0.0]))

        # Non-finite components are rejected.
        for bad_vec in (
            np.array([float("nan"), 1.0, 0.0]),
            np.array([1.0, float("inf"), 0.0]),
            np.array([1.0, 0.0, float("-inf")]),
        ):
            with self.assertRaisesRegex(ValueError, "non-finite"):
                tds.validate_socket_offset(bad_vec)

    def test_bind_both_lods_socket_json_strict_keys_and_digests(self) -> None:
        fixture = self._build_fitted_thor_lods()
        lod0_bwmesh2 = fixture["lod0_bwmesh2"]
        lod1_bwmesh2 = fixture["lod1_bwmesh2"]
        lod0_bwmesh6 = fixture["lod0_bwmesh6"]
        lod1_bwmesh6 = fixture["lod1_bwmesh6"]

        socket_offset = np.array([0.35, -0.125, 2.45], dtype=np.float64)
        payload = tds.build_thor_socket_payload(socket_offset, lod0_bwmesh6, lod1_bwmesh6)
        json_bytes = tds.serialize_thor_socket_json(payload)

        with tempfile.TemporaryDirectory() as tmp_str:
            out_path = Path(tmp_str) / tds.SOCKET_FILENAME
            fta.write_new_file(out_path, json_bytes)
            parsed = json.loads(out_path.read_text(encoding="utf-8"))

        self.assertEqual(
            list(parsed.keys()),
            ["version", "weapon", "firepoint", "owner", "visibility", "offset", "lods"],
        )
        self.assertEqual(parsed["version"], 1)
        self.assertEqual(parsed["weapon"], "LB10XAC")
        self.assertEqual(parsed["firepoint"], "firepoint03")
        self.assertEqual(parsed["owner"], "lhand")
        self.assertEqual(parsed["visibility"], "lhand")
        np.testing.assert_allclose(parsed["offset"], socket_offset, atol=1e-12)

        expected_lod0_sha = hashlib.sha256(lod0_bwmesh6).hexdigest()
        expected_lod1_sha = hashlib.sha256(lod1_bwmesh6).hexdigest()
        self.assertNotEqual(expected_lod0_sha, hashlib.sha256(lod0_bwmesh2).hexdigest())
        self.assertNotEqual(expected_lod1_sha, hashlib.sha256(lod1_bwmesh2).hexdigest())

        self.assertEqual(len(parsed["lods"]), 2)
        self.assertEqual(list(parsed["lods"][0].keys()), ["sha256", "batches"])
        self.assertEqual(list(parsed["lods"][1].keys()), ["sha256", "batches"])
        self.assertEqual(parsed["lods"][0], {"sha256": expected_lod0_sha, "batches": [15, 16]})
        self.assertEqual(parsed["lods"][1], {"sha256": expected_lod1_sha, "batches": [5, 6]})

    def test_reject_invalid_bwmesh6_batch_layouts(self) -> None:
        fixture = self._build_fitted_thor_lods()
        valid_lod0_bwmesh2 = fixture["lod0_bwmesh2"]
        valid_lod0_bwmesh6 = fixture["lod0_bwmesh6"]
        valid_lod1_bwmesh6 = fixture["lod1_bwmesh6"]
        fit = fixture["fit"]
        larm_rec = fixture["larm_rec"]
        lhand_rec = fixture["lhand_rec"]
        offset = np.array([0.2, 0.1, 1.8], dtype=np.float64)

        # Reject BWMESH2 bytes passed where BWMESH6 is required.
        with self.assertRaisesRegex(ValueError, "Invalid BWMESH6 magic"):
            tds.build_thor_socket_payload(offset, valid_lod0_bwmesh2, valid_lod1_bwmesh6)

        # Reject trailing byte on BWMESH6.
        with self.assertRaisesRegex(ValueError, "trailing byte"):
            tds.build_thor_socket_payload(offset, valid_lod0_bwmesh6 + b"\x00", valid_lod1_bwmesh6)

        bad_layout_cases = [
            (
                "LOD0",
                {4: ("lhand", 120), 14: ("lhand", 234), 16: ("lhand", 2817)},
                "expected 'lhand' owner on batch indices",
            ),
            (
                "LOD0",
                {4: ("lhand", 120), 15: ("larm", 234), 16: ("lhand", 2817)},
                "expected 'lhand' visibility on batch indices",
            ),
            (
                "LOD0",
                {4: ("lhand", 120), 15: ("lhand", 2817), 16: ("lhand", 234)},
                "ordered vertex counts",
            ),
            (
                "LOD1",
                {4: ("lhand", 48), 5: ("lhand", 2817), 6: ("lhand", 234)},
                "ordered vertex counts",
            ),
            (
                "LOD1",
                {4: ("lhand", 48), 5: ("lhand", 234), 6: ("lhand", 2816)},
                "vertex counts",
            ),
            (
                "LOD1",
                {4: ("lhand", 0), 5: ("lhand", 234), 6: ("lhand", 2817)},
                "forearm batch 4 has zero vertices",
            ),
        ]
        for lod_label, lhand_specs, pattern in bad_layout_cases:
            is_lod0 = lod_label == "LOD0"
            bad_bwmesh2 = _make_synthetic_thor_lod_bwmesh2(
                total_batches=17 if is_lod0 else 7,
                larm_index=1,
                larm_xyz=fixture["lod0_xyz"] if is_lod0 else fixture["lod1_xyz"],
                larm_normals=fixture["lod0_normals"] if is_lod0 else fixture["lod1_normals"],
                lhand_specs=lhand_specs,
            )
            bad_bwmesh6, _ = fta.convert_lod_bwmesh2_to_bwmesh6(
                bad_bwmesh2, fit, larm_rec, lhand_rec, lod_label=lod_label
            )
            lod0_arg = bad_bwmesh6 if is_lod0 else valid_lod0_bwmesh6
            lod1_arg = valid_lod1_bwmesh6 if is_lod0 else bad_bwmesh6
            with self.assertRaisesRegex(ValueError, pattern):
                tds.build_thor_socket_payload(offset, lod0_arg, lod1_arg)


if __name__ == "__main__":
    unittest.main()
