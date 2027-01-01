"""Unit tests for `tools/packs/update_thor_pack.py` using synthetic temp packs."""

from __future__ import annotations

from collections import namedtuple
from contextlib import ExitStack
import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

SCRIPT_DIR = Path(__file__).resolve().parent
LAUNCHER_DIR = SCRIPT_DIR.parents[0] / "remaster-launcher"
for _dir in (str(SCRIPT_DIR), str(LAUNCHER_DIR)):
    if _dir not in sys.path:
        sys.path.insert(0, _dir)

import prepared_mech_packs as pmp  # noqa: E402
import surface_materials as sm  # noqa: E402
import thor_pack_files as tpf  # noqa: E402
import update_thor_pack as utp  # noqa: E402

_DiskUsage = namedtuple("DiskUsage", ["total", "used", "free"])


def _pad32(name: str) -> bytes:
    """Encode an ASCII name into a 32-byte NUL-padded field."""
    return name.encode("ascii").ljust(32, b"\x00")


def _vertex_bytes(vertex_count: int, seed: float) -> bytes:
    """Build deterministic valid vertex bytes (8 float32 values per vertex)."""
    rows: list[bytes] = []
    for index in range(vertex_count):
        base = seed + float(index) * 0.01
        rows.append(struct.pack("<8f", base, base + 1.0, base + 2.0, 0.0, 1.0, 0.0, 0.25, 0.75))
    return b"".join(rows)


def _build_bwmesh2(batch_specs: list[tuple[str, str, int]], seed: float = 0.0) -> bytes:
    """Build a valid little-endian BWMESH2 payload."""
    chunks = [struct.pack("<8sI", b"BWMESH2\x00", len(batch_specs))]
    for batch_index, (owner, visibility, vertex_count) in enumerate(batch_specs):
        chunks.append(_pad32(owner))
        chunks.append(_pad32(visibility))
        chunks.append(struct.pack("<II", vertex_count, 0xFFFFFFFF))
        chunks.append(_vertex_bytes(vertex_count, seed + float(batch_index)))
    return b"".join(chunks)


def _build_bwmesh6(batch_specs: list[tuple[str, str, int]], seed: float = 0.0) -> bytes:
    """Build a valid little-endian BWMESH6 payload with finite frame records."""
    chunks = [struct.pack("<8sI", b"BWMESH6\x00", len(batch_specs))]
    empty_frame_block = b"\x00" * (3 * 44)
    for batch_index, (owner, visibility, vertex_count) in enumerate(batch_specs):
        chunks.append(_pad32(owner))
        chunks.append(_pad32(visibility))
        chunks.append(empty_frame_block)
        chunks.append(struct.pack("<II", vertex_count, 0xFFFFFFFF))
        chunks.append(_vertex_bytes(vertex_count, seed + float(batch_index)))
    return b"".join(chunks)


def _build_bwtex1(batch_count: int, material_name: str = "thor_armor", pixel_tag: int = 1) -> bytes:
    """Build a valid minimal BWTEX1 texture payload for `batch_count` batches."""
    chunks = [
        struct.pack("<8sII", b"BWTEX1\x00\x00", batch_count, 1),
        struct.pack("<" + "I" * batch_count, *([0] * batch_count)),
        _pad32(material_name),
        struct.pack("<IIQ", 1, 1, pixel_tag),
        struct.pack("<H", pixel_tag & 0xFFFF),
    ]
    return b"".join(chunks)


def _build_bwnrm2(tag: bytes) -> bytes:
    """Build a minimal BWNRM2-headed payload for synthetic pack tests."""
    return b"BWNRM2\x00\x00" + tag


def _thor_lod0_specs() -> list[tuple[str, str, int]]:
    """Return 17 batch specs matching Thor LOD0 lhand indices (4, 15, 16) and weapon counts."""
    specs: list[tuple[str, str, int]] = []
    for index in range(17):
        if index == 1:
            specs.append(("larm", "larm", 3))
        elif index == 4:
            specs.append(("lhand", "lhand", 3))
        elif index == 15:
            specs.append(("lhand", "lhand", 234))
        elif index == 16:
            specs.append(("lhand", "lhand", 2817))
        else:
            specs.append(("torso", "torso", 3))
    return specs


def _thor_lod1_specs() -> list[tuple[str, str, int]]:
    """Return 7 batch specs matching Thor LOD1 lhand indices (4, 5, 6) and weapon counts."""
    specs: list[tuple[str, str, int]] = []
    for index in range(7):
        if index == 1:
            specs.append(("larm", "larm", 3))
        elif index == 4:
            specs.append(("lhand", "lhand", 3))
        elif index == 5:
            specs.append(("lhand", "lhand", 234))
        elif index == 6:
            specs.append(("lhand", "lhand", 2817))
        else:
            specs.append(("torso", "torso", 3))
    return specs


def _snapshot_tree_hashes(root: Path) -> dict[str, str]:
    """Return `{rel_posix: sha256}` for every file under `root`."""
    snapshot: dict[str, str] = {}
    for path in sorted(root.rglob("*")):
        if path.is_file():
            rel = path.relative_to(root).as_posix()
            snapshot[rel] = hashlib.sha256(path.read_bytes()).hexdigest()
    return snapshot


class _SyntheticFixture:
    """Synthetic 1.5.6 source pack and FIT directory inside a temporary folder."""

    def __init__(self, temp_root: Path, *, share_thor_old_lod1: bool = False) -> None:
        self.temp_root = temp_root
        self.source_dir = temp_root / "source_pack"
        self.fit_dir = temp_root / "fit_out"
        self.output_dir = temp_root / "output_pack"
        self.source_dir.mkdir()
        self.fit_dir.mkdir()

        files_meta: dict[str, dict[str, object]] = {}

        def add_payload(data: bytes, fmt: str) -> tuple[str, str]:
            digest = hashlib.sha256(data).hexdigest()
            rel_path = f"payload/{digest}.bin"
            target = self.source_dir.joinpath(*rel_path.split("/"))
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            files_meta[rel_path] = {
                "bytes": len(data),
                "sha256": digest,
                "format": fmt,
            }
            return rel_path, digest

        # Thor original 1.5.6 payloads.
        thor_old_lod0_bytes = _build_bwmesh2(_thor_lod0_specs(), seed=1.0)
        thor_old_lod1_bytes = _build_bwmesh2(_thor_lod1_specs(), seed=2.0)
        thor_tex_bytes = _build_bwtex1(17, "thor_armor", pixel_tag=10)
        thor_lod1_tex_bytes = _build_bwtex1(7, "thor_armor", pixel_tag=11)
        thor_skin_b_bytes = _build_bwtex1(17, "thor_armor", pixel_tag=12)
        thor_lod1_skin_b_bytes = _build_bwtex1(7, "thor_armor", pixel_tag=13)
        thor_nrm_bytes = _build_bwnrm2(b"thor-lod0-nrm")
        thor_lod1_nrm_bytes = _build_bwnrm2(b"thor-lod1-nrm")
        thor_old_mat_bytes = sm.pack_surface_materials(
            asset_id="thor:close",
            mesh_uv_hash=sm.mesh_uv_identity(thor_old_lod0_bytes),
            batch_materials=["thor_armor"] * 17,
            records=[{"asset_id": "thor:close", "material_name": "thor_armor"}],
        )

        self.old_lod0_path, self.old_lod0_sha = add_payload(thor_old_lod0_bytes, "BWMESH2")
        self.old_lod1_path, self.old_lod1_sha = add_payload(thor_old_lod1_bytes, "BWMESH2")
        self.thor_tex_path, _ = add_payload(thor_tex_bytes, "BWTEX1")
        self.thor_lod1_tex_path, _ = add_payload(thor_lod1_tex_bytes, "BWTEX1")
        self.thor_skin_b_path, _ = add_payload(thor_skin_b_bytes, "BWTEX1")
        self.thor_lod1_skin_b_path, _ = add_payload(thor_lod1_skin_b_bytes, "BWTEX1")
        self.thor_nrm_path, _ = add_payload(thor_nrm_bytes, "BWNRM2")
        self.thor_lod1_nrm_path, _ = add_payload(thor_lod1_nrm_bytes, "BWNRM2")
        self.old_mat_path, self.old_mat_sha = add_payload(thor_old_mat_bytes, "BWSFM1")

        # MadCat original payloads (optionally sharing Thor's old LOD1 payload).
        madcat_lod0_path, madcat_lod0_sha = add_payload(
            _build_bwmesh2([("torso", "torso", 3)], seed=50.0), "BWMESH2"
        )
        if share_thor_old_lod1:
            madcat_lod1_path = self.old_lod1_path
        else:
            madcat_lod1_path, _ = add_payload(
                _build_bwmesh2([("torso", "torso", 3)], seed=60.0), "BWMESH2"
            )
        madcat_tex_path, _ = add_payload(_build_bwtex1(1, "madcat_armor", pixel_tag=20), "BWTEX1")
        madcat_lod1_tex_path, _ = add_payload(
            _build_bwtex1(1, "madcat_armor", pixel_tag=21), "BWTEX1"
        )
        madcat_nrm_path, _ = add_payload(_build_bwnrm2(b"madcat-lod0-nrm"), "BWNRM2")
        madcat_lod1_nrm_path, _ = add_payload(_build_bwnrm2(b"madcat-lod1-nrm"), "BWNRM2")

        self.thor_lamps = [{"id": "lamp0", "position": [0.5, 1.25, -0.25]}]
        self.reference_host_sha256 = "f" * 64

        self.registry = {
            "schema_version": 2,
            "payload_profile": "prepared-native-v1",
            "models": [
                {
                    "id": "madcat",
                    "name": "Mad Cat",
                    "backend": "native",
                    "status": "runtime-ready",
                    "skin_ids": [],
                    "required_formats": ["BWMESH2", "BWTEX1", "BWNRM2"],
                    "replacement_headlights": {
                        "mesh_sha256": madcat_lod0_sha,
                        "lamps": [{"id": "mc0", "position": [0.1, 0.2, 0.3]}],
                    },
                    "environment": {
                        "MW34_MADCAT_MESH": madcat_lod0_path,
                        "MW34_MADCAT_LOD1_MESH": madcat_lod1_path,
                        "MW34_MADCAT_TEXTURES": madcat_tex_path,
                        "MW34_MADCAT_LOD1_TEXTURES": madcat_lod1_tex_path,
                        "MW34_MADCAT_NORMALS": madcat_nrm_path,
                        "MW34_MADCAT_LOD1_NORMALS": madcat_lod1_nrm_path,
                    },
                },
                {
                    "id": "thor",
                    "name": "Thor",
                    "backend": "native",
                    "status": "runtime-ready",
                    "skin_ids": ["b"],
                    "required_formats": ["BWMESH2", "BWTEX1", "BWNRM2", "BWSFM1"],
                    "replacement_headlights": {
                        "mesh_sha256": self.old_lod0_sha,
                        "lamps": self.thor_lamps,
                    },
                    "environment": {
                        "MW34_THOR_MESH": self.old_lod0_path,
                        "MW34_THOR_LOD1_MESH": self.old_lod1_path,
                        "MW34_THOR_TEXTURES": self.thor_tex_path,
                        "MW34_THOR_LOD1_TEXTURES": self.thor_lod1_tex_path,
                        "MW34_THOR_SKIN_B_TEXTURES": self.thor_skin_b_path,
                        "MW34_THOR_LOD1_SKIN_B_TEXTURES": self.thor_lod1_skin_b_path,
                        "MW34_THOR_NORMALS": self.thor_nrm_path,
                        "MW34_THOR_LOD1_NORMALS": self.thor_lod1_nrm_path,
                        "MW34_THOR_SURFACE_MATERIALS": self.old_mat_path,
                    },
                },
            ],
        }

        registry_bytes = utp._serialize_canonical_json(self.registry)
        registry_file = self.source_dir / "models" / "models.json"
        registry_file.parent.mkdir(parents=True, exist_ok=True)
        registry_file.write_bytes(registry_bytes)
        files_meta["models/models.json"] = {
            "bytes": len(registry_bytes),
            "sha256": hashlib.sha256(registry_bytes).hexdigest(),
        }

        self.manifest = {
            "schema_version": 2,
            "id": "com.mw3remaster.mw5-mechs",
            "name": "MW5 Mechs",
            "version": "1.5.6",
            "description": "Synthetic source pack for unit tests",
            "provides": {"mechs": ["madcat", "thor"]},
            "native_payload": {
                "profile": "prepared-native-v1",
                "registry": "models/models.json",
                "path_base": "pack-root",
                "reference_host_sha256": self.reference_host_sha256,
                "required_formats": ["BWMESH2", "BWMESH6", "BWTEX1", "BWNRM2", "BWSFM1"],
                "required_capabilities": {
                    "mech-headlights": 1,
                    "surface-materials": 1,
                },
            },
            "files": files_meta,
        }
        self._write_manifest()

        # Fitted Thor BWMESH6 + BWSFM1 + thor-socket.json artifacts.
        self.new_lod0_bytes = _build_bwmesh6(_thor_lod0_specs(), seed=101.0)
        self.new_lod1_bytes = _build_bwmesh6(_thor_lod1_specs(), seed=202.0)
        self.new_lod0_sha = hashlib.sha256(self.new_lod0_bytes).hexdigest()
        self.new_lod1_sha = hashlib.sha256(self.new_lod1_bytes).hexdigest()
        self.new_mat_bytes = sm.pack_surface_materials(
            asset_id="thor:close",
            mesh_uv_hash=sm.mesh_uv_identity(self.new_lod0_bytes),
            batch_materials=["thor_armor"] * 17,
            records=[{"asset_id": "thor:close", "material_name": "thor_armor"}],
        )
        self.new_mat_sha = hashlib.sha256(self.new_mat_bytes).hexdigest()
        self.socket_data = {
            "version": 1,
            "weapon": "LB10XAC",
            "firepoint": "firepoint03",
            "owner": "lhand",
            "visibility": "lhand",
            "offset": [0.125, -0.5, 2.25],
            "lods": [
                {"sha256": self.new_lod0_sha, "batches": [15, 16]},
                {"sha256": self.new_lod1_sha, "batches": [5, 6]},
            ],
        }
        (self.fit_dir / utp.FIT_LOD0_FILENAME).write_bytes(self.new_lod0_bytes)
        (self.fit_dir / utp.FIT_LOD1_FILENAME).write_bytes(self.new_lod1_bytes)
        (self.fit_dir / utp.FIT_MATERIALS_FILENAME).write_bytes(self.new_mat_bytes)
        (self.fit_dir / utp.FIT_SOCKET_FILENAME).write_text(
            json.dumps(self.socket_data, indent=2) + "\n", encoding="utf-8"
        )

    def _write_manifest(self) -> None:
        manifest_bytes = utp._serialize_canonical_json(self.manifest)
        (self.source_dir / "pack.json").write_bytes(manifest_bytes)

    def rewrite_registry_and_manifest(self) -> None:
        """Persist in-memory `self.registry` and `self.manifest` consistently."""
        registry_bytes = utp._serialize_canonical_json(self.registry)
        (self.source_dir / "models" / "models.json").write_bytes(registry_bytes)
        self.manifest["files"]["models/models.json"] = {
            "bytes": len(registry_bytes),
            "sha256": hashlib.sha256(registry_bytes).hexdigest(),
        }
        self._write_manifest()

    def baseline_patches(self) -> ExitStack:
        """Patch module baseline constants to match this synthetic pack."""
        stack = ExitStack()
        total_bytes = sum(entry["bytes"] for entry in self.manifest["files"].values())
        stack.enter_context(
            mock.patch.object(
                utp,
                "EXPECTED_SOURCE_CANONICAL_SHA256",
                utp.canonical_manifest_sha256(self.manifest),
            )
        )
        stack.enter_context(
            mock.patch.object(utp, "EXPECTED_SOURCE_FILE_COUNT", len(self.manifest["files"]))
        )
        stack.enter_context(mock.patch.object(utp, "EXPECTED_SOURCE_TOTAL_BYTES", total_bytes))
        stack.enter_context(
            mock.patch.object(utp, "EXPECTED_MODEL_COUNT", len(self.registry["models"]))
        )
        return stack


class UpdateThorPackTests(unittest.TestCase):
    """Tests for update_thor_pack.py success paths and fail-closed rejections."""

    def test_production_baseline_constants_pinned(self) -> None:
        self.assertEqual(utp.EXPECTED_PACK_ID, "com.mw3remaster.mw5-mechs")
        self.assertEqual(utp.EXPECTED_SOURCE_VERSION, "1.5.6")
        self.assertEqual(utp.TARGET_OUTPUT_VERSION, "1.5.7")
        self.assertEqual(
            utp.EXPECTED_SOURCE_CANONICAL_SHA256,
            "8c368f74077b292a81888ef24c5b7e567fd8189f99e019e99a49de78acb996aa",
        )
        self.assertEqual(utp.EXPECTED_SOURCE_FILE_COUNT, 270)
        self.assertEqual(utp.EXPECTED_SOURCE_TOTAL_BYTES, 6702952257)
        self.assertEqual(utp.EXPECTED_MODEL_COUNT, 18)

    def test_success_synthetic_pack_and_determinism(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            source_before = _snapshot_tree_hashes(fixture.source_dir)
            fit_before = _snapshot_tree_hashes(fixture.fit_dir)

            with fixture.baseline_patches():
                summary = utp.update_thor_pack(
                    fixture.source_dir, fixture.fit_dir, fixture.output_dir
                )
                second_output = Path(tmp) / "output_pack_cli"
                exit_code = utp.main(
                    [str(fixture.source_dir), str(fixture.fit_dir), str(second_output)]
                )

            self.assertEqual(exit_code, 0)
            self.assertEqual(summary["version"], "1.5.7")
            self.assertEqual(summary["thor_lod0_sha256"], fixture.new_lod0_sha)
            self.assertEqual(summary["thor_lod1_sha256"], fixture.new_lod1_sha)
            self.assertEqual(summary["thor_materials_sha256"], fixture.new_mat_sha)

            # Originals must remain completely untouched.
            self.assertEqual(_snapshot_tree_hashes(fixture.source_dir), source_before)
            self.assertEqual(_snapshot_tree_hashes(fixture.fit_dir), fit_before)

            # Deterministic output between API and CLI invocations.
            self.assertEqual(
                (fixture.output_dir / "pack.json").read_bytes(),
                (second_output / "pack.json").read_bytes(),
            )
            self.assertEqual(
                (fixture.output_dir / "models" / "models.json").read_bytes(),
                (second_output / "models" / "models.json").read_bytes(),
            )

            # No archive file written anywhere.
            self.assertEqual(list(Path(tmp).rglob("*.mw3pack")), [])

            out_manifest = json.loads((fixture.output_dir / "pack.json").read_text("utf-8"))
            out_registry = json.loads(
                (fixture.output_dir / "models" / "models.json").read_text("utf-8")
            )

            self.assertEqual(out_manifest["version"], "1.5.7")
            self.assertEqual(
                out_manifest["native_payload"]["reference_host_sha256"],
                fixture.reference_host_sha256,
            )
            self.assertEqual(
                out_manifest["native_payload"]["required_capabilities"],
                {"mech-headlights": 1, "surface-materials": 1, "thor-visual-muzzle": 1},
            )

            # Registry metadata has no 'format'; payload entries have 'format'.
            self.assertEqual(
                set(out_manifest["files"]["models/models.json"].keys()),
                {"bytes", "sha256"},
            )
            for rel_path, entry in out_manifest["files"].items():
                if rel_path != "models/models.json":
                    self.assertEqual(set(entry.keys()), {"bytes", "sha256", "format"})

            # Obsolete unreferenced old Thor payloads are removed from manifest and disk.
            for obsolete in (fixture.old_lod0_path, fixture.old_lod1_path, fixture.old_mat_path):
                self.assertNotIn(obsolete, out_manifest["files"])
                self.assertFalse(fixture.output_dir.joinpath(*obsolete.split("/")).exists())

            # Non-Thor model is unchanged.
            self.assertEqual(out_registry["models"][0], fixture.registry["models"][0])

            # Thor model mutations and preserved fields.
            out_thor = out_registry["models"][1]
            self.assertEqual(
                out_thor["environment"]["MW34_THOR_MESH"],
                f"payload/{fixture.new_lod0_sha}.bin",
            )
            self.assertEqual(
                out_thor["environment"]["MW34_THOR_LOD1_MESH"],
                f"payload/{fixture.new_lod1_sha}.bin",
            )
            self.assertEqual(
                out_thor["environment"]["MW34_THOR_SURFACE_MATERIALS"],
                f"payload/{fixture.new_mat_sha}.bin",
            )
            self.assertEqual(
                out_thor["environment"]["MW34_THOR_SKIN_B_TEXTURES"],
                fixture.thor_skin_b_path,
            )
            self.assertEqual(
                out_thor["environment"]["MW34_THOR_NORMALS"],
                fixture.thor_nrm_path,
            )
            self.assertEqual(
                out_thor["required_formats"],
                ["BWMESH6", "BWTEX1", "BWNRM2", "BWSFM1"],
            )
            self.assertEqual(
                out_thor["replacement_headlights"]["mesh_sha256"],
                fixture.new_lod0_sha,
            )
            self.assertEqual(out_thor["replacement_headlights"]["lamps"], fixture.thor_lamps)
            self.assertEqual(out_thor["thor_socket"], fixture.socket_data)

            # Adjacent launcher validator accepts the written output pack.
            validated = pmp.validate_thor_socket(
                out_manifest,
                out_manifest["native_payload"],
                out_thor,
                (
                    out_thor["environment"]["MW34_THOR_MESH"],
                    out_thor["environment"]["MW34_THOR_LOD1_MESH"],
                ),
                pack_root=fixture.output_dir,
            )
            self.assertEqual(validated["sha256_lod0"], fixture.new_lod0_sha)
            self.assertEqual(validated["sha256_lod1"], fixture.new_lod1_sha)

    def test_retains_shared_payload_when_referenced_by_other_model(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp), share_thor_old_lod1=True)
            with fixture.baseline_patches():
                utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

            out_manifest = json.loads((fixture.output_dir / "pack.json").read_text("utf-8"))
            self.assertIn(fixture.old_lod1_path, out_manifest["files"])
            self.assertTrue(
                fixture.output_dir.joinpath(*fixture.old_lod1_path.split("/")).is_file()
            )
            self.assertNotIn(fixture.old_lod0_path, out_manifest["files"])
            self.assertNotIn(fixture.old_mat_path, out_manifest["files"])

    def test_rejects_unpatched_production_baseline_on_synthetic_pack(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            with self.assertRaisesRegex(ValueError, "file count mismatch|digest mismatch"):
                utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)
            self.assertFalse(fixture.output_dir.exists())

    def test_rejects_wrong_canonical_digest(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            with fixture.baseline_patches():
                with mock.patch.object(utp, "EXPECTED_SOURCE_CANONICAL_SHA256", "0" * 64):
                    with self.assertRaisesRegex(ValueError, "canonical manifest digest mismatch"):
                        utp.update_thor_pack(
                            fixture.source_dir, fixture.fit_dir, fixture.output_dir
                        )

    def test_rejects_wrong_source_version(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            fixture.manifest["version"] = "1.5.5"
            fixture._write_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Expected source version"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_wrong_schema_version(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            fixture.manifest["schema_version"] = True
            fixture._write_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Expected schema_version"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_missing_bwmesh6_in_native_payload_required_formats(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            fixture.manifest["native_payload"]["required_formats"] = [
                "BWMESH2",
                "BWTEX1",
                "BWNRM2",
                "BWSFM1",
            ]
            fixture._write_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "BWMESH6"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_registry_entry_with_format_key(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            fixture.manifest["files"]["models/models.json"]["format"] = "JSON"
            fixture._write_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "keys mismatch"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_preserves_legacy_untyped_non_thor_payload(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            legacy_path = fixture.registry["models"][0]["environment"]["MW34_MADCAT_MESH"]
            del fixture.manifest["files"][legacy_path]["format"]
            fixture._write_manifest()

            with fixture.baseline_patches():
                utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

            out_manifest = json.loads((fixture.output_dir / "pack.json").read_text("utf-8"))
            self.assertEqual(
                out_manifest["files"][legacy_path],
                fixture.manifest["files"][legacy_path],
            )
            self.assertEqual(set(out_manifest["files"][legacy_path].keys()), {"bytes", "sha256"})
            self.assertNotIn("format", out_manifest["files"][legacy_path])
            self.assertTrue(fixture.output_dir.joinpath(*legacy_path.split("/")).is_file())
            self.assertEqual(
                set(out_manifest["files"]["models/models.json"].keys()),
                {"bytes", "sha256"},
            )
            self.assertEqual(
                out_manifest["files"][f"payload/{fixture.new_lod0_sha}.bin"],
                {
                    "bytes": len(fixture.new_lod0_bytes),
                    "sha256": fixture.new_lod0_sha,
                    "format": "BWMESH6",
                },
            )
            self.assertEqual(
                out_manifest["files"][f"payload/{fixture.new_lod1_sha}.bin"],
                {
                    "bytes": len(fixture.new_lod1_bytes),
                    "sha256": fixture.new_lod1_sha,
                    "format": "BWMESH6",
                },
            )
            self.assertEqual(
                out_manifest["files"][f"payload/{fixture.new_mat_sha}.bin"],
                {
                    "bytes": len(fixture.new_mat_bytes),
                    "sha256": fixture.new_mat_sha,
                    "format": "BWSFM1",
                },
            )

    def test_rejects_thor_required_payload_missing_format_key(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            del fixture.manifest["files"][fixture.old_lod0_path]["format"]
            fixture._write_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "format mismatch"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_payload_entry_with_extra_keys(self) -> None:
        for drop_format in (False, True):
            with self.subTest(drop_format=drop_format):
                with tempfile.TemporaryDirectory() as tmp:
                    fixture = _SyntheticFixture(Path(tmp))
                    legacy_path = fixture.registry["models"][0]["environment"]["MW34_MADCAT_MESH"]
                    if drop_format:
                        del fixture.manifest["files"][legacy_path]["format"]
                    fixture.manifest["files"][legacy_path]["extra"] = "unexpected"
                    fixture._write_manifest()
                    with fixture.baseline_patches():
                        with self.assertRaisesRegex(ValueError, "keys mismatch"):
                            utp.update_thor_pack(
                                fixture.source_dir, fixture.fit_dir, fixture.output_dir
                            )

    def test_rejects_payload_entry_with_invalid_format(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            legacy_path = fixture.registry["models"][0]["environment"]["MW34_MADCAT_MESH"]
            fixture.manifest["files"][legacy_path]["format"] = ""
            fixture._write_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Invalid format"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_duplicate_json_keys(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            (fixture.source_dir / "pack.json").write_text(
                '{"schema_version": 2, "schema_version": 2}\n', encoding="utf-8"
            )
            with self.assertRaisesRegex(ValueError, "Duplicate JSON key"):
                utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_unsafe_relative_path_traversal(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            fixture.manifest["files"]["../escape.bin"] = {
                "bytes": 1,
                "sha256": "a" * 64,
                "format": "BWTEX1",
            }
            fixture._write_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Unsafe relative pack path"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_case_collision_in_manifest_files(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            upper_alias = fixture.old_lod0_path.upper()
            fixture.manifest["files"][upper_alias] = dict(
                fixture.manifest["files"][fixture.old_lod0_path]
            )
            fixture._write_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Colliding or reserved pack file path"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_undeclared_extra_file_in_source(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            (fixture.source_dir / "payload" / "extra.bin").write_bytes(b"extra")
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "undeclared file"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_source_hash_mismatch_before_copy(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            target = fixture.source_dir.joinpath(*fixture.old_lod0_path.split("/"))
            original = bytearray(target.read_bytes())
            original[-1] ^= 0xFF
            target.write_bytes(bytes(original))
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Source SHA-256 mismatch"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)
            self.assertFalse(fixture.output_dir.exists())

    def test_rejects_headlights_mesh_sha_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            fixture.registry["models"][1]["replacement_headlights"]["mesh_sha256"] = "1" * 64
            fixture.rewrite_registry_and_manifest()
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "replacement_headlights.mesh_sha256"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_fit_socket_hash_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            bad_socket = dict(fixture.socket_data)
            bad_socket["lods"] = [
                {"sha256": "0" * 64, "batches": [15, 16]},
                {"sha256": fixture.new_lod1_sha, "batches": [5, 6]},
            ]
            (fixture.fit_dir / utp.FIT_SOCKET_FILENAME).write_text(
                json.dumps(bad_socket), encoding="utf-8"
            )
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Thor socket mesh pin mismatch"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_fit_socket_invalid_batches(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            bad_socket = dict(fixture.socket_data)
            bad_socket["lods"] = [
                {"sha256": fixture.new_lod0_sha, "batches": [14, 16]},
                {"sha256": fixture.new_lod1_sha, "batches": [5, 6]},
            ]
            (fixture.fit_dir / utp.FIT_SOCKET_FILENAME).write_text(
                json.dumps(bad_socket), encoding="utf-8"
            )
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Invalid thor_socket LOD batches"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_fit_socket_extra_key(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            bad_socket = dict(fixture.socket_data)
            bad_socket["unexpected"] = True
            (fixture.fit_dir / utp.FIT_SOCKET_FILENAME).write_text(
                json.dumps(bad_socket), encoding="utf-8"
            )
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "Invalid thor_socket fields"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_fit_materials_uv_identity_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            wrong_mat = sm.pack_surface_materials(
                asset_id="thor:close",
                mesh_uv_hash=0x123456789ABCDEF0,
                batch_materials=["thor_armor"] * 17,
                records=[{"asset_id": "thor:close", "material_name": "thor_armor"}],
            )
            (fixture.fit_dir / utp.FIT_MATERIALS_FILENAME).write_bytes(wrong_mat)
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "mesh/UV compatibility hash mismatch"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)

    def test_rejects_existing_output_directory(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            fixture.output_dir.mkdir()
            sentinel = fixture.output_dir / "keep.txt"
            sentinel.write_text("keep", encoding="utf-8")
            with fixture.baseline_patches():
                with self.assertRaises(FileExistsError):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, fixture.output_dir)
            self.assertTrue(sentinel.is_file())

    def test_rejects_overlapping_output_directory(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            nested_output = fixture.source_dir / "nested_output"
            with fixture.baseline_patches():
                with self.assertRaisesRegex(ValueError, "must not overlap"):
                    utp.update_thor_pack(fixture.source_dir, fixture.fit_dir, nested_output)

    def test_rejects_insufficient_disk_space(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            with fixture.baseline_patches():
                with mock.patch.object(
                    tpf.shutil,
                    "disk_usage",
                    return_value=_DiskUsage(total=1024, used=1000, free=24),
                ):
                    with self.assertRaisesRegex(OSError, "Insufficient disk space"):
                        utp.update_thor_pack(
                            fixture.source_dir, fixture.fit_dir, fixture.output_dir
                        )
            self.assertFalse(fixture.output_dir.exists())

    def test_rejects_reparse_point_or_link(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            flagged = fixture.source_dir.joinpath(*fixture.thor_tex_path.split("/")).absolute()

            def fake_reparse(path: Path) -> bool:
                return path.absolute() == flagged

            with fixture.baseline_patches():
                with mock.patch.object(tpf, "_is_reparse_point", side_effect=fake_reparse):
                    with self.assertRaisesRegex(ValueError, "Links and reparse points"):
                        utp.update_thor_pack(
                            fixture.source_dir, fixture.fit_dir, fixture.output_dir
                        )
            self.assertFalse(fixture.output_dir.exists())

    def test_rejects_concurrent_modification_during_copy_and_cleans_output(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            real_copy = utp._copy_verified_file
            tampered_once = False

            def tamper_during_copy(
                src_path: Path, dst_path: Path, expected_sha256: str, expected_bytes: int
            ) -> None:
                nonlocal tampered_once
                if not tampered_once:
                    tampered_once = True
                    content = bytearray(src_path.read_bytes())
                    content[0] ^= 0xFF
                    src_path.write_bytes(bytes(content))
                real_copy(src_path, dst_path, expected_sha256, expected_bytes)

            with fixture.baseline_patches():
                with mock.patch.object(utp, "_copy_verified_file", side_effect=tamper_during_copy):
                    with self.assertRaisesRegex(ValueError, "SHA-256 changed during copy"):
                        utp.update_thor_pack(
                            fixture.source_dir, fixture.fit_dir, fixture.output_dir
                        )
            self.assertFalse(fixture.output_dir.exists())

    def test_rejects_post_copy_verification_failure_and_cleans_output(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fixture = _SyntheticFixture(Path(tmp))
            real_verify = utp._verify_output_snapshot

            def corrupt_before_verify(
                output_dir: Path,
                expected_manifest: dict,
                expected_registry: dict,
                thor_index: int,
            ) -> None:
                target = output_dir.joinpath(*fixture.thor_nrm_path.split("/"))
                content = bytearray(target.read_bytes())
                content[-1] ^= 0xFF
                target.write_bytes(bytes(content))
                real_verify(output_dir, expected_manifest, expected_registry, thor_index)

            with fixture.baseline_patches():
                with mock.patch.object(
                    utp, "_verify_output_snapshot", side_effect=corrupt_before_verify
                ):
                    with self.assertRaisesRegex(ValueError, "Post-copy SHA-256 mismatch"):
                        utp.update_thor_pack(
                            fixture.source_dir, fixture.fit_dir, fixture.output_dir
                        )
            self.assertFalse(fixture.output_dir.exists())

    def test_bounded_reads_reject_oversized_json_and_fit_binaries(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fx = _SyntheticFixture(Path(tmp))
            big = fx.fit_dir / "oversized.json"
            big.write_bytes(b'{"a":"' + b"x" * 200 + b'"}')
            small_stat = mock.Mock(st_mode=big.stat().st_mode, st_size=32)
            with mock.patch.object(tpf, "MAX_JSON_BYTES", 64):
                with mock.patch.object(Path, "open", side_effect=AssertionError("opened")):
                    self.assertRaisesRegex(ValueError, "limit", tpf._read_strict_json, big, "j")
                with mock.patch.object(Path, "stat", return_value=small_stat):
                    self.assertRaisesRegex(ValueError, "limit", tpf._read_strict_json, big, "j")
            for attr, limit, name in (
                ("MAX_FIT_MESH_BYTES", len(fx.new_lod0_bytes) - 1, utp.FIT_LOD0_FILENAME),
                ("MAX_FIT_MATERIALS_BYTES", len(fx.new_mat_bytes) - 1, utp.FIT_MATERIALS_FILENAME),
            ):
                with self.subTest(attr=attr), fx.baseline_patches():
                    with mock.patch.object(utp, attr, limit):
                        with self.assertRaisesRegex(ValueError, f"{name} exceeds"):
                            utp.update_thor_pack(fx.source_dir, fx.fit_dir, fx.output_dir)

            # LOD0 must fit the same limit before the reader can reach LOD1.
            limit = len(fx.new_lod0_bytes)
            (fx.fit_dir / utp.FIT_LOD1_FILENAME).write_bytes(b"x" * (limit + 1))
            with mock.patch.object(utp, "MAX_FIT_MESH_BYTES", limit):
                with self.assertRaisesRegex(ValueError, f"{utp.FIT_LOD1_FILENAME} exceeds"):
                    utp._load_fit_artifacts(fx.fit_dir)


if __name__ == "__main__":
    unittest.main()
