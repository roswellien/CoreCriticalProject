"""Unit tests for P03 ordinary-file donor import and Blender 5.2.2 launcher."""

from __future__ import annotations

import hashlib
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

MOD_TOOLS = Path(__file__).resolve().parents[1]
REPO_ROOT = MOD_TOOLS.parents[2]
FIXTURES = REPO_ROOT / "tests" / "fixtures" / "donor-import" / "files"

if str(MOD_TOOLS) not in sys.path:
    sys.path.insert(0, str(MOD_TOOLS))

from donor_blender_import import (
    BLENDER_SAFETY_FLAGS,
    BLENDER_THREADS,
    BlenderImportError,
    PINNED_OPERATORS,
    QUALIFIED_BLENDER_VERSION_TEXT,
    _blender_apply_uv_smart_project,
    _blender_resolve_operator,
    build_blender_command,
    qualify_blender,
    run_blender_import,
)
from donor_file_import import (
    DonorFileImportError,
    FBX_BINARY_MAGIC,
    _discover_fbx_dependencies,
    import_donor_file,
)
from mech_model_converter.glb import Glb


def _sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _build_fbx_binary(
    nodes: list[tuple[str, list[tuple[str, object]], list]],
    *,
    version: int = 7400,
    include_sentinel: bool = True,
) -> bytes:
    """Construct an authored synthetic Kaydara Binary FBX payload for static scanner tests."""
    is_64 = version >= 7500
    hdr_fmt = "<QQQB" if is_64 else "<IIIB"
    hdr_size = struct.calcsize(hdr_fmt)
    sentinel = b"\x00" * hdr_size

    def encode_prop(code: str, val: object) -> bytes:
        if code == "S":
            raw = str(val).encode("utf-8")
            return b"S" + struct.pack("<I", len(raw)) + raw
        if code == "I":
            return b"I" + struct.pack("<i", int(val))
        if code == "f_array":
            arr_len, encoding, payload = val  # type: ignore[misc]
            return b"f" + struct.pack("<III", arr_len, encoding, len(payload)) + payload
        raise ValueError(f"Unsupported test prop code: {code}")

    def encode_node(name: str, props: list[tuple[str, object]], children: list, start_offset: int) -> bytes:
        name_bytes = name.encode("ascii")
        prop_bytes = b"".join(encode_prop(c, v) for c, v in props)
        prop_end = start_offset + hdr_size + len(name_bytes) + len(prop_bytes)
        child_buf = bytearray()
        if children:
            cursor = prop_end
            for cname, cprops, cchildren in children:
                encoded = encode_node(cname, cprops, cchildren, cursor)
                child_buf.extend(encoded)
                cursor += len(encoded)
            child_buf.extend(sentinel)
        end_offset = prop_end + len(child_buf)
        header = struct.pack(hdr_fmt, end_offset, len(props), len(prop_bytes), len(name_bytes))
        return header + name_bytes + prop_bytes + bytes(child_buf)

    out = bytearray(FBX_BINARY_MAGIC)
    out.extend(struct.pack("<I", version))
    for name, props, children in nodes:
        out.extend(encode_node(name, props, children, len(out)))
    if include_sentinel:
        out.extend(sentinel)
    return bytes(out)


class DonorFileImportTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_rigid_gltf_import_preserves_materials_uvs_and_sockets_without_blender(self) -> None:
        out = self.root / "donor" / "import-001"
        result = import_donor_file(FIXTURES / "rigid.gltf", out)
        self.assertTrue(result["ok"])
        self.assertIsNone(result["skeleton"])
        self.assertIsNone(result["cockpit"])
        import_doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        self.assertEqual(import_doc["version"], 1)
        self.assertEqual(import_doc["source_kind"], "file")
        self.assertIn("socket_weapon_left", import_doc["sockets"])
        self.assertEqual(import_doc["sockets"]["socket_weapon_left"]["kind"], "weapon")
        self.assertIn("no_skeleton", import_doc["omissions"])

        # Re-read the produced exterior.glb through the existing converter Glb reader.
        scene = Glb(Path(result["exterior"])).scene()
        self.assertEqual(sorted(obj["name"] for obj in scene["objects"]), ["LeftArm", "Torso"])
        self.assertEqual(
            sorted(obj["material"] for obj in scene["objects"]), ["armor_main", "armor_trim"]
        )

        # Verify selected input + sidecars are copied into the final immutable run
        # and hash-match `inputs`, with no original external paths recorded.
        self.assertNotIn(str(FIXTURES), Path(result["import"]).read_text(encoding="utf-8"))
        recorded_paths = sorted(entry["path"] for entry in import_doc["inputs"].values())
        self.assertEqual(recorded_paths, ["inputs/rigid.bin", "inputs/rigid.gltf"])
        for entry in import_doc["inputs"].values():
            copied = out / entry["path"]
            self.assertTrue(copied.is_file())
            self.assertEqual(copied.stat().st_size, entry["bytes"])
            self.assertEqual(_sha256_file(copied), entry["sha256"])

    def test_direct_neutral_glb_roundtrip_and_missing_gltf_sidecar(self) -> None:
        # Generate neutral .glb files from authored glTF fixtures first.
        rigid_run = self.root / "gen_rigid"
        skinned_run = self.root / "gen_skinned"
        rigid_res = import_donor_file(FIXTURES / "rigid.gltf", rigid_run)
        skinned_res = import_donor_file(FIXTURES / "skinned.gltf", skinned_run)

        # Copy produced .glb files into isolated folders (no .gltf/.bin sidecars).
        iso_dir = self.root / "isolated_glb"
        iso_dir.mkdir()
        iso_rigid_glb = iso_dir / "rigid_direct.glb"
        iso_skinned_glb = iso_dir / "skinned_direct.glb"
        shutil.copyfile(Path(rigid_res["exterior"]), iso_rigid_glb)
        shutil.copyfile(Path(skinned_res["exterior"]), iso_skinned_glb)

        # Direct neutral rigid .glb roundtrip without Blender.
        out_rigid = self.root / "donor" / "glb-rigid"
        res_r = import_donor_file(iso_rigid_glb, out_rigid)
        self.assertTrue(res_r["ok"])
        self.assertIsNone(res_r["skeleton"])
        doc_r = json.loads(Path(res_r["import"]).read_text(encoding="utf-8"))
        self.assertEqual(doc_r["identity"]["build"], "glb")
        self.assertIn("socket_weapon_left", doc_r["sockets"])
        self.assertNotIn("no_uvs", doc_r["omissions"])
        self.assertNotIn("no_materials", doc_r["omissions"])
        self.assertEqual(
            [e["path"] for e in doc_r["inputs"].values()], ["inputs/rigid_direct.glb"]
        )
        self.assertEqual(
            _sha256_file(out_rigid / "inputs" / "rigid_direct.glb"), _sha256_file(iso_rigid_glb)
        )

        # Direct neutral skinned .glb roundtrip without Blender.
        out_skinned = self.root / "donor" / "glb-skinned"
        res_s = import_donor_file(iso_skinned_glb, out_skinned)
        self.assertTrue(res_s["ok"])
        self.assertIsNotNone(res_s["skeleton"])
        skel_s = json.loads(Path(res_s["skeleton"]).read_text(encoding="utf-8"))
        self.assertEqual(set(skel_s["joints"]), {"pelvis", "torso"})

        # Missing glTF .bin sidecar must fail closed without creating output.
        orphan_gltf = self.root / "orphan_rigid.gltf"
        shutil.copyfile(FIXTURES / "rigid.gltf", orphan_gltf)
        out_missing_bin = self.root / "donor" / "missing-bin"
        with self.assertRaisesRegex(DonorFileImportError, "not found"):
            import_donor_file(orphan_gltf, out_missing_bin)
        self.assertFalse(out_missing_bin.exists())

        # Missing glTF image sidecar must fail closed without creating output.
        img_dir = self.root / "missing_img_gltf"
        img_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", img_dir / "rigid.bin")
        gltf_doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        gltf_doc["images"] = [{"uri": "textures/missing.png"}]
        (img_dir / "with_img.gltf").write_text(json.dumps(gltf_doc), encoding="utf-8")
        out_missing_img = self.root / "donor" / "missing-img"
        with self.assertRaisesRegex(DonorFileImportError, "not found"):
            import_donor_file(img_dir / "with_img.gltf", out_missing_img)
        self.assertFalse(out_missing_img.exists())

    def test_duplicate_and_ambiguous_stable_joint_ids_refused(self) -> None:
        for case_name, joint_names in (
            ("exact_duplicate", ("pelvis", "pelvis")),
            ("sanitized_ambiguous", ("arm/L", "arm L")),
        ):
            with self.subTest(case=case_name):
                case_dir = self.root / f"dup_joints_{case_name}"
                case_dir.mkdir()
                shutil.copyfile(FIXTURES / "skinned.bin", case_dir / "skinned.bin")
                doc = json.loads((FIXTURES / "skinned.gltf").read_text(encoding="utf-8"))
                joint_indices = doc["skins"][0]["joints"]
                doc["nodes"][joint_indices[0]]["name"] = joint_names[0]
                doc["nodes"][joint_indices[1]]["name"] = joint_names[1]
                gltf_file = case_dir / "dup.gltf"
                gltf_file.write_text(json.dumps(doc), encoding="utf-8")
                out = self.root / "donor" / f"dup-{case_name}"
                with self.assertRaisesRegex(DonorFileImportError, "Duplicate or ambiguous"):
                    import_donor_file(gltf_file, out)
                self.assertFalse(out.exists())

    def test_skinned_gltf_import_preserves_skeleton_and_strongest_weights(self) -> None:
        out = self.root / "donor" / "import-001"
        result = import_donor_file(FIXTURES / "skinned.gltf", out)
        self.assertTrue(result["ok"])
        self.assertIsNotNone(result["skeleton"])

        skeleton = json.loads(Path(result["skeleton"]).read_text(encoding="utf-8"))
        self.assertEqual(skeleton["version"], 1)
        self.assertEqual(set(skeleton["joints"]), {"pelvis", "torso"})
        self.assertIsNone(skeleton["joints"]["pelvis"]["parent"])
        self.assertEqual(skeleton["joints"]["torso"]["parent"], "pelvis")
        self.assertIn("socket_weapon_right", skeleton["sockets"])

        # Neutral GLB itself can also be imported directly without Blender.
        out_glb = self.root / "donor" / "import-002"
        glb_result = import_donor_file(Path(result["exterior"]), out_glb)
        self.assertTrue(glb_result["ok"])
        self.assertIsNotNone(glb_result["skeleton"])
        scene = Glb(Path(glb_result["exterior"])).scene()
        verts = scene["objects"][0]["vertices"]
        # First triangle's strongest weight is pelvis (0.875), second is torso (0.875).
        self.assertEqual(max(verts[0]["weights"], key=lambda w: w[1])[0], "pelvis")
        self.assertEqual(max(verts[3]["weights"], key=lambda w: w[1])[0], "torso")

    def test_obj_mtl_import_preserves_materials_uvs_and_refuses_missing_sidecar(self) -> None:
        out = self.root / "donor" / "import-001"
        result = import_donor_file(FIXTURES / "material.obj", out)
        self.assertTrue(result["ok"])
        import_doc = json.loads(Path(result["import"]).read_text(encoding="utf-8"))
        self.assertNotIn("no_materials", import_doc["omissions"])
        self.assertNotIn("no_uvs", import_doc["omissions"])
        scene = Glb(Path(result["exterior"])).scene()
        self.assertEqual(sorted(obj["name"] for obj in scene["objects"]), ["Hull", "Turret"])
        self.assertEqual(
            sorted(obj["material"] for obj in scene["objects"]), ["hull_steel", "turret_paint"]
        )

        # Copy only .obj without .mtl to verify missing sidecar refusal.
        isolated_obj = self.root / "orphan.obj"
        shutil.copyfile(FIXTURES / "material.obj", isolated_obj)
        with self.assertRaisesRegex(DonorFileImportError, "not found"):
            import_donor_file(isolated_obj, self.root / "donor" / "import-002")

        invalid_materials = self.root / "invalid-materials"
        invalid_materials.mkdir()
        shutil.copyfile(FIXTURES / "material.obj", invalid_materials / "material.obj")
        for invalid in ("nan", "inf", "2"):
            (invalid_materials / "material.mtl").write_text("newmtl hull_steel\nKd " + invalid + " 0 0\n")
            with self.subTest(diffuse=invalid):
                with self.assertRaisesRegex(DonorFileImportError, "finite"):
                    import_donor_file(invalid_materials / "material.obj", self.root / ("bad-colour-" + invalid))

    def test_plain_and_islands_stl_color_uvs_stable_ids_and_invalidation(self) -> None:
        out1 = self.root / "donor" / "import-001"
        res1 = import_donor_file(
            FIXTURES / "plain.stl", out1, plain_color=[0.2, 0.4, 0.6], uv_generation="box"
        )
        doc1 = json.loads(Path(res1["import"]).read_text(encoding="utf-8"))
        self.assertEqual(doc1["import_settings"]["plain_color"], [0.2, 0.4, 0.6])
        self.assertEqual(doc1["import_settings"]["uv_generation"], "box")
        self.assertIn("no_skeleton", doc1["omissions"])
        scene1 = Glb(Path(res1["exterior"])).scene()
        self.assertEqual(len(scene1["objects"]), 1)
        self.assertEqual(scene1["objects"][0]["name"], "island_000")
        self.assertEqual(len(scene1["objects"][0]["vertices"]) // 3, 4)
        for vertex in scene1["objects"][0]["vertices"]:
            self.assertTrue(all(math.isfinite(c) for c in vertex["uv"]))

        # Reimport with changed colour produces a distinct settings_sha256 (invalidates downstream fit)
        # while leaving import-001 bytes untouched.
        before_bytes = Path(res1["import"]).read_bytes()
        out2 = self.root / "donor" / "import-002"
        res2 = import_donor_file(
            FIXTURES / "plain.stl", out2, plain_color=[0.8, 0.2, 0.2], uv_generation="box"
        )
        doc2 = json.loads(Path(res2["import"]).read_text(encoding="utf-8"))
        self.assertNotEqual(
            doc1["import_settings"]["settings_sha256"], doc2["import_settings"]["settings_sha256"]
        )
        self.assertEqual(Path(res1["import"]).read_bytes(), before_bytes)

        # Two disconnected islands preserve exact face count and deterministic island IDs.
        out3 = self.root / "donor" / "import-003"
        res3 = import_donor_file(FIXTURES / "islands.stl", out3)
        scene3 = Glb(Path(res3["exterior"])).scene()
        self.assertEqual([obj["name"] for obj in scene3["objects"]], ["island_000", "island_001"])
        self.assertEqual(sum(len(obj["vertices"]) // 3 for obj in scene3["objects"]), 4)

        # Safe refusal when qualified Blender UV operation is unavailable (no Blender configured).
        with self.assertRaisesRegex(DonorFileImportError, "Blender 5.2.2"):
            import_donor_file(
                FIXTURES / "plain.stl",
                self.root / "donor" / "import-004",
                uv_generation="blender_smart_project",
            )
        self.assertFalse((self.root / "donor" / "import-004").exists())

        # Supplied STL facet normals are source data, not a request to recalculate them.
        authored_binary = self.root / "authored-normal.stl"
        triangle = struct.pack("<12fH", 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0)
        authored_binary.write_bytes(bytes(80) + struct.pack("<I", 1) + triangle)
        normal_result = import_donor_file(authored_binary, self.root / "normal-run")
        normal_scene = Glb(Path(normal_result["exterior"])).scene()
        self.assertEqual(normal_scene["objects"][0]["vertices"][0]["normal"], [1.0, 0.0, 0.0])

    def test_security_toctou_changing_bytes_existing_output_and_budget(self) -> None:
        # Changing source bytes during staging must fail closed and leave no output directory.
        mutable_stl = self.root / "changing.stl"
        shutil.copyfile(FIXTURES / "plain.stl", mutable_stl)

        def mutate_source(_stage_dir: Path) -> None:
            mutable_stl.write_text(mutable_stl.read_text(encoding="utf-8") + "\n", encoding="utf-8")

        out_fail = self.root / "donor" / "import-toctou"
        with self.assertRaisesRegex(DonorFileImportError, "modified during staging"):
            import_donor_file(mutable_stl, out_fail, after_stage_hook=mutate_source)
        self.assertFalse(out_fail.exists())

        # Changing sidecar bytes during staging (glTF .bin and OBJ .mtl) must also fail closed.
        gltf_toctou_dir = self.root / "toctou_gltf"
        gltf_toctou_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.gltf", gltf_toctou_dir / "rigid.gltf")
        shutil.copyfile(FIXTURES / "rigid.bin", gltf_toctou_dir / "rigid.bin")

        def mutate_bin(_stage_dir: Path) -> None:
            bin_path = gltf_toctou_dir / "rigid.bin"
            bin_path.write_bytes(bin_path.read_bytes() + b"\x00")

        out_bin_fail = self.root / "donor" / "import-toctou-bin"
        with self.assertRaisesRegex(DonorFileImportError, "modified during staging"):
            import_donor_file(
                gltf_toctou_dir / "rigid.gltf", out_bin_fail, after_stage_hook=mutate_bin
            )
        self.assertFalse(out_bin_fail.exists())

        obj_toctou_dir = self.root / "toctou_obj"
        obj_toctou_dir.mkdir()
        shutil.copyfile(FIXTURES / "material.obj", obj_toctou_dir / "material.obj")
        shutil.copyfile(FIXTURES / "material.mtl", obj_toctou_dir / "material.mtl")

        def mutate_mtl(_stage_dir: Path) -> None:
            mtl_path = obj_toctou_dir / "material.mtl"
            mtl_path.write_text(mtl_path.read_text(encoding="utf-8") + "\n# changed\n", encoding="utf-8")

        out_mtl_fail = self.root / "donor" / "import-toctou-mtl"
        with self.assertRaisesRegex(DonorFileImportError, "modified during staging"):
            import_donor_file(
                obj_toctou_dir / "material.obj", out_mtl_fail, after_stage_hook=mutate_mtl
            )
        self.assertFalse(out_mtl_fail.exists())

        # Existing output directory must never be overwritten.
        existing = self.root / "donor" / "import-001"
        existing.mkdir(parents=True)
        sentinel = existing / "keep.txt"
        sentinel.write_text("immutable", encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "already exists"):
            import_donor_file(FIXTURES / "plain.stl", existing)
        self.assertEqual(sentinel.read_text(encoding="utf-8"), "immutable")

        # Over-budget STL (> 139,810 triangles -> > 512 MiB at 1280 B/corner) refuses before allocation.
        # Build a binary STL with 140,000 triangles (~7 MB on disk, > 512 MiB reserved corners).
        big_stl = self.root / "over_budget.stl"
        tri_count = 140_000
        one_tri = struct.pack("<12fH", 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0)
        big_stl.write_bytes(b"\x00" * 80 + struct.pack("<I", tri_count) + one_tri * tri_count)
        with self.assertRaisesRegex(DonorFileImportError, "budget"):
            import_donor_file(big_stl, self.root / "donor" / "import-big")
        self.assertFalse((self.root / "donor" / "import-big").exists())

    def test_blender_launcher_requires_5_2_2_and_exact_flags(self) -> None:
        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender-binary")

        # Exact command order before input load.
        cmd = build_blender_command(
            fake_blender, self.root / "staged.blend", self.root / "cfg.json", load_blend=True
        )
        self.assertEqual(
            cmd[:7],
            [
                str(fake_blender),
                "--background",
                "--factory-startup",
                "--disable-autoexec",
                "--offline-mode",
                "-t",
                BLENDER_THREADS,
            ],
        )
        self.assertEqual(cmd[7], str(self.root / "staged.blend"))
        self.assertEqual(
            PINNED_OPERATORS,
            {
                ".gltf": "import_scene.gltf",
                ".glb": "import_scene.gltf",
                ".obj": "wm.obj_import",
                ".stl": "wm.stl_import",
                ".fbx": "import_scene.fbx",
            },
        )

        # Reject 4.2 and other 5.x builds; accept ONLY 5.2.2 as allowed qualification target.
        # Assert EVERY subprocess.run call passes the full safety flags, including --version.
        expected_version_cmd = [str(fake_blender), *BLENDER_SAFETY_FLAGS, "--version"]
        for bad_ver in ("Blender 4.2.0\n", "Blender 5.1.0\n", "Blender 5.2.1\n", "Blender 5.3.0\n"):
            with mock.patch("donor_blender_import.subprocess.run") as run_mock:
                run_mock.return_value = mock.Mock(returncode=0, stdout=bad_ver, stderr="")
                with self.assertRaisesRegex(BlenderImportError, QUALIFIED_BLENDER_VERSION_TEXT):
                    qualify_blender(fake_blender)
                self.assertEqual(run_mock.call_args[0][0], expected_version_cmd)

        with mock.patch("donor_blender_import.subprocess.run") as run_mock:
            run_mock.return_value = mock.Mock(returncode=0, stdout="Blender 5.2.2\n", stderr="")
            version, sha = qualify_blender(fake_blender)
            self.assertEqual(version, "5.2.2")
            self.assertEqual(len(sha), 64)
            self.assertEqual(run_mock.call_args[0][0], expected_version_cmd)

        # TimeoutExpired on --version.
        with mock.patch(
            "donor_blender_import.subprocess.run",
            side_effect=subprocess.TimeoutExpired(expected_version_cmd, 30),
        ):
            with self.assertRaisesRegex(BlenderImportError, "deadline"):
                qualify_blender(fake_blender)

        # Nonzero exit on --version.
        with mock.patch("donor_blender_import.subprocess.run") as run_mock:
            run_mock.return_value = mock.Mock(returncode=2, stdout="", stderr="broken")
            with self.assertRaisesRegex(BlenderImportError, "exit 2"):
                qualify_blender(fake_blender)

        # run_blender_import: assert safety flags on BOTH version and import calls, plus
        # TimeoutExpired, nonzero exit, and missing output failures.
        stage_dir = self.root / "blender_stage"
        stage_dir.mkdir()
        dummy_input = stage_dir / "model.fbx"
        dummy_input.write_bytes(b"placeholder")

        # TimeoutExpired on import.
        with mock.patch(
            "donor_blender_import.subprocess.run",
            side_effect=[
                mock.Mock(returncode=0, stdout="Blender 5.2.2\n", stderr=""),
                subprocess.TimeoutExpired(["blender"], 300),
            ],
        ) as run_mock:
            with self.assertRaisesRegex(BlenderImportError, "deadline"):
                run_blender_import(fake_blender, dummy_input, stage_dir, ".fbx")
            self.assertEqual(run_mock.call_args_list[0][0][0], expected_version_cmd)
            self.assertEqual(
                run_mock.call_args_list[1][0][0][:7], [str(fake_blender), *BLENDER_SAFETY_FLAGS]
            )

        # Nonzero exit on import.
        with mock.patch(
            "donor_blender_import.subprocess.run",
            side_effect=[
                mock.Mock(returncode=0, stdout="Blender 5.2.2\n", stderr=""),
                mock.Mock(returncode=1, stdout="", stderr=""),
            ],
        ):
            with self.assertRaisesRegex(BlenderImportError, "exited with code 1"):
                run_blender_import(fake_blender, dummy_input, stage_dir, ".fbx")

        # Missing exterior.glb / metadata after exit 0.
        with mock.patch(
            "donor_blender_import.subprocess.run",
            side_effect=[
                mock.Mock(returncode=0, stdout="Blender 5.2.2\n", stderr=""),
                mock.Mock(returncode=0, stdout="", stderr=""),
            ],
        ):
            with self.assertRaisesRegex(BlenderImportError, "without producing"):
                run_blender_import(fake_blender, dummy_input, stage_dir, ".fbx")

        # Missing importer operator and missing UV operator fail closed inside Blender helper.
        fake_bpy = types.SimpleNamespace(ops=types.SimpleNamespace(import_scene=types.SimpleNamespace(), uv=types.SimpleNamespace()))
        with mock.patch.dict(sys.modules, {"bpy": fake_bpy}):
            with self.assertRaisesRegex(RuntimeError, "import_scene.fbx"):
                _blender_resolve_operator("import_scene.fbx")
            with self.assertRaisesRegex(RuntimeError, "uv.smart_project"):
                _blender_apply_uv_smart_project([])

        # Unregistered operator (get_rna_type raises) also fails closed.
        class _BrokenOp:
            def get_rna_type(self) -> None:
                raise RuntimeError("not registered")

        fake_bpy_unreg = types.SimpleNamespace(
            ops=types.SimpleNamespace(import_scene=types.SimpleNamespace(fbx=_BrokenOp()))
        )
        with mock.patch.dict(sys.modules, {"bpy": fake_bpy_unreg}):
            with self.assertRaisesRegex(RuntimeError, "not registered"):
                _blender_resolve_operator("import_scene.fbx")

    def test_fbx_static_dependency_scan_and_fail_closed_before_blender(self) -> None:
        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender")

        # 1. Untextured valid binary FBX (v7400 and v7500) passes static scan cleanly.
        for ver in (7400, 7500):
            with self.subTest(untextured_version=ver):
                fbx_dir = self.root / f"fbx_untex_{ver}"
                fbx_dir.mkdir()
                fbx_file = fbx_dir / "mech.fbx"
                fbx_file.write_bytes(
                    _build_fbx_binary(
                        [("FBXHeaderExtension", [], [("FBXVersion", [("I", ver)], [])])],
                        version=ver,
                    )
                )
                deps, tex_refs = _discover_fbx_dependencies(fbx_file)
                self.assertEqual(deps, [(fbx_file, "mech.fbx")])
                self.assertEqual(tex_refs, [])

        # 2. Binary FBX with approved relative texture sidecar discovers and stages it.
        rel_dir = self.root / "fbx_rel_ok"
        (rel_dir / "tex").mkdir(parents=True)
        (rel_dir / "tex" / "hull.png").write_bytes(b"PNG-fbx-hull")
        rel_fbx = rel_dir / "mech.fbx"
        rel_fbx.write_bytes(
            _build_fbx_binary(
                [
                    (
                        "Objects",
                        [],
                        [
                            (
                                "Texture",
                                [],
                                [
                                    ("RelativeFilename", [("S", "tex/hull.png")], []),
                                    ("FileName", [("S", "tex/hull.png")], []),
                                ],
                            )
                        ],
                    )
                ],
                version=7400,
            )
        )
        deps, tex_refs = _discover_fbx_dependencies(rel_fbx)
        self.assertEqual(sorted(r for _, r in deps), ["mech.fbx", "tex/hull.png"])
        self.assertEqual(tex_refs, [("tex/hull.png", "base-color", "fbx_material")])

        # 3. ASCII FBX with approved relative texture sidecar discovers it.
        ascii_dir = self.root / "fbx_ascii_ok"
        (ascii_dir / "maps").mkdir(parents=True)
        (ascii_dir / "maps" / "arm.png").write_bytes(b"PNG-ascii")
        ascii_fbx = ascii_dir / "mech.fbx"
        ascii_fbx.write_text(
            '; FBX 7.4.0 project file\n'
            'FBXHeaderExtension: {\n}\n'
            'Objects: {\n'
            '    RelativeFilename: "maps/arm.png"\n'
            '}\n',
            encoding="utf-8",
        )
        deps_a, _ = _discover_fbx_dependencies(ascii_fbx)
        self.assertEqual(sorted(r for _, r in deps_a), ["maps/arm.png", "mech.fbx"])

        # 4. Malicious / unsupported FBX files MUST fail closed WITHOUT ever spawning Blender.
        bad_cases: list[tuple[str, bytes, str]] = [
            (
                "bin_abs_win",
                _build_fbx_binary([("FileName", [("S", "C:/Windows/win.ini")], [])]),
                "Absolute",
            ),
            (
                "bin_abs_posix",
                _build_fbx_binary([("FileName", [("S", "/etc/passwd")], [])]),
                "Absolute",
            ),
            (
                "bin_unc",
                _build_fbx_binary([("FileName", [("S", r"\\server\share\tex.png")], [])]),
                "Absolute",
            ),
            (
                "bin_url",
                _build_fbx_binary([("FileName", [("S", "https://example.com/tex.png")], [])]),
                "External",
            ),
            (
                "bin_traversal",
                _build_fbx_binary([("RelativeFilename", [("S", "../outside.png")], [])]),
                "traversal",
            ),
            (
                "bin_xref",
                _build_fbx_binary([("XRef", [], [])]),
                "external FBX reference",
            ),
            (
                "bin_bad_version",
                _build_fbx_binary([], version=6100),
                "Unsupported binary FBX version",
            ),
            (
                "bin_bad_compression",
                _build_fbx_binary(
                    [("Vertices", [("f_array", (1, 2, b"\x00\x00\x00\x00"))], [])]
                ),
                "Unsupported FBX array compression",
            ),
            (
                "bin_truncated",
                _build_fbx_binary([("Objects", [], [])], include_sentinel=False),
                "Truncated binary FBX",
            ),
            (
                "corrupt_magic",
                b"\x1f\x8b\x08\x00not-an-fbx",
                "Unsupported FBX",
            ),
            (
                "ascii_traversal",
                b'; FBX 7.4.0\nFBXHeaderExtension: {}\nFileName: "../secret.png"\n',
                "traversal",
            ),
            (
                "ascii_abs",
                b'; FBX 7.4.0\nFBXHeaderExtension: {}\nP: "FileName", "KString", "", "", "C:/secret.png"\n',
                "Absolute",
            ),
        ]
        for name, payload, pattern in bad_cases:
            with self.subTest(bad_fbx=name):
                case_dir = self.root / f"fbx_bad_{name}"
                case_dir.mkdir()
                bad_fbx = case_dir / "bad.fbx"
                bad_fbx.write_bytes(payload)
                with mock.patch("donor_blender_import.subprocess.run") as run_mock:
                    with self.assertRaisesRegex(DonorFileImportError, pattern):
                        import_donor_file(
                            bad_fbx, self.root / "donor" / f"fbx-{name}", blender=fake_blender
                        )
                    run_mock.assert_not_called()

    def test_texture_relative_paths_case_collisions_and_omission_accuracy(self) -> None:
        # 1. Two textures with same basename in different subdirs (a/red.png and b/red.png)
        # MUST NOT overwrite each other; both are preserved with distinct hashes.
        tex_dir = self.root / "obj_same_basename"
        (tex_dir / "a").mkdir(parents=True)
        (tex_dir / "b").mkdir(parents=True)
        (tex_dir / "a" / "red.png").write_bytes(b"PNG-A-RED")
        (tex_dir / "b" / "red.png").write_bytes(b"PNG-B-RED-DIFFERENT")
        (tex_dir / "mats.mtl").write_text(
            "newmtl mat_a\nKd 1 0 0\nmap_Kd a/red.png\n"
            "newmtl mat_b\nKd 0 1 0\nmap_Kd b/red.png\n",
            encoding="utf-8",
        )
        (tex_dir / "model.obj").write_text(
            "mtllib mats.mtl\n"
            "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
            "vt 0 0\nvt 1 0\nvt 0 1\n"
            "usemtl mat_a\nf 1/1 2/2 3/3\n"
            "usemtl mat_b\nf 1/1 2/2 3/3\n",
            encoding="utf-8",
        )
        out_tex = self.root / "donor" / "tex-subpaths"
        res_tex = import_donor_file(tex_dir / "model.obj", out_tex)
        doc_tex = json.loads(Path(res_tex["import"]).read_text(encoding="utf-8"))
        tex_paths = sorted(entry["path"] for entry in doc_tex["textures"].values())
        self.assertEqual(tex_paths, ["textures/a/red.png", "textures/b/red.png"])
        self.assertEqual((out_tex / "textures" / "a" / "red.png").read_bytes(), b"PNG-A-RED")
        self.assertEqual(
            (out_tex / "textures" / "b" / "red.png").read_bytes(), b"PNG-B-RED-DIFFERENT"
        )

        # 2. Case-insensitive dependency/texture collision MUST be refused.
        coll_dir = self.root / "obj_case_collision"
        (coll_dir / "a").mkdir(parents=True)
        (coll_dir / "a" / "Red.png").write_bytes(b"PNG-CASE")
        (coll_dir / "mats.mtl").write_text(
            "newmtl m1\nmap_Kd a/Red.png\nnewmtl m2\nmap_Kd a/red.png\n", encoding="utf-8"
        )
        (coll_dir / "model.obj").write_text(
            "mtllib mats.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl m1\nf 1 2 3\n",
            encoding="utf-8",
        )
        with self.assertRaisesRegex(DonorFileImportError, "Case collision"):
            import_donor_file(coll_dir / "model.obj", self.root / "donor" / "tex-case-fail")

        # Mixed UV coverage must report the missing batch while retaining supplied UVs.
        mixed = self.root / "mixed.obj"
        mixed.write_text("v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl first\nf 1/1 2/2 3/3\nusemtl second\nf 1 2 3\n")
        mixed_result = import_donor_file(mixed, self.root / "mixed-run")
        mixed_report = json.loads(Path(mixed_result["import"]).read_text())
        self.assertIn("no_uvs", mixed_report["omissions"])
        mixed_reader = Glb(Path(mixed_result["exterior"]))
        self.assertIn("TEXCOORD_0", mixed_reader.doc["meshes"][0]["primitives"][0]["attributes"])

        # 3. glTF without TEXCOORD_0 and without materials accurately records no_uvs & no_materials.
        no_uv_dir = self.root / "gltf_no_uv_no_mat"
        no_uv_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", no_uv_dir / "rigid.bin")
        raw_gltf = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        raw_gltf.pop("materials", None)
        for mesh in raw_gltf["meshes"]:
            for prim in mesh["primitives"]:
                prim["attributes"].pop("TEXCOORD_0", None)
                prim.pop("material", None)
        (no_uv_dir / "bare.gltf").write_text(json.dumps(raw_gltf), encoding="utf-8")
        out_bare = self.root / "donor" / "gltf-bare"
        res_bare = import_donor_file(no_uv_dir / "bare.gltf", out_bare)
        doc_bare = json.loads(Path(res_bare["import"]).read_text(encoding="utf-8"))
        self.assertIn("no_uvs", doc_bare["omissions"])
        self.assertIn("no_materials", doc_bare["omissions"])

        # 4. STL with uv_generation="none" omits TEXCOORD_0 from exterior.glb and records no_uvs.
        out_stl_nouv = self.root / "donor" / "stl-nouv"
        res_stl = import_donor_file(FIXTURES / "plain.stl", out_stl_nouv, uv_generation="none")
        doc_stl = json.loads(Path(res_stl["import"]).read_text(encoding="utf-8"))
        self.assertIn("no_uvs", doc_stl["omissions"])
        glb_reader = Glb(Path(res_stl["exterior"]))
        for mesh in glb_reader.doc["meshes"]:
            for prim in mesh["primitives"]:
                self.assertNotIn("TEXCOORD_0", prim["attributes"])

        # 5. Blender GLB without UVs/materials/units accurately records all three omissions.
        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender")
        fbx_dir = self.root / "fbx_omissions"
        fbx_dir.mkdir()
        fbx_file = fbx_dir / "bare.fbx"
        fbx_file.write_bytes(_build_fbx_binary([("FBXHeaderExtension", [], [])], version=7400))

        def fake_run_blender(
            _exe: Path, _inp: Path, staging_dir: Path, _ext: str, **_kwargs: object
        ) -> dict[str, object]:
            shutil.copyfile(Path(res_bare["exterior"]), staging_dir / "exterior.glb")
            return {
                "units": 1.0,
                "unit_system": "NONE",
                "units_valid": False,
                "had_source_uvs": False,
                "has_uvs": False,
                "had_source_materials": False,
                "blender_version": "5.2.2",
                "blender_sha256": "a" * 64,
            }

        with mock.patch("donor_file_import.run_blender_import", side_effect=fake_run_blender):
            out_blend_om = self.root / "donor" / "fbx-bare"
            res_fbx = import_donor_file(fbx_file, out_blend_om, blender=fake_blender)
        doc_fbx = json.loads(Path(res_fbx["import"]).read_text(encoding="utf-8"))
        self.assertIn("no_uvs", doc_fbx["omissions"])
        self.assertIn("no_materials", doc_fbx["omissions"])
        self.assertIn("unreliable_units", doc_fbx["omissions"])

    def test_missing_attributes_keep_topology_and_graph_validation(self):
        fixture = self.root / "incomplete"
        fixture.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", fixture / "rigid.bin")
        original = json.loads((FIXTURES / "rigid.gltf").read_text())
        for mesh in original["meshes"]:
            for primitive in mesh["primitives"]:
                primitive["attributes"].pop("TEXCOORD_0")
                primitive["attributes"].pop("NORMAL")
        for label, mutate, message in [
            ("lines", lambda d: d["meshes"][0]["primitives"][0].update(mode=1), "triangles"),
            ("cycle", lambda d: d["nodes"][0].update(children=[0]), "cycle"),
            ("extra_weights", lambda d: d["meshes"][0]["primitives"][0]["attributes"].update(WEIGHTS_1=0), "unsupported vertex"),
        ]:
            with self.subTest(label=label):
                document = json.loads(json.dumps(original))
                mutate(document)
                source = fixture / (label + ".gltf")
                source.write_text(json.dumps(document))
                with self.assertRaisesRegex(DonorFileImportError, message):
                    import_donor_file(source, self.root / label)
                self.assertFalse((self.root / label).exists())

        # Parent transforms and mesh instances must reach the persisted normalized preview.
        original["nodes"][0]["translation"] = [10, 20, 30]
        original["nodes"].append({"name": "SecondTorso", "mesh": 0, "translation": [-10, 0, 0]})
        original["scenes"][0]["nodes"].append(3)
        source = fixture / "transformed.gltf"
        source.write_text(json.dumps(original))
        result = import_donor_file(source, self.root / "transformed", uv_generation="box", plain_color=[0.2, 0.3, 0.4])
        report = json.loads(Path(result["import"]).read_text())
        preview = Path(result["import"]).parent / report["preview"]["path"]
        self.assertEqual(_sha256_file(preview), report["preview"]["sha256"])
        objects = {o["name"]: o for o in json.loads(preview.read_text())["objects"]}
        self.assertEqual(objects["Torso"]["vertices"][0]["position"], [10.0, 20.0, 32.0])
        self.assertEqual(objects["SecondTorso"]["vertices"][0]["position"], [-10.0, 0.0, 2.0])
        self.assertNotIn("no_uvs", report["omissions"])
        self.assertIn("generated_uvs", report["omissions"])

    def test_weights_are_normalized_in_neutral_bytes(self):
        fixture = self.root / "unnormalized"
        fixture.mkdir()
        document = json.loads((FIXTURES / "skinned.gltf").read_text())
        binary = bytearray((FIXTURES / "skinned.bin").read_bytes())
        accessor = document["accessors"][4]
        view = document["bufferViews"][accessor["bufferView"]]
        start = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        for index in range(accessor["count"]):
            struct.pack_into("<4f", binary, start + index * 16, 2.0, 6.0, 0.0, 0.0)
        (fixture / "skinned.bin").write_bytes(binary)
        (fixture / "weighted.gltf").write_text(json.dumps(document))
        first = import_donor_file(fixture / "weighted.gltf", self.root / "weighted")
        second = import_donor_file(Path(first["exterior"]), self.root / "weighted-glb")
        for result in (first, second):
            reader = Glb(Path(result["exterior"]))
            attributes = reader.doc["meshes"][0]["primitives"][0]["attributes"]
            weights = reader.accessor(attributes["WEIGHTS_0"], "VEC4")
            joints = reader.accessor(attributes["JOINTS_0"], "VEC4", (5123,))
            self.assertAlmostEqual(sum(weights[0]), 1.0)
            self.assertEqual(weights[0], [0.75, 0.25, 0.0, 0.0])
            self.assertEqual(joints[0][:2], [1, 0])

    def test_text_parser_reserves_before_expansion(self):
        import donor_file_import as importer
        from mech_model_converter.data import Budget, ConversionError
        # A tiny real budget must stop at the facet header, before reading any vertices.
        read_lines = []
        original_lines = importer._text_lines
        def tracked(path):
            for line in original_lines(path):
                read_lines.append(line)
                yield line
        with mock.patch("mech_model_converter.data.MAX_ALLOCATION_BYTES", 1):
            with mock.patch.object(importer, "_text_lines", tracked):
                with self.assertRaisesRegex(ConversionError, "budget"):
                    importer._parse_stl_triangles(FIXTURES / "plain.stl", Budget())
        self.assertFalse(any(line.strip().startswith("vertex") for line in read_lines))
        vertex_only = self.root / "unused.obj"
        vertex_only.write_text("v 0 0 0\n" * 100)
        with mock.patch("mech_model_converter.data.MAX_ALLOCATION_BYTES", 2048):
            with self.assertRaisesRegex(ConversionError, "budget"):
                importer._import_obj_to_glb(vertex_only, {}, Budget(), None, None)


    def test_gltf_image_sidecar_is_embedded_and_bound_to_material(self):
        import zlib
        fixture = self.root / "image-sidecar"
        fixture.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", fixture / "rigid.bin")
        def png_chunk(kind, payload):
            return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))
        png = b"\x89PNG\r\n\x1a\n"
        png += png_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0))
        png += png_chunk(b"IDAT", zlib.compress(b"\x00\xff\x00\x00"))
        png += png_chunk(b"IEND", b"")
        (fixture / "red.png").write_bytes(png)
        document = json.loads((FIXTURES / "rigid.gltf").read_text())
        document["images"] = [{"uri": "red.png"}]
        document["textures"] = [{"source": 0}]
        document["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
        source = fixture / "image.gltf"
        source.write_text(json.dumps(document))
        result = import_donor_file(source, self.root / "image-run")
        reader = Glb(Path(result["exterior"]))
        self.assertNotIn("uri", reader.doc["images"][0])
        blob, _ = reader.view(reader.doc["images"][0]["bufferView"])
        self.assertEqual(bytes(blob), png)
        report = json.loads(Path(result["import"]).read_text())
        texture = next(iter(report["textures"].values()))
        self.assertEqual((texture["material"], texture["role"]), ("armor_main", "base-color"))
        self.assertEqual((Path(result["import"]).parent / texture["path"]).read_bytes(), png)


if __name__ == "__main__":
    unittest.main()
