"""Unit tests for the pure-NumPy core of `tools/packs/fit_thor_arm.py`."""

from __future__ import annotations

import hashlib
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


if __name__ == "__main__":
    unittest.main()
