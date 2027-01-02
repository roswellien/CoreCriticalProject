"""Unit tests for P04 neutral MW5 donor inventory adapter and dispatch."""

from __future__ import annotations

import hashlib
import json
import shutil
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from typing import Any
from unittest import mock

MOD_TOOLS = Path(__file__).resolve().parents[1]
REPO_ROOT = MOD_TOOLS.parents[2]
FIXTURES = REPO_ROOT / "tests" / "fixtures" / "donor-import" / "files"

if str(MOD_TOOLS) not in sys.path:
    sys.path.insert(0, str(MOD_TOOLS))

from donor_file_import import (
    DonorFileImportError,
    _pack_gltf_to_glb,
    _prepare_neutral_glb,
    import_donor_file,
)
from donor_import import run_donor_import
from donor_mw5_import import MAX_INVENTORY_JSON_BYTES, import_donor_mw5
from mech_model_converter.data import Budget
from mech_model_converter.glb import Glb


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _make_1x1_png(rgb: tuple[int, int, int]) -> bytes:
    """Build a valid minimal 1x1 RGB PNG in pure Python."""

    def chunk(kind: bytes, payload: bytes) -> bytes:
        return (
            struct.pack(">I", len(payload))
            + kind
            + payload
            + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
        )

    r, g, b = rgb
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(bytes([0, r, g, b])))
        + chunk(b"IEND", b"")
    )


def _pack_fixture_to_glb(fixture_name: str, dest_glb: Path) -> bytes:
    """Pack an authored glTF+bin fixture into a standalone GLB 2.0 file."""
    glb_bytes = _pack_gltf_to_glb(FIXTURES / fixture_name, Budget())
    dest_glb.parent.mkdir(parents=True, exist_ok=True)
    dest_glb.write_bytes(glb_bytes)
    return glb_bytes


def _pack_textured_glb(
    work_dir: Path,
    dest_glb: Path,
    png_bytes: bytes,
    *,
    material_name: str = "armor_main",
    extra_raw_png: bytes | None = None,
) -> bytes:
    """Build an authored GLB with an embedded PNG base-color texture and optional unreferenced raw mask PNG."""
    work_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(FIXTURES / "rigid.bin", work_dir / "rigid.bin")
    (work_dir / "albedo.png").write_bytes(png_bytes)
    doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
    doc["materials"][0]["name"] = material_name
    doc["images"] = [{"uri": "albedo.png"}]
    if extra_raw_png is not None:
        (work_dir / "paint_mask.png").write_bytes(extra_raw_png)
        doc["images"].append({"uri": "paint_mask.png"})
    doc["textures"] = [{"source": 0}]
    doc["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
    gltf_path = work_dir / "textured.gltf"
    gltf_path.write_text(json.dumps(doc), encoding="utf-8")
    glb_bytes = _pack_gltf_to_glb(gltf_path, Budget())
    dest_glb.parent.mkdir(parents=True, exist_ok=True)
    dest_glb.write_bytes(glb_bytes)
    return glb_bytes


def _file_record(rel_path: str, file_path: Path) -> dict[str, Any]:
    raw = file_path.read_bytes()
    return {"path": rel_path, "sha256": _sha256_bytes(raw), "bytes": len(raw)}


def _base_inventory(
    exterior_rel: str,
    exterior_path: Path,
    *,
    cockpit_rel: str | None = None,
    cockpit_path: Path | None = None,
) -> dict[str, Any]:
    """Construct a valid synthetic version-1 neutral MW5 inventory."""
    return {
        "version": 1,
        "identity": {
            "game": "mw5",
            "build": "authored-test-build-1.0",
            "edition": "authored-base",
        },
        "exterior": _file_record(exterior_rel, exterior_path),
        "cockpit": (
            None
            if cockpit_rel is None or cockpit_path is None
            else _file_record(cockpit_rel, cockpit_path)
        ),
        "indices": {
            "idx_pak0": {
                "path": "Content/Paks/authored_chunk0.pak",
                "sha256": "1" * 64,
                "bytes": 4096,
            }
        },
        "members": {
            "mem_mesh_0": {
                "path": "Content/Objects/Authored/test_chassis.uasset",
                "sha256": "2" * 64,
                "bytes": 2048,
                "container": "pak_authored_0",
                "index": "idx_pak0",
            }
        },
        "tools": [
            {
                "name": "authored_mw5_extractor",
                "version": "0.1.0-test",
                "sha256": "3" * 64,
            }
        ],
        "omissions": {
            "authored_note": {
                "reason": "Synthetic test omission from inventory.",
                "context": "authored_inventory",
            }
        },
    }


class DonorMw5ImportTests(unittest.TestCase):
    def test_mw5_explicit_basis_and_unknown_forward_survive_saved_rig(self) -> None:
        authored = self.root / "basis-input"
        glb = authored / "exterior.glb"
        _pack_fixture_to_glb("skinned.gltf", glb)
        for forward in ("+X", "-Z", "unverified", None):
            payload = _base_inventory("exterior.glb", glb)
            if forward is not None:
                payload["basis"] = dict(forward=forward, up="+Y", storage="row-major", vectors="column", units=1.0)
            inventory = self._write_inventory(authored, payload)
            result = import_donor_mw5(inventory, self.root / str(forward) / "import-001")
            saved = json.loads(Path(result["import"]).read_text())
            rig = json.loads(Path(result["skeleton"]).read_text())
            self.assertEqual(saved["basis"]["forward"], forward or "unverified")
            self.assertEqual(rig["basis"], saved["basis"])
            self.assertEqual("forward_axis_unverified" in saved["omissions"], forward in (None, "unverified"))
        for basis in (dict(forward="+Z", up="+Y", storage="row-major", vectors="column", units=1),
                      dict(forward="+X", up="+Z", storage="row-major", vectors="column", units=1),
                      dict(forward="+X", up="+Y", storage="row-major", vectors="column", units=True)):
            payload = _base_inventory("exterior.glb", glb)
            payload["basis"] = basis
            inventory = self._write_inventory(authored, payload)
            with self.assertRaisesRegex(DonorFileImportError, "basis"):
                import_donor_mw5(inventory, self.root / "invalid-basis" / "import-001")

    def test_explicit_mw5_fire_bone_and_socket_survive_saved_lists(self) -> None:
        authored = self.root / "explicit-sockets"
        authored.mkdir()
        shutil.copyfile(FIXTURES / "skinned.bin", authored / "skinned.bin")
        source = json.loads((FIXTURES / "skinned.gltf").read_text())
        source["nodes"][2]["name"] = "wep1_RA1_FireBone"
        source["nodes"][2]["extras"] = {"donorSocketKind": "weapon"}
        source["nodes"][3]["name"] = "wep1_RA1_Fire01"
        source["nodes"][3]["extras"] = {"donorSocketKind": "weapon"}
        gltf = authored / "authored.gltf"
        gltf.write_text(json.dumps(source))
        glb = authored / "exterior.glb"
        glb.write_bytes(_pack_gltf_to_glb(gltf, Budget()))
        inventory = self._write_inventory(authored, _base_inventory("exterior.glb", glb))
        result = import_donor_mw5(inventory, self.root / "saved" / "import-001")
        saved = json.loads(Path(result["import"]).read_text())
        rig = json.loads(Path(result["skeleton"]).read_text())
        for document in (saved, rig):
            self.assertEqual(document["sockets"]["wep1_RA1_Fire01"]["kind"], "weapon")
            self.assertEqual(document["sockets"]["wep1_RA1_FireBone"]["joint"], "wep1_RA1_FireBone")
        source["nodes"][3]["extras"]["donorSocketKind"] = "invented"
        gltf.write_text(json.dumps(source))
        glb.write_bytes(_pack_gltf_to_glb(gltf, Budget()))
        inventory = self._write_inventory(authored, _base_inventory("exterior.glb", glb))
        with self.assertRaisesRegex(DonorFileImportError, "Invalid explicit"):
            import_donor_mw5(inventory, self.root / "invalid" / "import-001")

    def test_dispatch_stages_inside_request_owner_for_kill_cleanup(self) -> None:
        authored = self.root / "staging-input"
        glb = authored / "exterior.glb"
        _pack_fixture_to_glb("rigid.gltf", glb)
        inventory = self._write_inventory(authored, _base_inventory("exterior.glb", glb))
        scratch = self.root / ("authored-project-" + "x" * 72) / ".di-authored"
        scratch.mkdir(parents=True)
        request = scratch / "request.json"
        request.write_text(json.dumps({"version": 1, "source_kind": "mw5", "input": str(inventory),
            "output": str(self.root / "donor" / "import-001")}))
        from donor_mw5_import import import_donor_mw5 as actual_import

        def inspect_stage(*args, **kwargs):
            self.assertEqual(kwargs["staging_parent"], scratch)
            kwargs["after_stage_hook"] = lambda stage: self.assertEqual(stage.parent, scratch)
            return actual_import(*args, **kwargs)

        with mock.patch("donor_import.import_donor_mw5", side_effect=inspect_stage):
            self.assertTrue(run_donor_import(request)["ok"])
        self.assertEqual(list(scratch.glob(".donor-mw5-staging-*")), [])
        self.assertEqual([path.name for path in scratch.iterdir()], ["request.json"])
        self.assertEqual(list((self.root / "donor").glob(".donor-mw5-staging-*")), [])

    def test_canonical_skin_reuses_bytes_without_skipping_validation_or_uv_fallback(self) -> None:
        source = self.root / "canonical"
        source.mkdir()
        doc = json.loads((FIXTURES / "skinned.gltf").read_text())
        binary = bytearray((FIXTURES / "skinned.bin").read_bytes())
        binary[192:216] = bytes([1, 0, 0, 0]) * 6
        binary[216:312] = struct.pack("<4f", 1, 0, 0, 0) * 6
        (source / "skinned.bin").write_bytes(binary)
        gltf = source / "skinned.gltf"
        gltf.write_text(json.dumps(doc))
        path = source / "canonical.glb"
        original = _pack_gltf_to_glb(gltf, Budget())
        path.write_bytes(original)
        preparation, reader = _prepare_neutral_glb(path, Budget(), None, None)
        self.assertIsNotNone(reader)
        self.assertEqual(path.read_bytes(), original)
        self.assertFalse(preparation["generated_uvs"])

        doc["meshes"][0]["primitives"][0]["attributes"].pop("TEXCOORD_0")
        gltf.write_text(json.dumps(doc))
        path.write_bytes(_pack_gltf_to_glb(gltf, Budget()))
        preparation, _ = _prepare_neutral_glb(path, Budget(), None, "box")
        self.assertTrue(preparation["generated_uvs"])
        self.assertIn("TEXCOORD_0", Glb(path).doc["meshes"][0]["primitives"][0]["attributes"])

        binary[216:312] = bytes(96)
        (source / "skinned.bin").write_bytes(binary)
        path.write_bytes(_pack_gltf_to_glb(gltf, Budget()))
        with self.assertRaisesRegex(DonorFileImportError, "zero total"):
            _prepare_neutral_glb(path, Budget(), None, "box")

    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def _write_inventory(self, inv_dir: Path, payload: dict[str, Any]) -> Path:
        inv_dir.mkdir(parents=True, exist_ok=True)
        inv_path = inv_dir / "inventory.json"
        inv_path.write_text(json.dumps(payload, indent=2), encoding="utf-8")
        return inv_path

    def test_mw5_rigid_glb_import_identity_materials_sockets_preview_and_provenance(self) -> None:
        inv_dir = self.root / "mw5_inv_rigid"
        ext_glb = inv_dir / "meshes" / "exterior.glb"
        _pack_fixture_to_glb("rigid.gltf", ext_glb)
        inv_payload = _base_inventory("meshes/exterior.glb", ext_glb)
        inv_path = self._write_inventory(inv_dir, inv_payload)

        # Reference P03 file import on the exact same GLB to verify preview parity.
        ref_out = self.root / "ref" / "import-007"
        ref_res = import_donor_file(ext_glb, ref_out)
        ref_preview_bytes = (ref_out / "preview.json").read_bytes()

        out = self.root / "donor" / "import-007"
        req_path = self.root / "req_mw5.json"
        req_path.write_text(
            json.dumps(
                {
                    "version": 1,
                    "source_kind": "mw5",
                    "input": str(inv_path),
                    "output": str(out),
                }
            ),
            encoding="utf-8",
        )
        result = run_donor_import(req_path)
        self.assertTrue(result["ok"])
        self.assertIsNone(result["skeleton"])
        self.assertIsNone(result["cockpit"])
        self.assertEqual(Path(result["import"]), out / "donor-import.json")
        self.assertEqual(Path(result["exterior"]), out / "exterior.glb")

        import_text = Path(result["import"]).read_text(encoding="utf-8")
        self.assertNotIn(str(self.root), import_text)
        doc = json.loads(import_text)
        self.assertEqual(doc["version"], 1)
        self.assertEqual(doc["run"], "import-007")
        self.assertEqual(doc["source_kind"], "mw5")
        self.assertEqual(doc["identity"], inv_payload["identity"])
        self.assertEqual(doc["indices"], inv_payload["indices"])
        self.assertEqual(doc["members"], inv_payload["members"])
        self.assertNotIn("containers", doc)
        self.assertIsNone(doc["cockpit"])
        self.assertIn("socket_weapon_left", doc["sockets"])
        self.assertIn("no_skeleton", doc["omissions"])
        self.assertIn("authored_note", doc["omissions"])
        tool_names = [t["name"] for t in doc["tools"]]
        self.assertIn("donor_mw5_import", tool_names)
        self.assertIn("donor_file_import", tool_names)
        self.assertIn("authored_mw5_extractor", tool_names)

        # Preview report matches P03 file adapter output byte-for-byte.
        self.assertEqual((out / "preview.json").read_bytes(), ref_preview_bytes)
        self.assertEqual(doc["preview"]["sha256"], _sha256_bytes(ref_preview_bytes))
        self.assertEqual(doc["preview"]["bytes"], len(ref_preview_bytes))

        # Re-read normalized exterior.glb via existing Glb reader.
        scene = Glb(Path(result["exterior"])).scene()
        self.assertEqual(sorted(o["name"] for o in scene["objects"]), ["LeftArm", "Torso"])
        self.assertEqual(
            sorted(o["material"] for o in scene["objects"]), ["armor_main", "armor_trim"]
        )

        # Inputs contain exterior GLB and inventory JSON with matching hashes and bytes.
        input_paths = sorted(entry["path"] for entry in doc["inputs"].values())
        self.assertEqual(input_paths, ["inputs/exterior.glb", "inputs/mw5_inventory.json"])
        for entry in doc["inputs"].values():
            copied = out / entry["path"]
            self.assertTrue(copied.is_file())
            self.assertEqual(copied.stat().st_size, entry["bytes"])
            self.assertEqual(_sha256_file(copied), entry["sha256"])

        # Staging directory cleaned up.
        self.assertEqual([p.name for p in out.parent.iterdir()], ["import-007"])

    def test_mw5_skinned_glb_preserves_skeleton_run_id_and_weights(self) -> None:
        inv_dir = self.root / "mw5_inv_skinned"
        ext_glb = inv_dir / "chassis.glb"
        _pack_fixture_to_glb("skinned.gltf", ext_glb)
        inv_path = self._write_inventory(inv_dir, _base_inventory("chassis.glb", ext_glb))

        out = self.root / "donor" / "import-012"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        self.assertIsNotNone(result["skeleton"])

        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        skel = json.loads(Path(result["skeleton"]).read_text(encoding="utf-8"))
        self.assertEqual(doc["run"], "import-012")
        self.assertEqual(skel["run"], "import-012")
        self.assertEqual(set(skel["joints"]), {"pelvis", "torso"})
        self.assertIn("socket_weapon_right", skel["sockets"])

        scene = Glb(Path(result["exterior"])).scene()
        verts = scene["objects"][0]["vertices"]
        self.assertEqual(max(verts[0]["weights"], key=lambda w: w[1])[0], "pelvis")
        self.assertEqual(max(verts[3]["weights"], key=lambda w: w[1])[0], "torso")

    def test_mw5_optional_cockpit_and_unique_texture_prefix(self) -> None:
        inv_dir = self.root / "mw5_inv_cockpit"
        ext_png = _make_1x1_png((20, 80, 200))
        cockpit_png = _make_1x1_png((210, 40, 30))
        ext_glb = inv_dir / "exterior.glb"
        cockpit_glb = inv_dir / "interior" / "cockpit.glb"
        _pack_textured_glb(self.root / "build_ext", ext_glb, ext_png, material_name="ext_hull")
        _pack_textured_glb(
            self.root / "build_cockpit", cockpit_glb, cockpit_png, material_name="cockpit_panel"
        )
        inv_payload = _base_inventory(
            "exterior.glb", ext_glb, cockpit_rel="interior/cockpit.glb", cockpit_path=cockpit_glb
        )
        inv_path = self._write_inventory(inv_dir, inv_payload)

        ref_out = self.root / "ref_ext" / "import-003"
        import_donor_file(ext_glb, ref_out)
        ref_preview = (ref_out / "preview.json").read_bytes()

        out = self.root / "donor" / "import-003"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        self.assertEqual(Path(result["cockpit"]), out / "cockpit.glb")

        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        self.assertIsNotNone(doc["cockpit"])
        self.assertEqual(doc["cockpit"]["path"], "cockpit.glb")
        self.assertEqual(doc["cockpit"]["sha256"], _sha256_file(out / "cockpit.glb"))
        self.assertEqual(doc["cockpit"]["bytes"], (out / "cockpit.glb").stat().st_size)
        # Exterior preview is preserved untouched even when cockpit is present.
        self.assertEqual((out / "preview.json").read_bytes(), ref_preview)

        # Cockpit GLB is valid and readable through Glb.
        cockpit_scene = Glb(out / "cockpit.glb").scene()
        self.assertEqual(sorted(o["name"] for o in cockpit_scene["objects"]), ["LeftArm", "Torso"])

        # Exterior and cockpit textures have non-colliding paths and exact embedded PNG bytes.
        tex_by_path = {entry["path"]: entry for entry in doc["textures"].values()}
        self.assertIn("textures/embedded/image_0.png", tex_by_path)
        self.assertIn("textures/cockpit/embedded/image_0.png", tex_by_path)
        self.assertEqual((out / "textures/embedded/image_0.png").read_bytes(), ext_png)
        self.assertEqual((out / "textures/cockpit/embedded/image_0.png").read_bytes(), cockpit_png)
        self.assertEqual(
            tex_by_path["textures/cockpit/embedded/image_0.png"]["sha256"],
            _sha256_bytes(cockpit_png),
        )
        self.assertIn(
            "inputs/cockpit/cockpit.glb", [entry["path"] for entry in doc["inputs"].values()]
        )

    def test_mw5_texture_bindings_assign_raw_extra_images_and_reject_invalid(self) -> None:
        inv_dir = self.root / "mw5_inv_bindings"
        ext_albedo = _make_1x1_png((10, 120, 220))
        ext_mask = _make_1x1_png((255, 0, 128))
        cockpit_albedo = _make_1x1_png((40, 200, 50))
        cockpit_mask = _make_1x1_png((128, 128, 0))
        ext_glb = inv_dir / "exterior.glb"
        cockpit_glb = inv_dir / "cockpit.glb"
        _pack_textured_glb(
            self.root / "tb_ext",
            ext_glb,
            ext_albedo,
            material_name="ext_hull",
            extra_raw_png=ext_mask,
        )
        _pack_textured_glb(
            self.root / "tb_cockpit",
            cockpit_glb,
            cockpit_albedo,
            material_name="cockpit_panel",
            extra_raw_png=cockpit_mask,
        )
        inv_payload = _base_inventory(
            "exterior.glb", ext_glb, cockpit_rel="cockpit.glb", cockpit_path=cockpit_glb
        )
        inv_payload["texture_bindings"] = {
            "exterior": [
                {"image": 0, "material": "ext_hull", "role": "base-color"},
                {"image": 1, "material": "ext_hull", "role": "other"},
            ],
            "cockpit": [
                {"image": 1, "material": "cockpit_panel", "role": "other"},
            ],
        }
        inv_path = self._write_inventory(inv_dir, inv_payload)
        out = self.root / "donor" / "import-020"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])

        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        by_path = {entry["path"]: entry for entry in doc["textures"].values()}
        self.assertEqual(by_path["textures/embedded/image_0.png"]["material"], "ext_hull")
        self.assertEqual(by_path["textures/embedded/image_0.png"]["role"], "base-color")
        self.assertEqual(by_path["textures/embedded/image_1.png"]["material"], "ext_hull")
        self.assertEqual(by_path["textures/embedded/image_1.png"]["role"], "other")
        self.assertEqual((out / "textures/embedded/image_1.png").read_bytes(), ext_mask)
        self.assertEqual(
            by_path["textures/cockpit/embedded/image_1.png"]["material"], "cockpit_panel"
        )
        self.assertEqual(by_path["textures/cockpit/embedded/image_1.png"]["role"], "other")
        self.assertEqual((out / "textures/cockpit/embedded/image_1.png").read_bytes(), cockpit_mask)

        # Invalid texture_bindings mutations fail cleanly.
        invalid_cases: list[tuple[str, Any, str]] = [
            (
                "missing_image_index",
                {"exterior": [{"image": 9, "material": "ext_hull", "role": "other"}]},
                "missing embedded image index 9",
            ),
            (
                "unknown_material",
                {"exterior": [{"image": 1, "material": "nonexistent_mat", "role": "other"}]},
                "unknown material",
            ),
            (
                "case_collision_material",
                {"exterior": [{"image": 1, "material": "EXT_HULL", "role": "other"}]},
                "collides in case",
            ),
            (
                "conflict_direct_bind",
                {"exterior": [{"image": 0, "material": "ext_hull", "role": "normal"}]},
                "conflicts with direct GLB binding",
            ),
            (
                "duplicate_image",
                {
                    "exterior": [
                        {"image": 1, "material": "ext_hull", "role": "other"},
                        {"image": 1, "material": "ext_hull", "role": "other"},
                    ]
                },
                "Duplicate texture binding",
            ),
            (
                "invalid_role",
                {"exterior": [{"image": 1, "material": "ext_hull", "role": "metallic"}]},
                "Invalid texture role",
            ),
        ]
        for label, bad_tb, pattern in invalid_cases:
            with self.subTest(binding_case=label):
                bad_doc = json.loads(json.dumps(inv_payload))
                bad_doc["texture_bindings"] = bad_tb
                bad_inv = inv_dir / f"inv_tb_{label}.json"
                bad_inv.write_text(json.dumps(bad_doc), encoding="utf-8")
                out_bad = self.root / f"out_tb_{label}"
                with self.assertRaisesRegex(DonorFileImportError, pattern):
                    import_donor_mw5(bad_inv, out_bad)
                self.assertFalse(out_bad.exists())

        # Cockpit bindings without cockpit GLB are rejected.
        no_cockpit_doc = _base_inventory("exterior.glb", ext_glb)
        no_cockpit_doc["texture_bindings"] = {
            "cockpit": [{"image": 0, "material": "cockpit_panel", "role": "other"}]
        }
        bad_nc_inv = inv_dir / "inv_tb_no_cockpit.json"
        bad_nc_inv.write_text(json.dumps(no_cockpit_doc), encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "without a cockpit GLB"):
            import_donor_mw5(bad_nc_inv, self.root / "out_tb_no_cockpit")

    def test_malformed_corrupt_and_bounded_inventory_rejected(self) -> None:
        inv_dir = self.root / "mw5_inv_bad"
        ext_glb = inv_dir / "exterior.glb"
        _pack_fixture_to_glb("rigid.gltf", ext_glb)
        valid = _base_inventory("exterior.glb", ext_glb)

        # Duplicate key in raw JSON.
        dup_path = inv_dir / "dup.json"
        dup_path.write_text('{"version": 1, "version": 1}', encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "duplicate JSON key"):
            import_donor_mw5(dup_path, self.root / "out_dup")

        # Non-finite constant (NaN).
        nan_path = inv_dir / "nan.json"
        nan_path.write_text('{"version": NaN}', encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "finite"):
            import_donor_mw5(nan_path, self.root / "out_nan")

        # Invalid UTF-8.
        bad_utf8 = inv_dir / "bad_utf8.json"
        bad_utf8.write_bytes(b"\xff\xfeinvalid")
        with self.assertRaises(DonorFileImportError):
            import_donor_mw5(bad_utf8, self.root / "out_utf8")

        # Oversized inventory JSON (> 32 MiB via mocked stat size).
        normal_inv = self._write_inventory(inv_dir, valid)
        real_stat = Path.stat

        def fake_stat(p: Path, *args: Any, **kwargs: Any) -> Any:
            st = real_stat(p, *args, **kwargs)
            if p == normal_inv:
                return mock.Mock(st_size=MAX_INVENTORY_JSON_BYTES + 1, st_mode=st.st_mode)
            return st

        with mock.patch.object(Path, "stat", autospec=True, side_effect=fake_stat):
            with self.assertRaisesRegex(DonorFileImportError, "32 MiB"):
                import_donor_mw5(normal_inv, self.root / "out_oversize")

        # Structured field rejections.
        mutations: list[tuple[str, Any, str]] = [
            ("unknown_top_field", lambda d: d.__setitem__("extra", 1), "unknown field"),
            ("wrong_version_int", lambda d: d.__setitem__("version", 2), "version"),
            ("wrong_version_bool", lambda d: d.__setitem__("version", True), "version"),
            ("wrong_game", lambda d: d["identity"].__setitem__("game", "mw4"), "mw5"),
            ("unknown_identity_field", lambda d: d["identity"].__setitem__("x", 1), "unknown"),
            ("oversized_build", lambda d: d["identity"].__setitem__("build", "a" * 1025), "1024"),
            ("control_char_build", lambda d: d["identity"].__setitem__("build", "a\nb"), "control"),
            ("bad_sha256", lambda d: d["exterior"].__setitem__("sha256", "Z" * 64), "SHA-256"),
            ("bool_bytes", lambda d: d["exterior"].__setitem__("bytes", True), "integer"),
            (
                "unknown_member_index",
                lambda d: d["members"]["mem_mesh_0"].__setitem__("index", "missing_idx"),
                "unknown index",
            ),
            (
                "member_missing_container",
                lambda d: d["members"]["mem_mesh_0"].pop("container"),
                "required fields",
            ),
            (
                "too_many_members",
                lambda d: d.__setitem__(
                    "members",
                    {
                        f"m_{i}": {
                            "path": f"a/m_{i}.uasset",
                            "sha256": "2" * 64,
                            "bytes": 1,
                            "container": "pak0",
                            "index": None,
                        }
                        for i in range(4097)
                    },
                ),
                "4096",
            ),
            (
                "too_many_tools",
                lambda d: d.__setitem__(
                    "tools",
                    [{"name": f"t_{i}", "version": "1", "sha256": "3" * 64} for i in range(65)],
                ),
                "64",
            ),
            (
                "too_many_omissions",
                lambda d: d.__setitem__(
                    "omissions",
                    {f"o_{i}": {"reason": "r", "context": "c"} for i in range(257)},
                ),
                "256",
            ),
            (
                "bad_stable_id_key",
                lambda d: d["omissions"].__setitem__("../bad", {"reason": "r", "context": "c"}),
                "Invalid stable identifier",
            ),
        ]
        for label, mutator, pattern in mutations:
            with self.subTest(case=label):
                case_doc = json.loads(json.dumps(valid))
                mutator(case_doc)
                case_inv = inv_dir / f"inv_{label}.json"
                case_inv.write_text(json.dumps(case_doc), encoding="utf-8")
                out_case = self.root / f"out_{label}"
                with self.assertRaisesRegex(DonorFileImportError, pattern):
                    import_donor_mw5(case_inv, out_case)
                self.assertFalse(out_case.exists())

        # Blender UV generation is refused without invoking subprocesses.
        with mock.patch("donor_blender_import.subprocess.run") as sub_mock:
            with self.assertRaisesRegex(DonorFileImportError, "Blender"):
                import_donor_mw5(
                    normal_inv,
                    self.root / "out_no_blender",
                    uv_generation="blender_smart_project",
                )
            sub_mock.assert_not_called()

    def test_hash_length_mismatch_and_toctou_abort_cleanly(self) -> None:
        inv_dir = self.root / "mw5_inv_hashes"
        ext_glb = inv_dir / "exterior.glb"
        _pack_fixture_to_glb("rigid.gltf", ext_glb)
        valid = _base_inventory("exterior.glb", ext_glb)

        # Wrong exterior hash.
        bad_sha = json.loads(json.dumps(valid))
        bad_sha["exterior"]["sha256"] = "0" * 64
        inv_bad_sha = self._write_inventory(inv_dir, bad_sha)
        with self.assertRaisesRegex(DonorFileImportError, "SHA-256 mismatch"):
            import_donor_mw5(inv_bad_sha, self.root / "out_bad_sha")

        # Wrong exterior byte length.
        bad_len = json.loads(json.dumps(valid))
        bad_len["exterior"]["bytes"] = bad_len["exterior"]["bytes"] + 1
        inv_bad_len = self._write_inventory(inv_dir, bad_len)
        with self.assertRaisesRegex(DonorFileImportError, "byte length mismatch"):
            import_donor_mw5(inv_bad_len, self.root / "out_bad_len")

        # TOCTOU: source GLB mutated during staging fails closed and removes staging dir.
        inv_good = self._write_inventory(inv_dir, valid)
        original_glb_bytes = ext_glb.read_bytes()

        def mutate_glb(_stage: Path) -> None:
            ext_glb.write_bytes(original_glb_bytes + b"\x00")

        out_parent = self.root / "toctou_parent"
        out_target = out_parent / "import-099"
        with self.assertRaisesRegex(DonorFileImportError, "modified during staging"):
            import_donor_mw5(inv_good, out_target, after_stage_hook=mutate_glb)
        self.assertFalse(out_target.exists())
        self.assertEqual(list(out_parent.iterdir()), [])

    def test_path_escapes_links_collisions_and_non_glb_refused(self) -> None:
        inv_dir = self.root / "mw5_inv_paths"
        ext_glb = inv_dir / "exterior.glb"
        _pack_fixture_to_glb("rigid.gltf", ext_glb)
        valid = _base_inventory("exterior.glb", ext_glb)

        bad_paths = [
            ("traversal", "../escape.glb", "traversal"),
            ("absolute_posix", "/etc/model.glb", "non-relative"),
            ("absolute_drive", "C:/model.glb", "non-relative"),
            ("unc", "//server/share/model.glb", "non-relative"),
            ("backslash", r"sub\model.glb", "non-relative"),
            ("url", "file:///model.glb", "non-relative"),
            ("reserved_win", "sub/CON.glb", "reserved Windows"),
            ("trailing_dot", "sub/model.glb.", "reserved Windows"),
            ("non_glb", "exterior.gltf", ".glb"),
        ]
        for label, bad_path, pattern in bad_paths:
            with self.subTest(path_case=label):
                case_doc = json.loads(json.dumps(valid))
                case_doc["exterior"]["path"] = bad_path
                inv_case = inv_dir / f"inv_{label}.json"
                inv_case.write_text(json.dumps(case_doc), encoding="utf-8")
                with self.assertRaisesRegex(DonorFileImportError, pattern):
                    import_donor_mw5(inv_case, self.root / f"out_path_{label}")

        # Case collision between exterior and cockpit relative paths.
        case_coll = json.loads(json.dumps(valid))
        case_coll["cockpit"] = {
            "path": "Exterior.glb",
            "sha256": valid["exterior"]["sha256"],
            "bytes": valid["exterior"]["bytes"],
        }
        inv_coll = inv_dir / "inv_case_coll.json"
        inv_coll.write_text(json.dumps(case_coll), encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "Case collision"):
            import_donor_mw5(inv_coll, self.root / "out_case_coll")

        # Symlink / reparse point refused.
        inv_valid = self._write_inventory(inv_dir, valid)
        with mock.patch("donor_blend_scan.is_reparse_or_link", return_value=True):
            with self.assertRaisesRegex(DonorFileImportError, "Linked or reparse"):
                import_donor_mw5(inv_valid, self.root / "out_reparse")

    def test_failure_preserves_existing_output_and_source_and_cleans_staging(self) -> None:
        inv_dir = self.root / "mw5_inv_preserve"
        ext_glb = inv_dir / "exterior.glb"
        original_glb = _pack_fixture_to_glb("rigid.gltf", ext_glb)
        inv_path = self._write_inventory(inv_dir, _base_inventory("exterior.glb", ext_glb))
        original_inv = inv_path.read_bytes()

        # Existing output directory is preserved untouched.
        existing_out = self.root / "donor" / "import-001"
        existing_out.mkdir(parents=True)
        sentinel = existing_out / "keep.txt"
        sentinel.write_text("do-not-overwrite", encoding="utf-8")
        sibling = self.root / "donor" / "unrelated-dir"
        sibling.mkdir()
        (sibling / "other.txt").write_text("keep-sibling", encoding="utf-8")

        with self.assertRaisesRegex(DonorFileImportError, "already exists"):
            import_donor_mw5(inv_path, existing_out)

        self.assertEqual(sentinel.read_text(encoding="utf-8"), "do-not-overwrite")
        self.assertEqual((sibling / "other.txt").read_text(encoding="utf-8"), "keep-sibling")
        self.assertEqual(ext_glb.read_bytes(), original_glb)
        self.assertEqual(inv_path.read_bytes(), original_inv)
        self.assertEqual(
            sorted(p.name for p in existing_out.parent.iterdir()),
            ["import-001", "unrelated-dir"],
        )

    def test_donor_import_dispatch_file_mw5_and_unavailable_kinds(self) -> None:
        # Unavailable kinds (mw4, mwo) return ok=False without touching output.
        for kind in ("mw4", "mwo"):
            with self.subTest(source_kind=kind):
                req = self.root / f"req_{kind}.json"
                out = self.root / f"out_{kind}"
                req.write_text(
                    json.dumps(
                        {
                            "version": 1,
                            "source_kind": kind,
                            "input": str(FIXTURES / "plain.stl"),
                            "output": str(out),
                        }
                    ),
                    encoding="utf-8",
                )
                res = run_donor_import(req)
                self.assertFalse(res["ok"])
                self.assertEqual(res["context"], "donor-import")
                self.assertIn(kind, res["message"])
                self.assertFalse(out.exists())

        # Ordinary file dispatch remains unchanged.
        req_file = self.root / "req_file.json"
        out_file = self.root / "donor" / "import-file-001"
        req_file.write_text(
            json.dumps(
                {
                    "version": 1,
                    "source_kind": "file",
                    "input": str(FIXTURES / "rigid.gltf"),
                    "output": str(out_file),
                }
            ),
            encoding="utf-8",
        )
        res_file = run_donor_import(req_file)
        self.assertTrue(res_file["ok"])
        doc_file = json.loads(Path(res_file["import"]).read_text(encoding="utf-8"))
        self.assertEqual(doc_file["source_kind"], "file")


def _make_png(width: int, height: int, pixels: list[tuple[int, int, int]]) -> bytes:
    """Author a small RGB PNG in pure Python (row-major pixels)."""

    def chunk(kind: bytes, payload: bytes) -> bytes:
        return (
            struct.pack(">I", len(payload))
            + kind
            + payload
            + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
        )

    assert len(pixels) == width * height
    raw = bytearray()
    for row in range(height):
        raw.append(0)  # filter type: none
        for column in range(width):
            raw.extend(bytes(pixels[row * width + column]))
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(bytes(raw)))
        + chunk(b"IEND", b"")
    )


def _pack_paint_glb(
    work_dir: Path,
    dest_glb: Path,
    masks: dict[str, bytes],
    material_params: dict[str, list[tuple[str, int, str]]],
) -> bytes:
    """Author a GLB shaped like the C# extractor's: materials with raw mask
    images in `extras.textureParameters` and no baseColorTexture (grey 0.65)."""
    work_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(FIXTURES / "rigid.bin", work_dir / "rigid.bin")
    doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
    doc["materials"][0]["name"] = "Body"
    doc["materials"][1]["name"] = "Weapons"
    images = []
    for index, (file_name, blob) in enumerate(masks.items()):
        (work_dir / file_name).write_bytes(blob)
        images.append({"uri": file_name})
    doc["images"] = images
    # Mirror the C# writer: the first normal-classified parameter becomes the
    # material's glTF normalTexture; masks stay unreferenced extras.
    doc["textures"] = []
    for material in doc["materials"]:
        material["pbrMetallicRoughness"] = {
            "baseColorFactor": [0.65, 0.65, 0.65, 1.0],
            "metallicFactor": 0.0,
            "roughnessFactor": 0.7,
        }
        params = material_params.get(material["name"], [])
        material["extras"] = {
            "slotName": material["name"],
            "textureParameters": [
                {"parameter": parameter, "image": image, "role": role}
                for parameter, image, role in params
            ],
        }
        for parameter, image, role in params:
            if role == "normal":
                doc["textures"].append({"source": image})
                material["normalTexture"] = {"index": len(doc["textures"]) - 1}
                break
    gltf_path = work_dir / "paint.gltf"
    gltf_path.write_text(json.dumps(doc), encoding="utf-8")
    glb_bytes = _pack_gltf_to_glb(gltf_path, Budget())
    dest_glb.parent.mkdir(parents=True, exist_ok=True)
    dest_glb.write_bytes(glb_bytes)
    return glb_bytes


def _paint_inventory(
    inv_dir: Path,
    ext_glb: Path,
    *,
    material_parameters: Any,
    omissions: dict[str, Any] | None = None,
    texture_bindings: Any = None,
) -> Path:
    payload = _base_inventory("exterior.glb", ext_glb)
    payload["material_parameters"] = material_parameters
    if omissions is not None:
        payload["omissions"].update(omissions)
    if texture_bindings is not None:
        payload["texture_bindings"] = texture_bindings
    inv_dir.mkdir(parents=True, exist_ok=True)
    inv_path = inv_dir / "inventory.json"
    inv_path.write_text(json.dumps(payload, indent=2), encoding="utf-8")
    return inv_path


PAINT_MASKS = {
    "paint_mask.png": _make_png(
        2, 2, [(255, 0, 0), (255, 255, 0), (255, 0, 255), (0, 0, 0)]
    ),
    "metal_id.png": _make_png(2, 2, [(0, 0, 0)] * 4),
    "wear.png": _make_png(2, 2, [(0, 0, 0)] * 4),
    "normal.png": _make_png(2, 2, [(128, 128, 255)] * 4),
    "window_normal.png": _make_png(2, 2, [(128, 128, 255)] * 4),
    "weapon_paint.png": _make_png(2, 2, [(255, 0, 0), (0, 0, 0), (0, 0, 0), (0, 0, 0)]),
    "weapon_normal.png": _make_png(2, 2, [(128, 128, 255)] * 4),
}

PAINT_IMAGE_INDEX = {
    "paint_mask.png": 0,
    "metal_id.png": 1,
    "wear.png": 2,
    "normal.png": 3,
    "window_normal.png": 4,
    "weapon_paint.png": 5,
    "weapon_normal.png": 6,
}

BODY_PARAMS: list[tuple[str, int, str]] = [
    ("RGBPaintMask", 0, "other"),
    ("MetalID", 1, "other"),
    ("ScratchDirtGrime", 2, "other"),
    ("NormalMap", 3, "normal"),
    ("WindowNormal", 4, "normal"),
]

WEAPON_PARAMS: list[tuple[str, int, str]] = [
    ("RGBPaintMask", 5, "other"),
    ("NormalMap", 6, "normal"),
]

COLOUR_PARAMETERS = {
    "exterior": {
        "Body": {
            "vector": [
                {"name": "PrimaryColor", "value": [0.1, 0.2, 0.3, 1.0]},
                {"name": "SecondaryColor", "value": [0.8, 0.1, 0.1, 1.0]},
                {"name": "TertiaryColor", "value": [0.1, 0.8, 0.1, 1.0]},
                {"name": "MetalColor", "value": [0.5, 0.5, 0.55, 1.0]},
            ],
            "scalar": [{"name": "WearAmount", "value": [0.5]}],
            "switch": [{"name": "UsePaint", "value": [1]}],
        },
        "Weapons": {
            "vector": [{"name": "PrimaryColor", "value": [0.05, 0.05, 0.08, 1.0]}],
            "scalar": [],
            "switch": [],
        },
    }
}


class DonorMw5PaintTests(unittest.TestCase):
    """Issue #1410: MW5 imports bake their real default colours, not 0.65 grey."""

    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    @staticmethod
    def _require_image_libs() -> None:
        try:
            import numpy  # noqa: F401
            from PIL import Image  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("NumPy/Pillow not installed")

    def _paint_glb(self, inv_dir: Path, masks: dict[str, bytes] | None = None) -> Path:
        ext_glb = inv_dir / "exterior.glb"
        _pack_paint_glb(
            self.root / "build_paint",
            ext_glb,
            masks if masks is not None else PAINT_MASKS,
            {"Body": BODY_PARAMS, "Weapons": WEAPON_PARAMS},
        )
        return ext_glb

    def _bindings(self) -> dict[str, Any]:
        return {
            "exterior": [
                {"image": 0, "material": "Body", "role": "other"},
                {"image": 1, "material": "Body", "role": "other"},
                {"image": 2, "material": "Body", "role": "other"},
                {"image": 3, "material": "Body", "role": "normal"},
                {"image": 4, "material": "Body", "role": "normal"},
                {"image": 5, "material": "Weapons", "role": "other"},
                {"image": 6, "material": "Weapons", "role": "normal"},
            ]
        }

    def test_paint_bake_produces_albedos_and_replaces_fallback_omissions(self) -> None:
        self._require_image_libs()
        from PIL import Image

        inv_dir = self.root / "inv_paint"
        ext_glb = self._paint_glb(inv_dir)
        inv_path = _paint_inventory(
            inv_dir,
            ext_glb,
            material_parameters=COLOUR_PARAMETERS,
            omissions={
                "material_fallback_exterior_Body": {"reason": "No genuine source albedo map.", "context": "exterior.Body"},
                "material_fallback_exterior_Weapons": {"reason": "No source material assigned.", "context": "exterior.Weapons"},
                "unbaked_skin_shader": {"reason": "raw masks", "context": "skin"},
            },
            texture_bindings=self._bindings(),
        )
        out = self.root / "donor" / "import-101"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])

        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        # The rewritten GLB digest is recorded.
        self.assertEqual(doc["exterior"]["sha256"], _sha256_file(out / "exterior.glb"))
        self.assertEqual(doc["exterior"]["bytes"], (out / "exterior.glb").stat().st_size)

        # One baked base-color per material, published as a file and in the manifest.
        by_path = {entry["path"]: entry for entry in doc["textures"].values()}
        body_bake = by_path["textures/baked/exterior/Body_albedo.png"]
        weapon_bake = by_path["textures/baked/exterior/Weapons_albedo.png"]
        self.assertEqual(body_bake["role"], "base-color")
        self.assertEqual(body_bake["material"], "Body")
        self.assertEqual(weapon_bake["role"], "base-color")
        self.assertEqual(weapon_bake["material"], "Weapons")
        for entry in (body_bake, weapon_bake):
            baked_file = out / entry["path"]
            self.assertTrue(baked_file.is_file())
            self.assertEqual(_sha256_file(baked_file), entry["sha256"])

        # Raw maps are kept with role 'other'; exactly one 'normal' per material.
        normals_body = [
            e for e in doc["textures"].values() if e["material"] == "Body" and e["role"] == "normal"
        ]
        self.assertEqual(len(normals_body), 1)
        self.assertEqual(normals_body[0]["path"], "textures/embedded/image_3.png")
        self.assertIn("WindowNormal", doc["omissions"]["baked_albedo_exterior_Body"]["reason"])
        normals_weapon = [
            e for e in doc["textures"].values() if e["material"] == "Weapons" and e["role"] == "normal"
        ]
        self.assertEqual(len(normals_weapon), 1)
        raw_kept = [e for e in doc["textures"].values() if e["material"] == "Body" and e["role"] == "other"]
        self.assertEqual({e["path"] for e in raw_kept},
                         {"textures/embedded/image_0.png", "textures/embedded/image_1.png",
                          "textures/embedded/image_2.png", "textures/embedded/image_4.png"})

        # Fallback omissions are replaced by the shader-approximation record.
        self.assertNotIn("material_fallback_exterior_Body", doc["omissions"])
        self.assertNotIn("material_fallback_exterior_Weapons", doc["omissions"])
        self.assertNotIn("unbaked_skin_shader", doc["omissions"])
        self.assertIn("baked_albedo_exterior_Body", doc["omissions"])
        self.assertIn("baked_albedo_exterior_Weapons", doc["omissions"])
        self.assertIn("baked_albedo_exterior_Body", doc["omissions"])
        self.assertIn("approximation of the MW5 shader", doc["omissions"]["baked_albedo_exterior_Body"]["reason"])

        # The GLB materials now carry a baseColorTexture and the carried parameters.
        reader = Glb(out / "exterior.glb")
        materials = {m["name"]: m for m in reader.doc["materials"]}
        self.assertIn("baseColorTexture", materials["Body"]["pbrMetallicRoughness"])
        self.assertEqual(materials["Body"]["pbrMetallicRoughness"]["baseColorFactor"], [1.0, 1.0, 1.0, 1.0])
        self.assertIn("baseColorTexture", materials["Weapons"]["pbrMetallicRoughness"])
        extras = materials["Body"]["extras"]
        self.assertEqual(
            [p["name"] for p in extras["vectorParameters"]],
            ["MetalColor", "PrimaryColor", "SecondaryColor", "TertiaryColor"],
        )
        self.assertEqual(extras["scalarParameters"][0]["name"], "WearAmount")
        self.assertEqual(extras["switchParameters"][0], {"name": "UsePaint", "value": [1.0]})

        # Red alone is the primary paint, with green the secondary, with blue the tertiary;
        # black shows the metal. Parameters are linear light, the PNG is sRGB.
        with Image.open(out / "textures/baked/exterior/Body_albedo.png") as handle:
            pixels = [handle.convert("RGB").getpixel(at) for at in ((0, 0), (1, 0), (0, 1), (1, 1))]
        self.assertEqual(pixels[0], (89, 124, 149))  # PrimaryColor 0.1/0.2/0.3
        self.assertEqual(pixels[1], (231, 89, 89))   # SecondaryColor 0.8/0.1/0.1
        self.assertEqual(pixels[2], (89, 231, 89))   # TertiaryColor 0.1/0.8/0.1
        self.assertEqual(pixels[3], (80, 80, 84))    # MetalColor 0.5/0.5/0.55 x 0.16
        with Image.open(out / "textures/baked/exterior/Weapons_albedo.png") as handle:
            weapon_pixel = handle.convert("RGB").getpixel((0, 0))
        # Weapons use their own colour parameter, not grey and not the body colour.
        self.assertEqual(weapon_pixel, (63, 63, 80))  # 0.05/0.05/0.08

    def test_paint_bake_shows_metal_kinds_worn_edges_and_dirt(self) -> None:
        self._require_image_libs()
        import numpy as np
        from donor_mw5_paint import METAL_BRIGHTNESS, _bake_albedo

        paint, metal, dirt = [0.2, 0.4, 0.6], [1.0, 1.0, 1.0], [0.05, 0.04, 0.03]

        def texel(mask, metal_id, wear):
            maps = [np.array([[value]], dtype=np.float32) for value in (mask, metal_id, wear)]
            return _bake_albedo(*maps, [paint] * 3, metal, (dirt, 0.5), (dirt, 0.0))[0, 0].tolist()

        clean = (0.0, 0.0, 0.0)
        full = (1.0, 0.0, 0.0)
        cases = [
            # MetalID tells kinds of metal apart; it must not remove the paint.
            ("painted", full, (0.0, 1.0, 0.0), clean, paint),
            ("bare", clean, (0.0, 1.0, 0.0), clean, [METAL_BRIGHTNESS[1]] * 3),
            ("camouflage", (0.5, 0.0, 0.0), full, clean, [0.1, 0.2, 0.3]),
            ("worn edge", full, full, full, [METAL_BRIGHTNESS[0]] * 3),
            ("dirty", full, full, (0.0, 1.0, 0.0), [(a + b) / 2 for a, b in zip(paint, dirt)]),
        ]
        for label, mask, metal_id, wear, expected in cases:
            with self.subTest(label):
                np.testing.assert_allclose(texel(mask, metal_id, wear), expected, atol=1e-5)

    def test_large_paint_maps_are_baked_at_half_size(self) -> None:
        self._require_image_libs()
        import io
        from PIL import Image
        from donor_mw5_paint import _decode_mask

        stream = io.BytesIO()
        Image.new("RGB", (4096, 64), (255, 0, 0)).save(stream, "PNG")
        self.assertEqual(_decode_mask(stream.getvalue(), "mask", [0]).shape, (32, 2048, 3))

    def test_material_without_masks_gets_its_own_metal_colour(self) -> None:
        inv_dir = self.root / "inv_plain_metal"
        ext_glb = inv_dir / "exterior.glb"
        _pack_paint_glb(self.root / "build_plain", ext_glb, PAINT_MASKS,
                        {"Body": BODY_PARAMS, "Weapons": [("Aux Color", 5, "other")]})
        params = {"exterior": {"Weapons": {
            "vector": [{"name": "Anodized Color", "value": [0.4, 0.1, 0.0, 1.0]},
                       {"name": "Black Metal Color", "value": [0.2, 0.2, 0.2, 1.0]}],
            "scalar": [], "switch": []}}}
        inv_path = _paint_inventory(inv_dir, ext_glb, material_parameters=params)
        out = self.root / "donor" / "import-107"
        self.assertTrue(import_donor_mw5(inv_path, out)["ok"])
        weapons = next(m for m in Glb(out / "exterior.glb").doc["materials"] if m["name"] == "Weapons")
        self.assertEqual(weapons["pbrMetallicRoughness"]["baseColorFactor"], [0.2, 0.2, 0.2, 1.0])
        self.assertNotIn("baseColorTexture", weapons["pbrMetallicRoughness"])
        report = json.loads((out / "donor-import.json").read_text(encoding="utf-8"))["omissions"]
        self.assertIn("plain_colour_exterior_Weapons", report)
        self.assertIn("Black Metal Color", report["plain_colour_exterior_Weapons"]["reason"])

    def test_paint_missing_colour_parameter_reported_by_name_and_not_invented(self) -> None:
        self._require_image_libs()
        inv_dir = self.root / "inv_missing"
        ext_glb = self._paint_glb(inv_dir)
        params = {
            "exterior": {
                "Body": {"vector": [], "scalar": [{"name": "WearAmount", "value": [0.5]}], "switch": []},
            }
        }
        inv_path = _paint_inventory(
            inv_dir,
            ext_glb,
            material_parameters=params,
            omissions={"material_fallback_exterior_Body": {"reason": "No genuine source albedo map.", "context": "exterior.Body"}},
            texture_bindings=self._bindings(),
        )
        out = self.root / "donor" / "import-103"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        # No albedo baked, the fallback omission stays, and the missing parameter
        # is reported by name (paint mask parameter + material).
        self.assertIn("material_fallback_exterior_Body", doc["omissions"])
        reason = " ".join(entry["reason"] for entry in doc["omissions"].values()
                          if entry.get("context") == "exterior.Body")
        for missing in ("PaintColorPrimary", "PaintColorSecondary", "PaintColorTertiary"):
            self.assertIn(missing, reason)
        self.assertIn("RGBPaintMask", reason)
        self.assertNotIn("Used:", reason)
        self.assertNotIn("baked_albedo_exterior_Body", doc["omissions"])
        baked_paths = [e["path"] for e in doc["textures"].values() if e["role"] == "base-color"]
        self.assertEqual(baked_paths, [])
        reader = Glb(out / "exterior.glb")
        body = next(m for m in reader.doc["materials"] if m["name"] == "Body")
        self.assertNotIn("baseColorTexture", body["pbrMetallicRoughness"])

    def test_paint_metal_id_without_metal_colour_reports_and_skips(self) -> None:
        inv_dir = self.root / "inv_metal_missing"
        ext_glb = self._paint_glb(inv_dir)
        params = {
            "exterior": {
                "Body": {
                    "vector": [{"name": f"{word}Color", "value": [0.1, 0.2, 0.3, 1.0]}
                               for word in ("Primary", "Secondary", "Tertiary")],
                    "scalar": [],
                    "switch": [],
                }
            }
        }
        inv_path = _paint_inventory(
            inv_dir, ext_glb, material_parameters=params, texture_bindings=self._bindings()
        )
        out = self.root / "donor" / "import-104"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        self.assertIn("missing_parameter_exterior_Body", doc["omissions"])
        self.assertIn("MetalID", doc["omissions"]["missing_parameter_exterior_Body"]["reason"])
        self.assertEqual(
            [e["path"] for e in doc["textures"].values() if e["role"] == "base-color"], []
        )

    def test_paint_glass_material_is_not_baked(self) -> None:
        inv_dir = self.root / "inv_glass"
        ext_glb = inv_dir / "exterior.glb"
        masks = dict(PAINT_MASKS)
        masks["glass_mask.png"] = _make_png(2, 2, [(255, 0, 0)] * 4)
        _pack_paint_glb(
            self.root / "build_glass",
            ext_glb,
            masks,
            {"Body": BODY_PARAMS, "Weapons": [("RGBPaintMask", 7, "other")]},
        )
        # Rename the second material to a glass slot.
        doc = json.loads((self.root / "build_glass" / "paint.gltf").read_text(encoding="utf-8"))
        doc["materials"][1]["name"] = "Glass"
        doc["materials"][1]["extras"]["slotName"] = "Window"
        (self.root / "build_glass" / "paint.gltf").write_text(json.dumps(doc))
        ext_glb.write_bytes(_pack_gltf_to_glb(self.root / "build_glass" / "paint.gltf", Budget()))
        params = {
            "exterior": {
                "Body": COLOUR_PARAMETERS["exterior"]["Body"],
                "Glass": {"vector": [{"name": "PrimaryColor", "value": [0.9, 0.95, 1.0, 1.0]}],
                          "scalar": [], "switch": []},
            }
        }
        bindings = {
            "exterior": [
                {"image": 0, "material": "Body", "role": "other"},
                {"image": 3, "material": "Body", "role": "normal"},
                {"image": 7, "material": "Glass", "role": "other"},
            ]
        }
        inv_path = _paint_inventory(
            inv_dir, ext_glb, material_parameters=params, texture_bindings=bindings
        )
        out = self.root / "donor" / "import-105"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        self.assertIn("glass_material_exterior_Glass", doc["omissions"])
        self.assertIn("glass stays glass", doc["omissions"]["glass_material_exterior_Glass"]["reason"])
        baked = {e["material"] for e in doc["textures"].values() if e["role"] == "base-color"}
        self.assertEqual(baked, {"Body"})
        reader = Glb(out / "exterior.glb")
        glass = next(m for m in reader.doc["materials"] if m["name"] == "Glass")
        self.assertNotIn("baseColorTexture", glass["pbrMetallicRoughness"])

    def test_material_parameters_are_bounded_and_schema_checked(self) -> None:
        inv_dir = self.root / "inv_schema"
        ext_glb = self._paint_glb(inv_dir)
        base_params = COLOUR_PARAMETERS
        cases: list[tuple[str, Any, str]] = [
            ("unknown_material", {"exterior": {"NoSuchMat": {"vector": [], "scalar": [], "switch": []}}},
             "unknown material 'NoSuchMat'"),
            ("unknown_scene", {"sidecar": {}}, "Unknown scene key"),
            ("missing_kind", {"exterior": {"Body": {"vector": [], "scalar": []}}}, "required fields"),
            ("bad_arity", {"exterior": {"Body": {"vector": [{"name": "C", "value": [1, 2, 3]}],
                                                  "scalar": [], "switch": []}}},
             "exactly 4"),
            ("bad_switch", {"exterior": {"Body": {"vector": [], "scalar": [],
                                                   "switch": [{"name": "S", "value": [2]}]}}},
             "0 or 1"),
            ("oversized_value", {"exterior": {"Body": {"vector": [], "scalar": [{"name": "S", "value": [1e30]}],
                                                       "switch": []}}},
             "exceeds"),
            ("bad_name", {"exterior": {"Body": {"vector": [{"name": "bad\nname", "value": [0, 0, 0, 1]}],
                                                "scalar": [], "switch": []}}},
             "Invalid material parameter name"),
            ("case_collision", {"exterior": {"Body": {
                "vector": [{"name": "Color", "value": [0, 0, 0, 1]}, {"name": "color", "value": [1, 1, 1, 1]}],
                "scalar": [], "switch": []}}},
             "Case collision"),
            ("too_many", {"exterior": {"Body": {
                "vector": [], "scalar": [{"name": f"S{i}", "value": [0]} for i in range(129)], "switch": []}}},
             "exceeds limit"),
        ]
        for label, params, pattern in cases:
            with self.subTest(case=label):
                inv_path = _paint_inventory(inv_dir, ext_glb, material_parameters=params)
                out = self.root / f"out_schema_{label}"
                with self.assertRaisesRegex(DonorFileImportError, pattern):
                    import_donor_mw5(inv_path, out)
                self.assertFalse(out.exists())

        # Cockpit parameters without a cockpit GLB refuse.
        inv_path = _paint_inventory(
            inv_dir, ext_glb, material_parameters={"cockpit": {"Panel": {"vector": [], "scalar": [], "switch": []}}}
        )
        with self.assertRaisesRegex(DonorFileImportError, "without a cockpit GLB"):
            import_donor_mw5(inv_path, self.root / "out_schema_cockpit")

        # GLB extras disagreeing with the inventory refuse.
        disagreeing = self.root / "inv_disagree"
        ext_glb2 = disagreeing / "exterior.glb"
        _pack_paint_glb(self.root / "build_disagree", ext_glb2, PAINT_MASKS,
                        {"Body": BODY_PARAMS, "Weapons": WEAPON_PARAMS})
        # Rewrite the GLB's Body extras vectorParameters to a different value.
        raw = ext_glb2.read_bytes()
        json_len = struct.unpack_from("<I", raw, 12)[0]
        doc = json.loads(raw[20 : 20 + json_len])
        body = next(m for m in doc["materials"] if m["name"] == "Body")
        body["extras"]["vectorParameters"] = [{"name": "PrimaryColor", "value": [9.0, 9.0, 9.0, 9.0]}]
        json_bytes = json.dumps(doc, separators=(",", ":")).encode("utf-8")
        json_bytes += b" " * ((4 - len(json_bytes) % 4) % 4)
        bin_chunk = raw[20 + json_len + 8 :]
        total = 12 + 8 + len(json_bytes) + 8 + len(bin_chunk)
        ext_glb2.write_bytes(
            struct.pack("<4sII", b"glTF", 2, total)
            + struct.pack("<II", len(json_bytes), 0x4E4F534A)
            + json_bytes
            + struct.pack("<II", len(bin_chunk), 0x004E4942)
            + bin_chunk
        )
        inv_path = _paint_inventory(
            disagreeing, ext_glb2, material_parameters=base_params, texture_bindings=self._bindings()
        )
        with self.assertRaisesRegex(DonorFileImportError, "disagree with the inventory"):
            import_donor_mw5(inv_path, self.root / "out_disagree")

    def test_paint_without_parameters_keeps_normalized_glb_bytes(self) -> None:
        # No material_parameters and no masks: the import must not rewrite the
        # P03-normalized GLB just to add empty extras.
        inv_dir = self.root / "inv_plain"
        ext_glb = inv_dir / "exterior.glb"
        _pack_fixture_to_glb("rigid.gltf", ext_glb)
        inv_path = inv_dir / "inventory.json"
        inv_path.write_text(json.dumps(_base_inventory("exterior.glb", ext_glb)), encoding="utf-8")
        out = self.root / "donor" / "import-106"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        # Byte-identical to a plain P03 file import of the same GLB.
        ref_out = self.root / "ref" / "import-106"
        import_donor_file(ext_glb, ref_out)
        self.assertEqual((out / "exterior.glb").read_bytes(), (ref_out / "exterior.glb").read_bytes())
        self.assertEqual(doc["exterior"]["sha256"], _sha256_file(out / "exterior.glb"))
        self.assertNotIn("mw5_shader_approximation_exterior", doc["omissions"])


def _pack_scene_glb(
    work_dir: Path,
    dest_glb: Path,
    masks: dict[str, bytes],
    materials: list[dict[str, Any]],
) -> None:
    """Author a GLB shaped like the C# extractor's output.

    Each `materials` entry: {"name", "slot" (optional), "textures": [(parameter,
    image_index, role)], "base_color_image" (optional, binds a baseColorTexture)}.
    rigid.gltf's two meshes use material indices 0 and 1.
    """
    work_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(FIXTURES / "rigid.bin", work_dir / "rigid.bin")
    images = []
    for file_name, blob in masks.items():
        (work_dir / file_name).write_bytes(blob)
        images.append({"uri": file_name})
    doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
    doc["images"] = images
    doc["textures"] = []
    doc["materials"] = []
    for spec in materials:
        pbr: dict[str, Any] = {
            "baseColorFactor": [0.65, 0.65, 0.65, 1.0],
            "metallicFactor": 0.0,
            "roughnessFactor": 0.7,
        }
        if spec.get("base_color_image") is not None:
            doc["textures"].append({"source": spec["base_color_image"]})
            pbr["baseColorTexture"] = {"index": len(doc["textures"]) - 1}
            pbr["baseColorFactor"] = [1.0, 1.0, 1.0, 1.0]
        material: dict[str, Any] = {
            "name": spec["name"],
            "pbrMetallicRoughness": pbr,
            "extras": {
                "slotName": spec.get("slot", spec["name"]),
                "textureParameters": [
                    {"parameter": parameter, "image": image, "role": role}
                    for parameter, image, role in spec.get("textures", [])
                ],
            },
        }
        doc["materials"].append(material)
        for parameter, image, role in spec.get("textures", []):
            if role == "normal":
                doc["textures"].append({"source": image})
                material["normalTexture"] = {"index": len(doc["textures"]) - 1}
                break
    gltf_path = work_dir / "scene.gltf"
    gltf_path.write_text(json.dumps(doc), encoding="utf-8")
    dest_glb.parent.mkdir(parents=True, exist_ok=True)
    dest_glb.write_bytes(_pack_gltf_to_glb(gltf_path, Budget()))


def _body_colour_entry(extra_vectors: list[dict[str, Any]] | None = None) -> dict[str, Any]:
    """The Body colour entry from COLOUR_PARAMETERS, optionally with extra vectors."""
    entry = json.loads(json.dumps(COLOUR_PARAMETERS["exterior"]["Body"]))
    if extra_vectors:
        entry["vector"].extend(extra_vectors)
    return entry


class DonorMw5ReviewTests(unittest.TestCase):
    """Faults the two #1410 reviews found in the paint import."""

    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    @staticmethod
    def _require_image_libs() -> None:
        try:
            import numpy  # noqa: F401
            from PIL import Image  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("NumPy/Pillow not installed")

    def _write_inventory(self, inv_dir: Path, payload: dict[str, Any]) -> Path:
        inv_dir.mkdir(parents=True, exist_ok=True)
        inv_path = inv_dir / "inventory.json"
        inv_path.write_text(json.dumps(payload, indent=2), encoding="utf-8")
        return inv_path

    def _paint_glb(self, inv_dir: Path, masks: dict[str, bytes] | None = None) -> Path:
        ext_glb = inv_dir / "exterior.glb"
        _pack_paint_glb(
            self.root / ("build_" + inv_dir.name),
            ext_glb,
            masks if masks is not None else PAINT_MASKS,
            {"Body": BODY_PARAMS, "Weapons": WEAPON_PARAMS},
        )
        return ext_glb

    def _read_omissions(self, result: dict[str, Any]) -> dict[str, Any]:
        return json.loads(Path(result["import"]).read_text(encoding="utf-8"))["omissions"]

    def test_bake_budgets_count_for_the_whole_bake_and_each_addition(self) -> None:
        # Review fault 1: the decode budget restarted per material and the GLB
        # budget was checked only after every PNG was appended.
        self._require_image_libs()
        import donor_mw5_paint

        inv_dir = self.root / "inv_budget"
        ext_glb = self._paint_glb(inv_dir)
        inv_path = _paint_inventory(
            inv_dir, ext_glb, material_parameters=COLOUR_PARAMETERS, texture_bindings=None
        )
        # Body decodes mask+metal+wear = 12 pixels, Weapons 4 more. A per-material
        # budget would pass both (12 <= 13 and 4 <= 13); the whole-bake budget
        # refuses the second material (16 > 13) and names the limit.
        out = self.root / "donor" / "import-201"
        with mock.patch.object(donor_mw5_paint, "MAX_DECODE_PIXELS", 13):
            with self.assertRaisesRegex(DonorFileImportError, "whole bake"):
                import_donor_mw5(inv_path, out)
        self.assertFalse(out.exists())
        # The GLB budget is checked before each baked PNG is appended, not only at
        # the end of the bake.
        out2 = self.root / "donor" / "import-202"
        with mock.patch.object(donor_mw5_paint, "MAX_GLB_BYTES", 1024):
            with self.assertRaisesRegex(DonorFileImportError, "Appending the baked albedo"):
                import_donor_mw5(inv_path, out2)
        self.assertFalse(out2.exists())

    def test_ambiguous_maps_keep_fallback_and_exact_known_name_wins(self) -> None:
        # Review fault 3 (maps): several maps for one purpose must not silently
        # take the first in file order.
        self._require_image_libs()
        masks = dict(PAINT_MASKS)
        masks["paint2.png"] = _make_png(2, 2, [(10, 20, 30)] * 4)
        image_index = {name: index for index, name in enumerate(masks)}

        # Two paint-mask maps, neither the exact known "RGBPaintMask": refuse the
        # bake and name every competitor.
        body_params = [
            ("PaintRGBMask", image_index["paint_mask.png"], "other"),
            ("RGBPaintMask2", image_index["paint2.png"], "other"),
            ("MetalID", image_index["metal_id.png"], "other"),
            ("ScratchDirtGrime", image_index["wear.png"], "other"),
            ("NormalMap", image_index["normal.png"], "normal"),
        ]
        inv_dir = self.root / "inv_ambiguous_map"
        ext_glb = inv_dir / "exterior.glb"
        _pack_paint_glb(self.root / "build_amb_map", ext_glb, masks,
                        {"Body": body_params, "Weapons": WEAPON_PARAMS})
        inv_path = _paint_inventory(inv_dir, ext_glb, material_parameters=COLOUR_PARAMETERS)
        out = self.root / "donor" / "import-210"
        self.assertTrue(import_donor_mw5(inv_path, out)["ok"])
        doc = json.loads(Path(out / "donor-import.json").read_text(encoding="utf-8"))
        self.assertIn("ambiguous_map_exterior_Body", doc["omissions"])
        reason = doc["omissions"]["ambiguous_map_exterior_Body"]["reason"]
        self.assertIn("PaintRGBMask", reason)
        self.assertIn("RGBPaintMask2", reason)
        self.assertNotIn("baked_albedo_exterior_Body", doc["omissions"])
        self.assertIn("baked_albedo_exterior_Weapons", doc["omissions"])
        materials = {m["name"]: m for m in Glb(out / "exterior.glb").doc["materials"]}
        self.assertNotIn("baseColorTexture", materials["Body"]["pbrMetallicRoughness"])
        self.assertIn("baseColorTexture", materials["Weapons"]["pbrMetallicRoughness"])

        # The exact known name "RGBPaintMask" wins even when listed second.
        exact_params = [
            ("RGBPaintMask2", image_index["paint2.png"], "other"),
            ("RGBPaintMask", image_index["paint_mask.png"], "other"),
            ("MetalID", image_index["metal_id.png"], "other"),
            ("ScratchDirtGrime", image_index["wear.png"], "other"),
            ("NormalMap", image_index["normal.png"], "normal"),
        ]
        inv_dir2 = self.root / "inv_exact_map"
        ext_glb2 = inv_dir2 / "exterior.glb"
        _pack_paint_glb(self.root / "build_exact_map", ext_glb2, masks,
                        {"Body": exact_params, "Weapons": WEAPON_PARAMS})
        inv_path2 = _paint_inventory(inv_dir2, ext_glb2, material_parameters=COLOUR_PARAMETERS)
        out2 = self.root / "donor" / "import-211"
        self.assertTrue(import_donor_mw5(inv_path2, out2)["ok"])
        materials2 = {m["name"]: m for m in Glb(out2 / "exterior.glb").doc["materials"]}
        from_parameters = materials2["Body"]["extras"]["bakedAlbedo"]["fromParameters"]
        self.assertIn("RGBPaintMask", from_parameters)
        self.assertNotIn("RGBPaintMask2", from_parameters)

    def test_ambiguous_colours_keep_fallback_and_exact_known_name_wins(self) -> None:
        # Review fault 3 (colours): several colour parameters for one purpose.
        self._require_image_libs()
        inv_dir = self.root / "inv_ambiguous_colour"
        ext_glb = self._paint_glb(inv_dir)
        params = {"exterior": {
            "Body": _body_colour_entry([
                {"name": "APrimaryColor", "value": [0.9, 0.9, 0.9, 1.0]},
            ]),
            "Weapons": COLOUR_PARAMETERS["exterior"]["Weapons"],
        }}
        inv_path = _paint_inventory(inv_dir, ext_glb, material_parameters=params)
        out = self.root / "donor" / "import-212"
        self.assertTrue(import_donor_mw5(inv_path, out)["ok"])
        doc = json.loads(Path(out / "donor-import.json").read_text(encoding="utf-8"))
        # "PrimaryColor" and "APrimaryColor" both match "primary" and neither is
        # the exact known "PaintColorPrimary": no bake, both names reported.
        self.assertIn("missing_parameter_exterior_Body", doc["omissions"])
        reason = doc["omissions"]["missing_parameter_exterior_Body"]["reason"]
        self.assertIn("PrimaryColor", reason)
        self.assertIn("APrimaryColor", reason)
        self.assertNotIn("baked_albedo_exterior_Body", doc["omissions"])
        materials = {m["name"]: m for m in Glb(out / "exterior.glb").doc["materials"]}
        self.assertNotIn("baseColorTexture", materials["Body"]["pbrMetallicRoughness"])

        # The exact known "PaintColorPrimary" wins over the alphabetically first.
        inv_dir2 = self.root / "inv_exact_colour"
        ext_glb2 = self._paint_glb(inv_dir2)
        params2 = {"exterior": {
            "Body": _body_colour_entry([
                {"name": "APrimaryColor", "value": [0.9, 0.9, 0.9, 1.0]},
                {"name": "PaintColorPrimary", "value": [0.1, 0.2, 0.3, 1.0]},
            ]),
            "Weapons": COLOUR_PARAMETERS["exterior"]["Weapons"],
        }}
        inv_path2 = _paint_inventory(inv_dir2, ext_glb2, material_parameters=params2)
        out2 = self.root / "donor" / "import-213"
        self.assertTrue(import_donor_mw5(inv_path2, out2)["ok"])
        materials2 = {m["name"]: m for m in Glb(out2 / "exterior.glb").doc["materials"]}
        from_parameters = materials2["Body"]["extras"]["bakedAlbedo"]["fromParameters"]
        self.assertIn("PaintColorPrimary", from_parameters)
        self.assertNotIn("APrimaryColor", from_parameters)

    def test_the_names_real_mw5_mechs_use_win_over_similar_ones(self) -> None:
        # Names read from the Bushwacker, Champion and Nova. "Black Metal Color" sits in
        # the same materials as the metal tint and must not make it ambiguous.
        import donor_mw5_paint

        wear = "(R)Scratch(R)(G)Dirt(G)(B)Grime(B)"
        entry, _ = donor_mw5_paint._resolve_map([("WearMask", 1), (wear, 2)], "wear")
        self.assertEqual(entry, (wear, 2))
        vectors = {
            "Black Metal Color": [0.0, 0.0, 0.0, 1.0],
            "MetalColorMultiplier": [0.5, 0.6, 0.7, 1.0],
            "Grime Colour": [0.9, 0.9, 0.9, 1.0],
            "GrimeColor": [0.1, 0.1, 0.1, 1.0],
        }
        for word, expected in (("metal", "MetalColorMultiplier"), ("grime", "GrimeColor")):
            with self.subTest(word=word):
                self.assertEqual(
                    donor_mw5_paint._find_colour({"vector": vectors}, word)[0], expected
                )

    def test_missing_dirt_grime_colour_and_strength_are_reported_by_name(self) -> None:
        # Review fault 4: a missing DirtColor/GrimeColor silently switched the
        # layer off and a missing strength silently counted as 1.0.
        self._require_image_libs()
        inv_dir = self.root / "inv_layers"
        masks = dict(PAINT_MASKS)
        masks["wear.png"] = _make_png(2, 2, [(0, 128, 128)] * 4)
        ext_glb = self._paint_glb(inv_dir, masks)
        body = _body_colour_entry([{"name": "DirtColor", "value": [0.05, 0.04, 0.03, 1.0]}])
        body["scalar"] = []  # no DirtStrength, no GrimeStrength
        params = {"exterior": {"Body": body, "Weapons": COLOUR_PARAMETERS["exterior"]["Weapons"]}}
        inv_path = _paint_inventory(inv_dir, ext_glb, material_parameters=params)
        out = self.root / "donor" / "import-214"
        self.assertTrue(import_donor_mw5(inv_path, out)["ok"])
        doc = json.loads(Path(out / "donor-import.json").read_text(encoding="utf-8"))
        # The bake still happens (the dirt layer runs at strength 1.0)...
        self.assertIn("baked_albedo_exterior_Body", doc["omissions"])
        # ...but the missing strength is reported by name and counts as 1.0...
        self.assertIn("baked_albedo_exterior_Body", doc["omissions"])
        strength_reason = doc["omissions"]["baked_albedo_exterior_Body"]["reason"]
        self.assertIn("DirtStrength", strength_reason)
        self.assertIn("1.0", strength_reason)
        # ...and the missing GrimeColor is reported by name as layer-off.
        self.assertIn("baked_albedo_exterior_Body", doc["omissions"])
        grime_reason = doc["omissions"]["baked_albedo_exterior_Body"]["reason"]
        self.assertIn("GrimeColor", grime_reason)
        self.assertIn("switched off", grime_reason)

    def test_metal_map_without_paint_mask_is_reported(self) -> None:
        # Review fault 5: a MetalID map with no paint mask baked bare metal
        # without a word about the missing mask.
        self._require_image_libs()
        inv_dir = self.root / "inv_metal_only"
        ext_glb = inv_dir / "exterior.glb"
        body_params = [
            ("MetalID", PAINT_IMAGE_INDEX["metal_id.png"], "other"),
            ("NormalMap", PAINT_IMAGE_INDEX["normal.png"], "normal"),
        ]
        _pack_paint_glb(self.root / "build_metal_only", ext_glb, PAINT_MASKS,
                        {"Body": body_params, "Weapons": WEAPON_PARAMS})
        params = {"exterior": {
            "Body": {
                "vector": [
                    {"name": "PrimaryColor", "value": [0.1, 0.2, 0.3, 1.0]},
                    {"name": "MetalColor", "value": [0.5, 0.5, 0.55, 1.0]},
                ],
                "scalar": [],
                "switch": [],
            },
            "Weapons": COLOUR_PARAMETERS["exterior"]["Weapons"],
        }}
        inv_path = _paint_inventory(inv_dir, ext_glb, material_parameters=params)
        out = self.root / "donor" / "import-215"
        self.assertTrue(import_donor_mw5(inv_path, out)["ok"])
        doc = json.loads(Path(out / "donor-import.json").read_text(encoding="utf-8"))
        self.assertIn("baked_albedo_exterior_Body", doc["omissions"])
        self.assertIn("baked_albedo_exterior_Body", doc["omissions"])
        reason = doc["omissions"]["baked_albedo_exterior_Body"]["reason"]
        self.assertIn("MetalID", reason)
        self.assertIn("no paint mask", reason)

    def test_report_keys_are_scene_qualified(self) -> None:
        # Review fault 8: the cockpit's "Body" report entry overwrote the
        # exterior's because keys lacked the scene.
        self._require_image_libs()
        inv_dir = self.root / "inv_scenes"
        ext_glb = inv_dir / "exterior.glb"
        cockpit_glb = inv_dir / "cockpit.glb"
        _pack_paint_glb(self.root / "build_scene_ext", ext_glb, PAINT_MASKS,
                        {"Body": BODY_PARAMS, "Weapons": WEAPON_PARAMS})
        _pack_paint_glb(self.root / "build_scene_cockpit", cockpit_glb, PAINT_MASKS,
                        {"Body": BODY_PARAMS, "Weapons": WEAPON_PARAMS})
        payload = _base_inventory(
            "exterior.glb", ext_glb, cockpit_rel="cockpit.glb", cockpit_path=cockpit_glb
        )
        body_entry = COLOUR_PARAMETERS["exterior"]["Body"]
        weapons_entry = COLOUR_PARAMETERS["exterior"]["Weapons"]
        payload["material_parameters"] = {
            "exterior": {"Body": body_entry, "Weapons": weapons_entry},
            "cockpit": {"Body": body_entry, "Weapons": weapons_entry},
        }
        inv_path = self._write_inventory(inv_dir, payload)
        out = self.root / "donor" / "import-216"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        omissions = self._read_omissions(result)
        self.assertIn("baked_albedo_exterior_Body", omissions)
        self.assertIn("baked_albedo_cockpit_Body", omissions)
        self.assertIn("baked_albedo_exterior_Weapons", omissions)
        self.assertIn("baked_albedo_cockpit_Weapons", omissions)
        by_path = {entry["path"] for entry in json.loads(
            Path(result["import"]).read_text(encoding="utf-8"))["textures"].values()}
        self.assertIn("textures/baked/exterior/Body_albedo.png", by_path)
        self.assertIn("textures/baked/cockpit/Body_albedo.png", by_path)

    def test_every_material_gets_a_report_entry(self) -> None:
        # Review fault 9: kept albedos and materials with nothing paint-like had
        # no entry at all.
        self._require_image_libs()
        masks = {"paint_mask.png": PAINT_MASKS["paint_mask.png"],
                 "albedo.png": _make_png(2, 2, [(200, 10, 10)] * 4)}
        inv_dir = self.root / "inv_report_entries"
        ext_glb = inv_dir / "exterior.glb"
        _pack_scene_glb(self.root / "build_entries", ext_glb, masks, [
            {"name": "Body", "textures": [("RGBPaintMask", 0, "other")]},
            {"name": "Weapons", "base_color_image": 1},
        ])
        inv_path = _paint_inventory(
            inv_dir, ext_glb, material_parameters={"exterior": {"Body": COLOUR_PARAMETERS["exterior"]["Body"]}}
        )
        out = self.root / "donor" / "import-217"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        omissions = self._read_omissions(result)
        self.assertIn("baked_albedo_exterior_Body", omissions)
        self.assertIn("kept_albedo_exterior_Weapons", omissions)

        # Glass and a material with nothing paint-like also get entries.
        inv_dir2 = self.root / "inv_report_entries2"
        ext_glb2 = inv_dir2 / "exterior.glb"
        _pack_scene_glb(self.root / "build_entries2", ext_glb2, masks, [
            {"name": "Body", "textures": []},
            {"name": "GlassCanopy", "slot": "Window", "textures": []},
        ])
        inv_path2 = _paint_inventory(inv_dir2, ext_glb2, material_parameters={})
        out2 = self.root / "donor" / "import-218"
        result2 = import_donor_mw5(inv_path2, out2)
        self.assertTrue(result2["ok"])
        omissions2 = self._read_omissions(result2)
        self.assertIn("glass_material_exterior_GlassCanopy", omissions2)
        self.assertIn("no_paint_source_exterior_Body", omissions2)

    def test_report_keys_and_texts_stay_within_schema_bounds(self) -> None:
        # Review fault 10: a material name longer than 128 characters (or with
        # characters the schema refuses) must not leak into a report key.
        self._require_image_libs()
        import donor_mw5_paint

        long_name = "Body " + "x" * 200
        masks = {"paint_mask.png": PAINT_MASKS["paint_mask.png"]}
        inv_dir = self.root / "inv_long_name"
        ext_glb = inv_dir / "exterior.glb"
        _pack_scene_glb(self.root / "build_long", ext_glb, masks, [
            {"name": long_name, "textures": [("RGBPaintMask", 0, "other")]},
            {"name": "Weapons", "textures": []},
        ])
        inv_path = _paint_inventory(inv_dir, ext_glb, material_parameters={})
        out = self.root / "donor" / "import-219"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        for key, entry in doc["omissions"].items():
            self.assertLessEqual(len(key), 128)
            self.assertIsNotNone(donor_mw5_paint.STABLE_ID_RE.fullmatch(key), key)
            for text in (entry["reason"], entry["context"]):
                self.assertLessEqual(len(text), 1024)
                self.assertFalse(any(ord(ch) < 32 for ch in text))
        # The long-named material was reported (missing colour), under a safe key.
        self.assertTrue(any(key.startswith("missing_parameter_exterior_") for key in doc["omissions"]))

    def test_colour_map_pattern_rejects_mask_wear_and_paint_names(self) -> None:
        # Review fault 11: any name starting with "color" was taken as a finished
        # colour map, including wear maps like "ColorGrime".
        self._require_image_libs()
        masks = {
            "grime.png": PAINT_MASKS["wear.png"],
            "colormap.png": _make_png(2, 2, [(30, 200, 90)] * 4),
        }
        inv_dir = self.root / "inv_colour_pattern"
        ext_glb = inv_dir / "exterior.glb"
        _pack_scene_glb(self.root / "build_pattern", ext_glb, masks, [
            {"name": "Body", "textures": [("ColorGrime", 0, "other")]},
            {"name": "Weapons", "textures": [("ColorAlphaMetallic", 1, "other")]},
        ])
        inv_path = _paint_inventory(inv_dir, ext_glb, material_parameters={})
        out = self.root / "donor" / "import-220"
        result = import_donor_mw5(inv_path, out)
        self.assertTrue(result["ok"])
        doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        materials = {m["name"]: m for m in Glb(out / "exterior.glb").doc["materials"]}
        # "ColorGrime" is a wear map, not a colour map: no bake, reported as wear-only.
        self.assertNotIn("baseColorTexture", materials["Body"]["pbrMetallicRoughness"])
        self.assertIn("missing_parameter_exterior_Body", doc["omissions"])
        # "ColorAlphaMetallic" is a genuine finished colour map and is kept.
        self.assertIn("baseColorTexture", materials["Weapons"]["pbrMetallicRoughness"])
        self.assertIn("baked_albedo_exterior_Weapons", doc["omissions"])
        self.assertIn("ColorAlphaMetallic", doc["omissions"]["baked_albedo_exterior_Weapons"]["reason"])

    def test_glb_image_and_buffer_indices_are_checked(self) -> None:
        # Review fault 12: image/bufferView indices were used without a check.
        import donor_mw5_paint

        doc = {"images": [{"bufferView": 5}], "bufferViews": [{"byteOffset": 0, "byteLength": 4}]}
        with self.assertRaisesRegex(DonorFileImportError, "bufferView"):
            donor_mw5_paint._image_blob(doc, bytearray(b"\x00" * 16), 0, "paint.x")
        with self.assertRaisesRegex(DonorFileImportError, "Invalid image index"):
            donor_mw5_paint._image_blob(doc, bytearray(b"\x00" * 16), 9, "paint.x")
        doc2 = {"images": [{"bufferView": 0}], "bufferViews": [{"byteOffset": 0, "byteLength": 100}]}
        with self.assertRaisesRegex(DonorFileImportError, "out of bounds"):
            donor_mw5_paint._image_blob(doc2, bytearray(b"\x00" * 16), 0, "paint.x")
        doc3 = {"images": [{"bufferView": "0"}], "bufferViews": [{"byteLength": 4}]}
        with self.assertRaisesRegex(DonorFileImportError, "bufferView"):
            donor_mw5_paint._image_blob(doc3, bytearray(b"\x00" * 16), 0, "paint.x")
        # _write_glb_chunks refuses a GLB with no buffer 0 entry to rewrite.
        with self.assertRaisesRegex(DonorFileImportError, "buffer 0"):
            donor_mw5_paint._write_glb_chunks(
                self.root / "bad.glb", {"asset": {"version": "2.0"}}, bytearray(b"\x00" * 4)
            )

    def test_bake_time_refusal_removes_staging_and_publishes_nothing(self) -> None:
        # Review fault 14 companion: the unknown-material check runs during the
        # bake (after staging); a refusal there must remove the staging folder.
        inv_dir = self.root / "inv_stage"
        ext_glb = self._paint_glb(inv_dir)
        inv_path = _paint_inventory(
            inv_dir,
            ext_glb,
            material_parameters={"exterior": {"NoSuchMat": {"vector": [], "scalar": [], "switch": []}}},
        )
        out = self.root / "out_stage"
        with self.assertRaisesRegex(DonorFileImportError, "unknown material 'NoSuchMat'"):
            import_donor_mw5(inv_path, out)
        self.assertFalse(out.exists())
        self.assertEqual(list(self.root.glob(".donor-mw5-staging-*")), [])


class DonorMw5OutcomeTests(unittest.TestCase):
    """Path selection, bounded work and truthful per-material outcomes."""

    def setUp(self) -> None:
        DonorMw5PaintTests._require_image_libs()
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def scene(self, maps=None, vectors=None, mask=None, wear=None):
        import donor_mw5_paint as paint

        path = self.root / "exterior.glb"
        masks = dict(PAINT_MASKS)
        if mask is not None:
            masks["paint_mask.png"] = mask
        if wear is not None:
            masks["wear.png"] = wear
        _pack_paint_glb(self.root / "source", path, masks,
                        {"Body": maps if maps is not None else BODY_PARAMS})
        raw = {"vector": vectors if vectors is not None else COLOUR_PARAMETERS["exterior"]["Body"]["vector"],
               "scalar": [], "switch": []}
        params = paint.validate_material_parameters({"exterior": {"Body": raw}})["exterior"]
        return path, params

    def bake(self, path, params, **kwargs):
        import donor_mw5_paint as paint

        omissions = kwargs.pop("omissions", {})
        result = paint.apply_paint_to_scene(path, self.root, params, {}, omissions,
                                           scene_label="exterior", **kwargs)
        return result, omissions

    def body_text(self, omissions):
        return " ".join(entry["reason"] for entry in omissions.values()
                        if entry["context"] == "exterior.Body")

    def test_unused_colour_maps_do_not_cancel_paint(self):
        path, params = self.scene(BODY_PARAMS + [("ColorDetail", 0, "other"), ("ColorOverlay", 1, "other")])
        result, omissions = self.bake(path, params)
        self.assertIn("Body", result["baked"])
        self.assertIn("ColorDetail", self.body_text(omissions))
        self.assertIn("ColorOverlay", self.body_text(omissions))

    def test_finished_colour_map_ignores_ambiguous_masks_and_wear(self):
        path, params = self.scene([("ColorAlphaMetallic", 0, "other"),
                                   ("ScratchMap", 1, "other"), ("DirtMap", 2, "other"),
                                   ("MetalMaskA", 1, "other"), ("MetalMaskB", 2, "other")])
        result, omissions = self.bake(path, params)
        self.assertIn("Body", result["baked"])
        self.assertIn("ScratchMap", self.body_text(omissions))
        self.assertNotIn("DirtStrength", self.body_text(omissions))

    def test_unused_secondary_and_wear_colours_do_not_cancel_paint(self):
        vectors = [{"name": name, "value": [0.2, 0.3, 0.4, 1.0]} for name in
                   ("PaintColorPrimary", "SecondaryColorA", "SecondaryColorB", "GrimeColorA", "GrimeColorB")]
        path, params = self.scene([("RGBPaintMask", 0, "other")], vectors,
                                   _make_png(2, 2, [(255, 0, 0)] * 4))
        result, omissions = self.bake(path, params)
        self.assertIn("Body", result["baked"])
        text = self.body_text(omissions)
        self.assertNotIn("DirtStrength", text)
        self.assertIn("SecondaryColorA", text)
        doc, _ = __import__("donor_mw5_paint")._read_glb_chunks(path)
        used = doc["materials"][0]["extras"]["bakedAlbedo"]["fromParameters"]
        self.assertEqual(used, ["PaintColorPrimary", "RGBPaintMask"])

    def test_ambiguous_metal_colour_without_metal_id_keeps_fallback(self):
        vectors = COLOUR_PARAMETERS["exterior"]["Body"]["vector"][:3] + [
            {"name": name, "value": [0.2, 0.3, 0.4, 1.0]} for name in ("ArmorMetalColor", "GunMetalColor")]
        path, params = self.scene([("RGBPaintMask", 0, "other")], vectors)
        result, omissions = self.bake(path, params)
        self.assertNotIn("Body", result["baked"])
        self.assertIn("ArmorMetalColor", self.body_text(omissions))
        self.assertIn("GunMetalColor", self.body_text(omissions))

    def test_fully_painted_surface_ignores_unused_metal_maps_and_colours(self):
        path, params = self.scene([("RGBPaintMask", 0, "other"),
                                   ("MetalMaskA", 1, "other"), ("MetalMaskB", 2, "other")],
                                   [{"name": "PaintColorPrimary", "value": [0.2, 0.3, 0.4, 1.0]}],
                                   _make_png(2, 2, [(255, 0, 0)] * 4))
        result, omissions = self.bake(path, params)
        self.assertEqual(result["baked"], ["Body"])
        self.assertIn("MetalMaskA", self.body_text(omissions))
        self.assertNotIn("Missing MetalColorMultiplier", self.body_text(omissions))

    def test_metal_only_and_black_masks_ignore_unused_paint_colours(self):
        vectors = [{"name": name, "value": [0.2, 0.3, 0.4, 1.0]} for name in
                   ("PrimaryColorA", "PrimaryColorB", "SecondaryColorA", "SecondaryColorB", "MetalColorMultiplier")]
        for maps, mask in (([("MetalID", 1, "other")], None),
                           ([("RGBPaintMask", 0, "other")], _make_png(2, 2, [(0, 0, 0)] * 4))):
            with self.subTest(maps=maps):
                path, params = self.scene(maps, vectors, mask)
                result, _ = self.bake(path, params)
                self.assertIn("Body", result["baked"])
                shutil.rmtree(self.root / "textures")

    def test_unused_wear_channels_do_not_resolve_competing_colours(self):
        vectors = COLOUR_PARAMETERS["exterior"]["Body"]["vector"] + [
            {"name": name, "value": [0.2, 0.3, 0.4, 1.0]} for name in
            ("DirtColorA", "DirtColorB", "GrimeColorA", "GrimeColorB")]
        path, params = self.scene(BODY_PARAMS, vectors)
        result, omissions = self.bake(path, params)
        self.assertIn("Body", result["baked"])
        self.assertNotIn("strength assumed", self.body_text(omissions))

    def test_missing_metal_without_id_reports_current_neutral_default(self):
        path, params = self.scene([("RGBPaintMask", 0, "other")],
                                   COLOUR_PARAMETERS["exterior"]["Body"]["vector"][:3])
        result, omissions = self.bake(path, params)
        self.assertIn("Body", result["baked"])
        self.assertIn("MetalColorMultiplier", self.body_text(omissions))
        self.assertIn("[1.0, 1.0, 1.0]", self.body_text(omissions))

    def test_failed_metal_bake_never_claims_bare_metal_was_baked(self):
        path, params = self.scene([("MetalID", 1, "other")], [])
        result, omissions = self.bake(path, params)
        self.assertEqual(result["baked"], [])
        text = self.body_text(omissions)
        self.assertIn("No albedo baked", text)
        self.assertNotIn("baked albedo is bare metal", text)
        self.assertEqual(len([e for e in omissions.values() if e["context"] == "exterior.Body"]), 1)

    def test_fallback_cleanup_uses_exact_scene_and_material(self):
        import donor_mw5_paint as paint

        omissions = {"material_fallback_exterior_Body": {"reason": "r", "context": "exterior.Body"},
                     "material_fallback_exterior_Body_2": {"reason": "r", "context": "exterior.Body_2"},
                     "material_fallback_cockpit_Body": {"reason": "r", "context": "cockpit.Body"}}
        paint._pop_material_fallback(omissions, "Body", "exterior")
        self.assertEqual(set(omissions), {"material_fallback_exterior_Body_2", "material_fallback_cockpit_Body"})

    def test_long_ambiguity_reports_preserve_every_competing_name(self):
        names = ["PrimaryColor" + str(i) + "x" * 85 + "  two spaces" for i in range(20)]
        path, params = self.scene([("RGBPaintMask", 0, "other")],
                                   [{"name": name, "value": [0.2, 0.3, 0.4, 1.0]} for name in names])
        result, omissions = self.bake(path, params)
        self.assertEqual(result["baked"], [])
        text = self.body_text(omissions)
        for name in names:
            self.assertIn(name, text)
            self.assertTrue(any(name in entry["reason"] for entry in omissions.values()))
        self.assertTrue(all(len(e["reason"]) <= 1024 for e in omissions.values()))

    def test_ignored_real_parameters_are_in_material_outcome(self):
        extras = [{"name": name, "value": [0.2, 0.3, 0.4, 1.0]} for name in
                  ("PaintColorMultiplier", "Anodized Color", "Emissive Color")]
        path, params = self.scene(BODY_PARAMS + [("MetalColorTexture", 1, "other")],
                                   COLOUR_PARAMETERS["exterior"]["Body"]["vector"] + extras)
        _, omissions = self.bake(path, params)
        for name in ("PaintColorMultiplier", "Anodized Color", "Emissive Color", "MetalColorTexture"):
            self.assertIn(name, self.body_text(omissions))
        self.assertEqual(len([e for e in omissions.values() if e["context"] == "exterior.Body"]), 1)

    def test_image_texture_and_report_limits_precede_decode(self):
        import donor_mw5_paint as paint

        for constant in ("MAX_IMAGES", "MAX_TEXTURES", "MAX_OMISSIONS"):
            with self.subTest(constant=constant):
                path, params = self.scene()
                with mock.patch.object(paint, constant, 0), mock.patch.object(paint, "_decode_mask") as decode:
                    with self.assertRaises(DonorFileImportError):
                        self.bake(path, params)
                    decode.assert_not_called()

    def test_glb_limit_includes_new_json_and_padding_before_binary_append(self):
        import donor_mw5_paint as paint

        path, params = self.scene([("RGBPaintMask", 0, "other")])
        original = path.read_bytes()
        doc, binary = paint._read_glb_chunks(path)
        material = doc["materials"][0]
        for kind, entries in paint._parameter_extras(params["Body"]).items():
            material["extras"][f"{kind}Parameters"] = entries
        initial_length = len(binary)
        # Admit precisely the old estimate; prospective metadata and padding must refuse.
        png = _make_1x1_png((10, 20, 30))
        old_estimate = 28 + len(json.dumps(doc, separators=(",", ":")).encode()) + len(binary) + len(png)
        old_estimate += (-len(binary)) % 4
        with mock.patch.object(paint, "MAX_GLB_BYTES", old_estimate), mock.patch.object(
                paint, "_read_glb_chunks", return_value=(doc, binary)), mock.patch.object(
                paint, "_encode_png", return_value=png):
            with self.assertRaises(DonorFileImportError):
                self.bake(path, params)
        self.assertEqual(len(binary), initial_length)
        self.assertEqual(path.read_bytes(), original)
        self.assertFalse((self.root / "textures" / "baked").exists())

    def test_decode_limit_fits_thirty_materials_with_three_4096_maps(self):
        import donor_mw5_paint as paint
        from PIL import Image

        # Exercise the real source dimensions once; header doubles avoid 90 large allocations.
        import io
        image = Image.new("RGB", (4096, 4096))
        blob = io.BytesIO()
        image.save(blob, format="PNG")
        image.close()
        budget = [0]
        self.assertEqual(paint._decode_mask(blob.getvalue(), "real", budget).shape, (2048, 2048, 3))
        self.assertEqual(budget[0], 4096 * 4096)
        header = mock.MagicMock(width=4096, height=4096)
        header.__enter__.return_value = header
        reduced = Image.new("RGB", (1, 1))
        header.convert.return_value.size = (4096, 4096)
        with mock.patch.object(paint.Image, "open", return_value=header):
            for _ in range(89):
                header.convert.return_value.reduce.return_value = reduced.copy()
                paint._decode_mask(b"header double", "large", budget)
        reduced.close()
        self.assertEqual(budget[0], 30 * 3 * 4096 * 4096)
        self.assertLessEqual(budget[0], paint.MAX_DECODE_PIXELS)
        before = [paint.MAX_DECODE_PIXELS]
        with mock.patch.object(paint.Image, "open", return_value=header), self.assertRaises(DonorFileImportError):
            paint._decode_mask(b"header double", "overflow", before)
        self.assertEqual(before, [paint.MAX_DECODE_PIXELS])
        self.assertEqual(header.convert.call_count, 89)

    def test_decode_budget_is_shared_across_exterior_and_cockpit(self):
        import donor_mw5_paint as paint

        path, _ = self.scene()
        cockpit = self.root / "cockpit.glb"
        shutil.copyfile(path, cockpit)
        inventory = _base_inventory("exterior.glb", path)
        inventory["cockpit"] = {"path": "cockpit.glb", "sha256": _sha256_file(cockpit), "bytes": cockpit.stat().st_size}
        inventory["material_parameters"] = {"exterior": COLOUR_PARAMETERS["exterior"],
                                            "cockpit": COLOUR_PARAMETERS["exterior"]}
        inv_path = self.root / "inventory.json"
        inv_path.write_text(json.dumps(inventory), encoding="utf-8")
        out = self.root / "output"
        with mock.patch.object(paint, "MAX_DECODE_PIXELS", 20), self.assertRaisesRegex(
                DonorFileImportError, "whole bake"):
            import_donor_mw5(inv_path, out)
        self.assertFalse(out.exists())

    def test_one_hundred_materials_keep_one_entry_each(self):
        import donor_mw5_paint as paint

        path, params = self.scene(wear=_make_png(2, 2, [(0, 128, 128)] * 4))
        doc, binary = paint._read_glb_chunks(path)
        material = doc["materials"][0]
        doc["materials"] = []
        scene_params = {}
        for index in range(100):
            clone = json.loads(json.dumps(material))
            name = f"Body_{index}"
            clone["name"] = name
            clone["extras"]["slotName"] = name
            doc["materials"].append(clone)
            scene_params[name] = params["Body"]
        paint._write_glb_chunks(path, doc, binary)
        result, omissions = self.bake(path, scene_params)
        self.assertEqual(len(result["baked"]), 100)
        self.assertEqual(len(omissions), 100)
        self.assertTrue(all("Missing DirtColor" in entry["reason"] and "Missing GrimeColor" in entry["reason"]
                            for entry in omissions.values()))
        self.assertLess(len(omissions), paint.MAX_OMISSIONS // 2)

    def test_material_arrays_are_released_before_next_material(self):
        import donor_mw5_paint as paint
        import weakref

        path, params = self.scene()
        params["Weapons"] = params["Body"]
        doc, binary = paint._read_glb_chunks(path)
        doc["materials"][1]["extras"]["textureParameters"] = doc["materials"][0]["extras"]["textureParameters"]
        paint._write_glb_chunks(path, doc, binary)
        references = []
        encode = paint._encode_png
        decode = paint._decode_mask
        material_bake = paint._bake_material

        def tracked_encode(pixels):
            references.append(weakref.ref(pixels))
            return encode(pixels)

        def tracked_decode(*args):
            array = decode(*args)
            references.append(weakref.ref(array))
            return array

        def next_material(*args):
            self.assertTrue(all(reference() is None for reference in references))
            return material_bake(*args)

        with mock.patch.object(paint, "_encode_png", new=tracked_encode), mock.patch.object(
                paint, "_bake_material", new=next_material), mock.patch.object(
                paint, "_decode_mask", new=tracked_decode):
            result, _ = self.bake(path, params)
        self.assertEqual(len(result["baked"]), 2)
        self.assertTrue(all(reference() is None for reference in references))

    def test_glass_existing_albedo_does_not_report_single_tint_as_ambiguous(self):
        import donor_mw5_paint as paint

        path, params = self.scene([], [{"name": "AlbedoOutsideColor", "value": [0.1, 0.2, 0.3, 1.0]}])
        params["Glass"] = params.pop("Body")
        doc, binary = paint._read_glb_chunks(path)
        doc["materials"][0]["name"] = "Glass"
        doc["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
        doc["textures"].append({"source": 0})
        paint._write_glb_chunks(path, doc, binary)
        result, omissions = self.bake(path, params)
        self.assertEqual(result["baked"], [])
        text = omissions["glass_material_exterior_Glass"]["reason"]
        self.assertNotIn("Ambiguous", text)
        self.assertIn("AlbedoOutsideColor", text)

        # With no source albedo the same unique tint is applied and named.
        doc, binary = paint._read_glb_chunks(path)
        del doc["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"]
        paint._write_glb_chunks(path, doc, binary)
        _, omissions = self.bake(path, params)
        self.assertIn("Outside tint from 'AlbedoOutsideColor'", omissions["glass_material_exterior_Glass"]["reason"])

    def test_extractor_omitted_layers_reach_material_outcome(self):
        import donor_mw5_paint as paint

        path, params = self.scene()
        doc, binary = paint._read_glb_chunks(path)
        note = "Layer/blend parameter 'PaintColorPrimary' (Association=LayerParameter, Index=2) left out."
        doc["materials"][0]["extras"]["omittedParameters"] = [note]
        paint._write_glb_chunks(path, doc, binary)
        _, omissions = self.bake(path, params)
        self.assertIn(note, self.body_text(omissions))

    def test_maps_of_different_sizes_are_stretched_to_the_largest(self):
        """The Nova's Variant has a small black paint mask beside full-size maps."""
        from PIL import Image

        black_mask = _make_png(1, 1, [(0, 0, 0)])
        no_wear = _make_png(4, 4, [(0, 0, 0)] * 16)
        path, params = self.scene(mask=black_mask, wear=no_wear)
        result, omissions = self.bake(path, params)
        self.assertIn("Body", result["baked"])
        text = self.body_text(omissions)
        self.assertIn("scaled up to the largest", text)
        self.assertIn("'RGBPaintMask' 1x1", text)
        with Image.open(next((self.root / "textures/baked").rglob("*.png"))) as picture:
            self.assertEqual(picture.size, (4, 4))

        path, params = self.scene()
        _, omissions = self.bake(path, params)
        self.assertNotIn("scaled up", self.body_text(omissions))

    def test_stretching_keeps_each_value_at_its_place(self):
        import donor_mw5_paint as paint
        import numpy as np

        small = np.zeros((2, 2, 3), dtype=np.float32)
        small[0, 1] = (1.0, 0.5, 0.25)
        large = np.zeros((8, 8, 3), dtype=np.float32)
        matched = paint._match_map_sizes({"paint_mask": small, "wear": large, "metal_id": None})
        self.assertIs(matched["wear"], large)
        self.assertIsNone(matched["metal_id"])
        stretched = matched["paint_mask"]
        self.assertEqual(stretched.shape, (8, 8, 3))
        np.testing.assert_allclose(stretched[0, 7], (1.0, 0.5, 0.25), atol=1e-6)
        np.testing.assert_allclose(stretched[7], 0.0, atol=1e-6)
        np.testing.assert_allclose(stretched[:, 0], 0.0, atol=1e-6)

    def test_damaged_map_costs_only_its_own_material(self):
        damaged = bytearray(PAINT_MASKS["paint_mask.png"])
        data = damaged.index(b"IDAT") + 4
        damaged[data:data + 8] = bytes(8)
        path, params = self.scene(mask=bytes(damaged))
        result, omissions = self.bake(path, params)
        self.assertEqual(result["baked"], [])
        text = self.body_text(omissions)
        self.assertIn("plain fallback stays", text)
        self.assertIn("'RGBPaintMask' is not a decodable image", text)
        self.assertNotIn("Used:", text)

    def test_glow_colours_and_oxide_maps_are_not_paint_inputs(self):
        import donor_mw5_paint as paint

        glow_only = {"vector": {"EmissiveColorPrimary": [0.0, 1.0, 0.0, 1.0]}, "scalar": {}, "switch": {}}
        self.assertEqual(paint._find_colour(glow_only, "primary"), (None, None, []))
        for name in ("MetalID", "Metal_ID", "metal id", "MetalMask"):
            self.assertRegex(name, paint.METAL_ID_RE)
        for name in ("MetalOxideRoughness", "Metallic", "SolidMetal"):
            self.assertNotRegex(name, paint.METAL_ID_RE)

    def test_report_says_when_no_normal_map_was_bound(self):
        import donor_mw5_paint as paint

        doc = {"materials": [{"name": "Body", "extras": {
            "textureParameters": [{"parameter": "DamageNormal", "image": 0}]}}]}
        manifest = {"n": {"path": "textures/embedded/image_0.png", "material": "Body", "role": "normal"}}
        notes = paint._enforce_single_normal(doc, manifest, "exterior")
        self.assertEqual(notes, {"Body": ["No surface normal map was bound; 'DamageNormal' kept as role 'other'."]})

    def test_ambiguous_metal_map_is_not_reported_as_used(self):
        maps = [entry for entry in BODY_PARAMS if entry[0] != "MetalID"]
        path, params = self.scene(maps + [("MetalMaskA", 1, "other"), ("MetalMaskB", 2, "other")])
        result, omissions = self.bake(path, params)
        self.assertEqual(result["baked"], [])
        text = self.body_text(omissions)
        self.assertIn("MetalMaskA", text)
        self.assertNotIn("Used:", text)

    def test_strength_names_ignore_case(self):
        import donor_mw5_paint as paint

        params = {"vector": {"DirtColor": [0.1, 0.1, 0.1, 1.0]}, "scalar": {"dirtstrength": [0.25]}, "switch": {}}
        self.assertEqual(paint._share(params, "DirtStrength", 1.0), 0.25)

    def test_only_finished_maps_count_as_colour_maps(self):
        import donor_mw5_paint as paint

        for name in ("ColorEmissive", "ColorRoughness", "ColorOpacity", "ColorTint", "ColorCamo", "ColorGrunge"):
            self.assertRegex(name, paint.COLOUR_MAP_EXCLUDED_RE)
        self.assertNotRegex("ColorAlphaMetallic", paint.COLOUR_MAP_EXCLUDED_RE)

    def test_tinted_glass_replaces_its_fallback_entry(self):
        import donor_mw5_paint as paint

        params = {"vector": {"AlbedoOutsideColor": [0.1, 0.2, 0.3, 1.0]}, "scalar": {}, "switch": {}}
        fallback = "material_fallback_exterior_Glass"
        omissions = {fallback: {"reason": "Plain grey.", "context": "exterior.Glass"}}
        material = {"name": "Glass"}
        paint._bake_material({}, bytearray(), material, params, self.root, {}, omissions, "exterior", [0], [])
        self.assertEqual(material["pbrMetallicRoughness"]["baseColorFactor"], [0.1, 0.2, 0.3, 1.0])
        self.assertNotIn(fallback, omissions)
        self.assertIn("glass_material_exterior_Glass", omissions)

    def test_bound_normal_is_recognised_by_safe_name_and_any_picture_type(self):
        import donor_mw5_paint as paint

        doc = {"textures": [{"source": 0}], "materials": [
            {"name": "Body Armor", "normalTexture": {"index": 0}, "extras": {}}]}
        manifest = {index: {"path": f"textures/embedded/image_{index}.jpg", "material": "Body_Armor",
                            "role": "normal"} for index in (0, 1)}
        paint._enforce_single_normal(doc, manifest, "exterior")
        self.assertEqual([manifest[index]["role"] for index in (0, 1)], ["normal", "other"])

    def test_bad_glb_containers_give_the_normal_refusal(self):
        import donor_mw5_paint as paint

        for container in ("asset", "images", "textures", "bufferViews", "materials"):
            path, params = self.scene()
            doc, binary = paint._read_glb_chunks(path)
            doc[container] = None
            paint._write_glb_chunks(path, doc, binary)
            with self.subTest(container=container), self.assertRaises(DonorFileImportError):
                self.bake(path, params)

    def test_kept_albedo_names_the_bound_input_and_ignored_alternative(self):
        import donor_mw5_paint as paint

        path, params = self.scene([("BaseColor", 0, "base-color"), ("Albedo", 1, "base-color")])
        doc, binary = paint._read_glb_chunks(path)
        doc["textures"] = [{"source": 0}]
        doc["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
        paint._write_glb_chunks(path, doc, binary)
        _, omissions = self.bake(path, params)
        text = self.body_text(omissions)
        self.assertIn("Used: 'BaseColor'.", text)
        self.assertIn("Left out of this albedo: 'Albedo'", text)

    def test_failed_wear_validation_does_not_claim_layers_were_applied(self):
        vectors = COLOUR_PARAMETERS["exterior"]["Body"]["vector"] + [
            {"name": name, "value": [0.2, 0.3, 0.4, 1.0]} for name in ("GrimeColorA", "GrimeColorB")]
        path, params = self.scene(vectors=vectors, wear=_make_png(2, 2, [(0, 128, 128)] * 4))
        result, omissions = self.bake(path, params)
        self.assertEqual(result["baked"], [])
        text = self.body_text(omissions)
        self.assertIn("GrimeColorA", text)
        self.assertIn("GrimeColorB", text)
        self.assertNotIn("layer switched off", text)
        self.assertNotIn("Used:", text)
        self.assertNotIn("strength assumed", text)

    def test_report_limit_refuses_before_inserting_an_entry(self):
        import donor_mw5_paint as paint

        omissions = {"existing": {"reason": "r", "context": "c"}}
        with mock.patch.object(paint, "MAX_OMISSIONS", 1), self.assertRaises(DonorFileImportError):
            paint._add_report(omissions, "extra", "r", "c")
        self.assertEqual(list(omissions), ["existing"])

    def test_color_grunge_is_wear_and_bad_image_containers_refuse_normally(self):
        import donor_mw5_paint as paint

        groups = paint._classify_texture_parameters([{"parameter": "ColorGrunge", "image": 0}])
        self.assertEqual(groups["wear"], [("ColorGrunge", 0)])
        for doc in ({"images": None}, {"images": [{"bufferView": 0}], "bufferViews": None},
                    {"images": [{"bufferView": 0}], "bufferViews": [{"buffer": 1, "byteLength": 1}]}):
            with self.subTest(doc=doc), self.assertRaises(DonorFileImportError):
                paint._image_blob(doc, bytearray(b"x"), 0, "test")

    def test_utf16_name_length_and_dotnet_trimming_match(self):
        import donor_mw5_paint as paint

        for name in ("\U0001f600" * 65, "\x1cColor", "Color\x1f"):
            with self.subTest(name=name), self.assertRaises(DonorFileImportError):
                paint._validate_parameter_name(name, "test")
        self.assertEqual(paint._validate_parameter_name("\u0085Color\u00a0", "test"), "Color")


class DonorMw5ValidationReviewTests(unittest.TestCase):
    """Review faults on the closed material_parameters validation and report helpers."""

    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_duplicate_parameter_name_in_one_list_is_refused(self) -> None:
        # Review fault 6 (Python side): the last of two same-named entries in one
        # list silently won.
        from donor_mw5_paint import validate_material_parameters

        raw = {"exterior": {"Body": {"vector": [
            {"name": "Color", "value": [0, 0, 0, 1]},
            {"name": "Color", "value": [1, 1, 1, 1]},
        ], "scalar": [], "switch": []}}}
        with self.assertRaisesRegex(DonorFileImportError, "Duplicate parameter name 'Color'"):
            validate_material_parameters(raw)

    def test_parameter_name_rule_trims_and_refuses_only_control_characters(self) -> None:
        # Review fault 13: one rule on both sides — trim, 1..128 chars, no Unicode
        # control character (the C# side already did exactly this).
        from donor_mw5_paint import validate_material_parameters

        raw = {"exterior": {"Body": {"vector": [
            {"name": "  Padded Color  ", "value": [0, 0, 0, 1]},
            {"name": "Color\xa0X", "value": [0, 0, 0, 1]},
        ], "scalar": [], "switch": []}}}
        validated = validate_material_parameters(raw)
        names = list(validated["exterior"]["Body"]["vector"])
        self.assertEqual(names, ["Padded Color", "Color\xa0X"])
        bad = {"exterior": {"Body": {"vector": [{"name": "bad\x7fname", "value": [0, 0, 0, 1]}],
                                     "scalar": [], "switch": []}}}
        with self.assertRaisesRegex(DonorFileImportError, "Invalid material parameter name"):
            validate_material_parameters(bad)

    def test_report_helpers_make_safe_unique_keys_and_bounded_texts(self) -> None:
        # Review fault 10: report keys longer than 128 characters or with refused
        # characters, and reasons longer than 1024, must be clamped.
        import donor_mw5_paint

        omissions: dict[str, dict[str, str]] = {}
        long_name = "B" * 200
        key = donor_mw5_paint._add_report(
            omissions, f"baked_albedo_exterior_{long_name} é!", "r" * 10 + "\x00" + "r" * 1990, "c" * 2000
        )
        self.assertLessEqual(len(key), 128)
        self.assertIsNotNone(donor_mw5_paint.STABLE_ID_RE.fullmatch(key), key)
        self.assertEqual(len(omissions[key]["reason"]), 1024)
        self.assertNotIn("\x00", omissions[key]["reason"])
        self.assertEqual(len(omissions[key]["context"]), 1024)
        key2 = donor_mw5_paint._add_report(omissions, f"baked_albedo_exterior_{long_name} é!", "again", "ctx")
        self.assertNotEqual(key, key2)
        self.assertEqual(len(omissions), 2)
        self.assertTrue(all(donor_mw5_paint.STABLE_ID_RE.fullmatch(k) for k in omissions))


if __name__ == "__main__":
    unittest.main()

