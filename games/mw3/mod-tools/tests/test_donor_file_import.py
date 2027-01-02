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


def _leave_skin_unbound(document: dict) -> None:
    """Exercise metadata validation without the mesh reader rejecting an inconsistent bind first."""
    for node in document["nodes"]:
        node.pop("skin", None)
    for mesh in document["meshes"]:
        for primitive in mesh["primitives"]:
            primitive["attributes"].pop("JOINTS_0", None)
            primitive["attributes"].pop("WEIGHTS_0", None)


def _append_inverse_binds(document: dict, binary: bytearray, count: int) -> int:
    """Add explicit identity binds; the skinned fixture normally uses implicit identities."""
    start = len(binary)
    identity = [1.0 if row == col else 0.0 for col in range(4) for row in range(4)]
    binary.extend(struct.pack("<16f", *identity) * count)
    view_index = len(document["bufferViews"])
    document["bufferViews"].append({"buffer": 0, "byteOffset": start, "byteLength": count * 64})
    accessor_index = len(document["accessors"])
    document["accessors"].append(
        {"bufferView": view_index, "componentType": 5126, "count": count, "type": "MAT4"}
    )
    document["skins"][0]["inverseBindMatrices"] = accessor_index
    document["buffers"][0]["byteLength"] = len(binary)
    return start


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

    def encode_node(
        name: str, props: list[tuple[str, object]], children: list, start_offset: int
    ) -> bytes:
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
        self.assertEqual([e["path"] for e in doc_r["inputs"].values()], ["inputs/rigid_direct.glb"])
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
            (invalid_materials / "material.mtl").write_text(
                "newmtl hull_steel\nKd " + invalid + " 0 0\n"
            )
            with self.subTest(diffuse=invalid):
                with self.assertRaisesRegex(DonorFileImportError, "finite"):
                    import_donor_file(
                        invalid_materials / "material.obj", self.root / ("bad-colour-" + invalid)
                    )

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
            mtl_path.write_text(
                mtl_path.read_text(encoding="utf-8") + "\n# changed\n", encoding="utf-8"
            )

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
        fake_bpy = types.SimpleNamespace(
            ops=types.SimpleNamespace(
                import_scene=types.SimpleNamespace(), uv=types.SimpleNamespace()
            )
        )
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
            "; FBX 7.4.0 project file\n"
            "FBXHeaderExtension: {\n}\n"
            "Objects: {\n"
            '    RelativeFilename: "maps/arm.png"\n'
            "}\n",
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
                _build_fbx_binary([("Vertices", [("f_array", (1, 2, b"\x00\x00\x00\x00"))], [])]),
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
            "newmtl mat_a\nKd 1 0 0\nmap_Kd a/red.png\nnewmtl mat_b\nKd 0 1 0\nmap_Kd b/red.png\n",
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
        # Linux keeps both spellings as two files; Windows writes the same file again.
        (coll_dir / "a" / "red.png").write_bytes(b"PNG-CASE")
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
        mixed.write_text(
            "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl first\nf 1/1 2/2 3/3\nusemtl second\nf 1 2 3\n"
        )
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
            (
                "extra_weights",
                lambda d: d["meshes"][0]["primitives"][0]["attributes"].update(WEIGHTS_1=0),
                "unsupported vertex",
            ),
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
        result = import_donor_file(
            source, self.root / "transformed", uv_generation="box", plain_color=[0.2, 0.3, 0.4]
        )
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
            return (
                struct.pack(">I", len(payload))
                + kind
                + payload
                + struct.pack(">I", zlib.crc32(kind + payload))
            )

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

    def test_pre_blender_external_ref_refusals_for_glb_and_obj_mtl(self) -> None:
        # G2: GLB with external images[].uri or buffers[].uri must fail closed BEFORE Blender runs.
        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender")
        rigid_run = self.root / "gen_glb_for_g2"
        rigid_res = import_donor_file(FIXTURES / "rigid.gltf", rigid_run)
        raw_glb = Path(rigid_res["exterior"]).read_bytes()
        json_len = struct.unpack_from("<I", raw_glb, 12)[0]
        base_doc = json.loads(raw_glb[20 : 20 + json_len].decode("utf-8"))
        bin_chunk = raw_glb[20 + json_len + 8 :]

        def _build_glb_with(mutated_doc: dict) -> bytes:
            jb = bytearray(json.dumps(mutated_doc, separators=(",", ":")).encode("utf-8"))
            while len(jb) % 4:
                jb.append(0x20)
            return (
                struct.pack("<4sII", b"glTF", 2, 28 + len(jb) + len(bin_chunk))
                + struct.pack("<II", len(jb), 0x4E4F534A)
                + jb
                + struct.pack("<II", len(bin_chunk), 0x004E4942)
                + bin_chunk
            )

        def _fail_if_blender_called(*_args, **_kwargs):
            raise AssertionError("Blender subprocess must not be launched on rejected inputs")

        for label, mutate, pattern in (
            (
                "external_image_uri",
                lambda d: d.__setitem__("images", [{"uri": r"\\attacker\share\pwn.png"}]),
                "external images",
            ),
            (
                "external_buffer_uri",
                lambda d: d["buffers"][0].__setitem__("uri", "../outside.bin"),
                "embedded GLB buffers",
            ),
        ):
            with self.subTest(glb_case=label):
                doc = json.loads(json.dumps(base_doc))
                mutate(doc)
                bad_glb = self.root / f"ext_{label}.glb"
                bad_glb.write_bytes(_build_glb_with(doc))
                with mock.patch(
                    "donor_blender_import.subprocess.run", side_effect=_fail_if_blender_called
                ) as run_mock:
                    with self.assertRaisesRegex(DonorFileImportError, pattern):
                        import_donor_file(
                            bad_glb,
                            self.root / "donor" / f"bad-glb-{label}",
                            blender=fake_blender,
                            uv_generation="blender_smart_project",
                        )
                    run_mock.assert_not_called()

        # G2: OBJ with tab-separated mtllib and multi-file mtllib must fail closed BEFORE Blender.
        for label, mtllib_line in (
            ("tab_mtllib", "mtllib\ta.mtl"),
            ("multi_mtllib", "mtllib ok.mtl a.mtl"),
        ):
            with self.subTest(obj_mtllib=label):
                obj_dir = self.root / f"obj_g2_{label}"
                obj_dir.mkdir()
                (obj_dir / "ok.mtl").write_text("newmtl m0\nKd 1 0 0\n", encoding="utf-8")
                (obj_dir / "a.mtl").write_text(
                    "newmtl m1\nmap_Kd C:/secret.png\n", encoding="utf-8"
                )
                (obj_dir / "m.obj").write_text(
                    f"{mtllib_line}\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8"
                )
                with mock.patch(
                    "donor_blender_import.subprocess.run", side_effect=_fail_if_blender_called
                ) as run_mock:
                    with self.assertRaisesRegex(DonorFileImportError, "Absolute"):
                        import_donor_file(
                            obj_dir / "m.obj",
                            self.root / "donor" / f"bad-obj-{label}",
                            blender=fake_blender,
                            uv_generation="blender_smart_project",
                        )
                    run_mock.assert_not_called()

        # G2: Every previously ignored MTL map/file directive must fail closed BEFORE Blender.
        for directive in (
            "map_Ka",
            "map_Ks",
            "map_Ns",
            "map_d",
            "map_Pr",
            "map_Pm",
            "map_Ke",
            "bump",
            "norm",
            "disp",
            "decal",
            "refl",
        ):
            with self.subTest(mtl_directive=directive):
                mtl_dir = self.root / f"obj_g2_{directive}"
                mtl_dir.mkdir()
                (mtl_dir / "m.mtl").write_text(
                    f"newmtl m1\n{directive} C:/secret.png\n", encoding="utf-8"
                )
                (mtl_dir / "m.obj").write_text(
                    "mtllib m.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8"
                )
                with mock.patch(
                    "donor_blender_import.subprocess.run", side_effect=_fail_if_blender_called
                ) as run_mock:
                    with self.assertRaisesRegex(DonorFileImportError, "Absolute"):
                        import_donor_file(
                            mtl_dir / "m.obj",
                            self.root / "donor" / f"bad-mtl-{directive}",
                            blender=fake_blender,
                            uv_generation="blender_smart_project",
                        )
                    run_mock.assert_not_called()

    def test_duplicate_joint_weights_are_merged_before_sorting(self) -> None:
        # G3: joints=[1, 1, 0, 0] with weights=[0.3, 0.3, 0.4, 0.0] -> joint 1 is 0.6 (slot 0).
        from donor_file_import import _normalize_weights

        out_j, out_w = _normalize_weights([1, 1, 0, 0], [0.3, 0.3, 0.4, 0.0], "test")
        self.assertEqual(out_j[:2], [1, 0])
        self.assertAlmostEqual(out_w[0], 0.6, places=6)
        self.assertAlmostEqual(out_w[1], 0.4, places=6)
        self.assertEqual(out_j[2:], [0, 0])
        self.assertEqual(out_w[2:], [0.0, 0.0])

    def test_discovery_to_staging_main_file_mutation_is_refused(self) -> None:
        # G8: mutating the selected main file AFTER discovery reads it and BEFORE staging
        # must fail closed via the pre-discovery source hash check.
        import donor_file_import as importer

        case_dir = self.root / "g8_discovery_mut"
        case_dir.mkdir()
        obj_path = case_dir / "material.obj"
        shutil.copyfile(FIXTURES / "material.obj", obj_path)
        shutil.copyfile(FIXTURES / "material.mtl", case_dir / "material.mtl")

        real_discover = importer._discover_obj_dependencies
        mutated = False

        def mutating_discover(path: Path):
            nonlocal mutated
            res = real_discover(path)
            if not mutated:
                mutated = True
                obj_path.write_text(
                    obj_path.read_text(encoding="utf-8") + "\n# mutated after discovery\n",
                    encoding="utf-8",
                )
            return res

        out_dir = self.root / "donor" / "g8-discovery-mut"
        with mock.patch.object(
            importer, "_discover_obj_dependencies", side_effect=mutating_discover
        ):
            with self.assertRaisesRegex(
                DonorFileImportError, "changed between discovery and staging"
            ):
                import_donor_file(obj_path, out_dir)
        self.assertFalse(out_dir.exists())

    def test_post_stage_fbx_texture_refs_refresh_is_used(self) -> None:
        # G8: post-stage _discover_fbx_dependencies(staged_main) texture_refs must be captured
        # and used when publishing textures/.
        import donor_file_import as importer

        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender")
        rigid_res = import_donor_file(FIXTURES / "rigid.gltf", self.root / "g8_fbx_base")

        fbx_dir = self.root / "g8_fbx_refresh"
        (fbx_dir / "tex").mkdir(parents=True)
        (fbx_dir / "tex" / "hull.png").write_bytes(b"PNG-refreshed-fbx")
        fbx_path = fbx_dir / "mech.fbx"
        fbx_path.write_bytes(
            _build_fbx_binary(
                [
                    (
                        "Objects",
                        [],
                        [("Texture", [], [("RelativeFilename", [("S", "tex/hull.png")], [])])],
                    )
                ],
                version=7400,
            )
        )

        real_discover = importer._discover_fbx_dependencies
        calls = 0

        def wrapped_discover(path: Path):
            nonlocal calls
            calls += 1
            deps, tex_refs = real_discover(path)
            if calls == 1:
                # Simulate pre-stage scan returning empty texture_refs while still staging tex/hull.png.
                return deps, []
            return deps, tex_refs

        def fake_blender_ok(_exe, _inp, staging_dir, _ext, **_kw):
            shutil.copyfile(Path(rigid_res["exterior"]), staging_dir / "exterior.glb")
            return {
                "units": 1.0,
                "unit_system": "METRIC",
                "units_valid": True,
                "had_source_uvs": True,
                "has_uvs": True,
                "had_source_materials": True,
                "blender_version": "5.2.2",
                "blender_sha256": "a" * 64,
            }

        out_dir = self.root / "donor" / "g8-fbx-refresh"
        with (
            mock.patch.object(importer, "_discover_fbx_dependencies", side_effect=wrapped_discover),
            mock.patch("donor_file_import.run_blender_import", side_effect=fake_blender_ok),
        ):
            res = import_donor_file(fbx_path, out_dir, blender=fake_blender)
        self.assertEqual(calls, 2)
        report = json.loads(Path(res["import"]).read_text(encoding="utf-8"))
        tex_paths = [entry["path"] for entry in report["textures"].values()]
        self.assertIn("textures/tex/hull.png", tex_paths)
        self.assertEqual(
            (out_dir / "textures" / "tex" / "hull.png").read_bytes(), b"PNG-refreshed-fbx"
        )

    def test_fbx_provenance_and_media_relations_are_not_file_dependencies(self) -> None:
        texture = self.root / "authored.png"
        texture.write_bytes(b"authored-texture")
        provenance_name = "Original|ApplicationNativeFile"
        source_path = "C:/authoring/source.blend"

        def property_node(name, value, *, shifted=False):
            values = [name, "KString", "", ""]
            if shifted:
                values.append("")
            values.append(value)
            return ("P", [("S", value) for value in values], [])

        def header(properties):
            return (
                "FBXHeaderExtension",
                [],
                [("SceneInfo", [], [("Properties70", [], properties)])],
            )

        def ascii_header(properties):
            return (
                "; FBX 7.4.0\nFBXHeaderExtension: {\nSceneInfo: {\nProperties70: {\n"
                + properties
                + "}\n}\n}\n"
            )

        safe_properties = [property_node(provenance_name, source_path)]
        safe_ascii_properties = f'P: "{provenance_name}", "KString", "", "", "{source_path}"\n'
        safe_binary = _build_fbx_binary(
            [
                header(safe_properties),
                (
                    "Objects",
                    [],
                    [
                        (
                            "Texture",
                            [],
                            [
                                ("Media", [("S", "AuthoredPixels\x00\x01Video")], []),
                                ("RelativeFilename", [("S", "authored.png")], []),
                            ],
                        )
                    ],
                ),
            ]
        )
        safe_ascii = (
            ascii_header(safe_ascii_properties)
            + 'Objects: {\nTexture: 1, "Texture::paint", "" {\n'
            + 'Media: "Video::AuthoredPixels"\nRelativeFilename: "authored.png"\n}\n}\n'
        ).encode()
        for label, payload in (("binary", safe_binary), ("ascii", safe_ascii)):
            with self.subTest(safe=label):
                path = self.root / f"safe-{label}.fbx"
                path.write_bytes(payload)
                dependencies, references = _discover_fbx_dependencies(path)
                self.assertEqual(
                    [relative for _, relative in dependencies], [path.name, "authored.png"]
                )
                self.assertEqual(references, [("authored.png", "base-color", "fbx_material")])
                self.assertEqual(path.read_bytes(), payload)

        refusal_cases = []
        for name, shifted in (
            (provenance_name, True),
            ("UnknownProperty", False),
            ("FileName", False),
        ):
            node = property_node(name, source_path, shifted=shifted)
            line = (
                f'P: "{name}", "KString", "", "", '
                + ('"", ' if shifted else "")
                + f'"{source_path}"\n'
            )
            refusal_cases.extend(
                [
                    (
                        f"header-{name}-{shifted}-binary",
                        _build_fbx_binary([header([*safe_properties, node])]),
                    ),
                    (
                        f"header-{name}-{shifted}-ascii",
                        ascii_header(safe_ascii_properties + line).encode(),
                    ),
                ]
            )
        wrong_context = ("Objects", [], [("Texture", [], [("Properties70", [], safe_properties)])])
        refusal_cases.extend(
            [
                (
                    "wrong-provenance-context-binary",
                    _build_fbx_binary([header(safe_properties), wrong_context]),
                ),
                (
                    "wrong-provenance-context-ascii",
                    (
                        ascii_header(safe_ascii_properties)
                        + "Objects: {\nTexture: {\nProperties70: {\n"
                        + "; A quoted or commented brace must not change scope: }\n"
                        + 'P: "Comment", "KString", "", "", "}"\n'
                        + safe_ascii_properties
                        + "}\n}\n}\n"
                    ).encode(),
                ),
            ]
        )
        for field, value in (
            ("FileName", source_path),
            ("Filename", "../outside.png"),
            ("Media", source_path),
        ):
            refusal_cases.extend(
                [
                    (
                        f"image-{field}-binary",
                        _build_fbx_binary(
                            [
                                header(safe_properties),
                                (
                                    "Objects",
                                    [],
                                    [
                                        (
                                            "Video" if field == "Filename" else "Texture",
                                            [],
                                            [
                                                (field, [("S", value)], []),
                                            ],
                                        )
                                    ],
                                ),
                            ]
                        ),
                    ),
                    (
                        f"image-{field}-ascii",
                        (
                            ascii_header(safe_ascii_properties)
                            + f'Objects: {{\nTexture: {{\n{field}: "{value}"\n}}\n}}\n'
                        ).encode(),
                    ),
                ]
            )
        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender")
        for index, (label, payload) in enumerate(refusal_cases):
            with self.subTest(refused=label):
                path = self.root / f"refused-{index}.fbx"
                path.write_bytes(payload)
                output = self.root / "donor" / f"refused-{index}"
                with mock.patch("donor_blender_import.subprocess.run") as run_mock:
                    with self.assertRaises(DonorFileImportError):
                        import_donor_file(path, output, blender=fake_blender)
                    run_mock.assert_not_called()
                self.assertFalse(output.exists())

    def test_fbx_shifted_property_paths_and_blender_env_scrubbing(self) -> None:
        # M1: shifted P property positions in binary and ASCII FBX must fail closed before Blender.
        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender")
        shifted_bin = _build_fbx_binary(
            [
                (
                    "P",
                    [
                        ("S", "FileName"),
                        ("S", "KString"),
                        ("S", ""),
                        ("S", ""),
                        ("S", ""),
                        ("S", "C:/Users/victim/secret.png"),
                    ],
                    [],
                )
            ]
        )
        shifted_ascii = (
            b"; FBX 7.4.0\nFBXHeaderExtension: {}\n"
            b'P: "FileName", "KString", "", "", "", "C:/Users/victim/secret.png"\n'
        )
        for label, payload in (("bin_shifted", shifted_bin), ("ascii_shifted", shifted_ascii)):
            with self.subTest(case=label):
                case_dir = self.root / f"fbx_{label}"
                case_dir.mkdir()
                fbx_path = case_dir / "shifted.fbx"
                fbx_path.write_bytes(payload)
                with mock.patch("donor_blender_import.subprocess.run") as run_mock:
                    with self.assertRaisesRegex(DonorFileImportError, "Absolute"):
                        import_donor_file(
                            fbx_path, self.root / "donor" / f"fbx-{label}", blender=fake_blender
                        )
                    run_mock.assert_not_called()

        # M2: qualify_blender and run_blender_import scrub PYTHON* and BLENDER* env vars.
        stage_dir = self.root / "env_scrub_stage"
        stage_dir.mkdir()
        dummy_fbx = stage_dir / "m.fbx"
        dummy_fbx.write_bytes(b"placeholder")
        poison_env = {
            "PYTHONPATH": "C:/evil/py",
            "PYTHONHOME": "C:/evil/home",
            "BLENDER_SYSTEM_SCRIPTS": "C:/evil/scripts",
            "BLENDER_USER_SCRIPTS": "C:/evil/user",
        }
        with mock.patch.dict(os.environ, poison_env, clear=False):
            with mock.patch(
                "donor_blender_import.subprocess.run",
                side_effect=[
                    mock.Mock(returncode=0, stdout="Blender 5.2.2\n", stderr=""),
                    mock.Mock(returncode=1, stdout="", stderr=""),
                ],
            ) as run_mock:
                with self.assertRaises(BlenderImportError):
                    run_blender_import(fake_blender, dummy_fbx, stage_dir, ".fbx")
                self.assertEqual(len(run_mock.call_args_list), 2)
                for call in run_mock.call_args_list:
                    passed_env = call.kwargs.get("env")
                    self.assertIsInstance(passed_env, dict)
                    for key in passed_env:
                        self.assertFalse(
                            key.upper().startswith(("PYTHON", "BLENDER")),
                            f"Unscrubbed env var passed to Blender: {key}",
                        )

    def test_schema_bounds_units_and_matrices_refused(self) -> None:
        # G9/M3: units > 1e12 from Blender rejected; over-limit socket, world-rest, and
        # inverse-bind matrices rejected on the export path.
        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender")
        rigid_res = import_donor_file(FIXTURES / "rigid.gltf", self.root / "base_rigid")
        fbx_file = self.root / "units_test.fbx"
        fbx_file.write_bytes(_build_fbx_binary([("FBXHeaderExtension", [], [])], version=7400))

        def bad_units_blender(_exe, _inp, staging_dir, _ext, **_kw):
            shutil.copyfile(Path(rigid_res["exterior"]), staging_dir / "exterior.glb")
            return {
                "units": 1e13,
                "unit_system": "METRIC",
                "units_valid": True,
                "had_source_uvs": True,
                "has_uvs": True,
                "had_source_materials": True,
                "blender_version": "5.2.2",
                "blender_sha256": "a" * 64,
            }

        with mock.patch("donor_file_import.run_blender_import", side_effect=bad_units_blender):
            with self.assertRaisesRegex(DonorFileImportError, "Blender scene units must be finite"):
                import_donor_file(fbx_file, self.root / "donor" / "bad-units", blender=fake_blender)

        # Over-limit socket transform matrix (> 1e12).
        sock_dir = self.root / "over_limit_socket"
        sock_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", sock_dir / "rigid.bin")
        doc_sock = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        for node in doc_sock["nodes"]:
            if node.get("name") == "socket_weapon_left":
                node["translation"] = [2e12, 0.0, 0.0]
        (sock_dir / "sock.gltf").write_text(json.dumps(doc_sock), encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "exceed schema bound"):
            import_donor_file(sock_dir / "sock.gltf", self.root / "donor" / "over-limit-sock")

        # Over-limit joint world-rest matrix (> 1e12).
        rest_dir = self.root / "over_limit_rest"
        rest_dir.mkdir()
        shutil.copyfile(FIXTURES / "skinned.bin", rest_dir / "skinned.bin")
        doc_rest = json.loads((FIXTURES / "skinned.gltf").read_text(encoding="utf-8"))
        _leave_skin_unbound(doc_rest)
        j0 = doc_rest["skins"][0]["joints"][0]
        doc_rest["nodes"][j0]["translation"] = [2e12, 0.0, 0.0]
        (rest_dir / "rest.gltf").write_text(json.dumps(doc_rest), encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "exceed schema bound"):
            import_donor_file(rest_dir / "rest.gltf", self.root / "donor" / "over-limit-rest")

        # Over-limit joint inverseBindMatrices entry (> 1e12).
        ibm_dir = self.root / "over_limit_ibm"
        ibm_dir.mkdir()
        doc_ibm = json.loads((FIXTURES / "skinned.gltf").read_text(encoding="utf-8"))
        _leave_skin_unbound(doc_ibm)
        bin_ibm = bytearray((FIXTURES / "skinned.bin").read_bytes())
        ibm_start = _append_inverse_binds(doc_ibm, bin_ibm, len(doc_ibm["skins"][0]["joints"]))
        # Column-major MAT4 translation X is float index 12 (keeps affine bottom row [0,0,0,1]).
        struct.pack_into("<f", bin_ibm, ibm_start + 12 * 4, 2e12)
        (ibm_dir / "skinned.bin").write_bytes(bin_ibm)
        (ibm_dir / "ibm.gltf").write_text(json.dumps(doc_ibm), encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "exceed schema bound"):
            import_donor_file(ibm_dir / "ibm.gltf", self.root / "donor" / "over-limit-ibm")

    def test_schema_bounds_socket_count_over_1024_refused(self) -> None:
        # G9: >1024 sockets refused on export path.
        case_dir = self.root / "over_1024_sockets"
        case_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", case_dir / "rigid.bin")
        doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        base_len = len(doc["nodes"])
        for i in range(1025):
            doc["nodes"].append({"name": f"socket_{i:04d}"})
            doc["scenes"][0]["nodes"].append(base_len + i)
        (case_dir / "many_sockets.gltf").write_text(json.dumps(doc), encoding="utf-8")
        with self.assertRaisesRegex(DonorFileImportError, "Socket count exceeds schema limit"):
            import_donor_file(case_dir / "many_sockets.gltf", self.root / "donor" / "many-sockets")

    def test_unreferenced_malformed_skin_variants_refused(self) -> None:
        # G9: malformed unreferenced skins[0] variants must raise DonorFileImportError.
        base_doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        cases = [
            ("missing_joints", [{"inverseBindMatrices": 0}], "between 1 and 4096"),
            ("empty_joints", [{"joints": []}], "between 1 and 4096"),
            ("oversize_joints", [{"joints": [0] * 4097}], "between 1 and 4096"),
            ("invalid_joint_index", [{"joints": [999]}], "invalid or outside scene"),
            ("duplicate_joint_index", [{"joints": [0, 0]}], "duplicate joint node"),
            (
                "extensions_on_skin",
                [{"joints": [0], "extensions": {"EXT_bad": {}}}],
                "Unsupported or malformed",
            ),
        ]
        for label, skins_val, pattern in cases:
            with self.subTest(skin_case=label):
                case_dir = self.root / f"bad_skin_{label}"
                case_dir.mkdir()
                shutil.copyfile(FIXTURES / "rigid.bin", case_dir / "rigid.bin")
                doc = json.loads(json.dumps(base_doc))
                doc["skins"] = skins_val
                (case_dir / "m.gltf").write_text(json.dumps(doc), encoding="utf-8")
                with self.assertRaisesRegex(DonorFileImportError, pattern):
                    import_donor_file(
                        case_dir / "m.gltf", self.root / "donor" / f"bad-skin-{label}"
                    )

        # Inactive joint node (exists in nodes[] but not in active scene graph).
        with self.subTest(skin_case="inactive_joint"):
            case_dir = self.root / "bad_skin_inactive"
            case_dir.mkdir()
            shutil.copyfile(FIXTURES / "rigid.bin", case_dir / "rigid.bin")
            doc = json.loads(json.dumps(base_doc))
            orphan_idx = len(doc["nodes"])
            doc["nodes"].append({"name": "orphan_joint"})
            doc["skins"] = [{"joints": [orphan_idx]}]
            (case_dir / "m.gltf").write_text(json.dumps(doc), encoding="utf-8")
            with self.assertRaisesRegex(DonorFileImportError, "invalid or outside scene"):
                import_donor_file(case_dir / "m.gltf", self.root / "donor" / "bad-skin-inactive")

        # Unreferenced skin with inverseBindMatrices count mismatch.
        with self.subTest(skin_case="inverse_bind_count_mismatch"):
            case_dir = self.root / "bad_skin_ibm_count"
            case_dir.mkdir()
            doc = json.loads((FIXTURES / "skinned.gltf").read_text(encoding="utf-8"))
            _leave_skin_unbound(doc)
            binary = bytearray((FIXTURES / "skinned.bin").read_bytes())
            _append_inverse_binds(doc, binary, len(doc["skins"][0]["joints"]))
            (case_dir / "skinned.bin").write_bytes(binary)
            extra_idx = len(doc["nodes"])
            doc["nodes"].append({"name": "extra_joint"})
            doc["scenes"][0]["nodes"].append(extra_idx)
            doc["skins"][0]["joints"].append(extra_idx)
            (case_dir / "m.gltf").write_text(json.dumps(doc), encoding="utf-8")
            with self.assertRaisesRegex(DonorFileImportError, "inverseBindMatrices count mismatch"):
                import_donor_file(case_dir / "m.gltf", self.root / "donor" / "bad-skin-ibm")

    def test_projected_inputs_and_textures_path_prefix_length_refused(self) -> None:
        # G9: projected "textures/<rel>" and "inputs/<rel>" > 1024 chars refused
        # even when <rel> itself is <= 1024 chars (mocked ordinary-file check avoids OS MAX_PATH).
        import donor_file_import as importer

        long_rel = "/".join(["a" * 50] * 19) + "/" + "b" * 45 + ".png"
        self.assertEqual(len(long_rel), 1018)
        self.assertGreater(len(f"textures/{long_rel}"), 1024)
        self.assertGreater(len(f"inputs/{long_rel}"), 1024)

        with mock.patch.object(
            importer, "require_ordinary_local_file", side_effect=lambda p, _ctx: p
        ):
            with self.assertRaisesRegex(DonorFileImportError, "exceeds 1024"):
                importer._validate_relative_dep(long_rel, self.root, self.root, "test")

        stage_dir = self.root / "stage_long_input"
        stage_dir.mkdir()
        with self.assertRaisesRegex(DonorFileImportError, "exceeds 1024"):
            importer._stage_files_with_toctou_check([(self.root / "x.stl", long_rel)], stage_dir)

    def test_socket_filtering_and_mirrored_node_normals(self) -> None:
        # M6: plain organizational non-mesh nodes (like "SceneRoot") are NOT recorded as sockets.
        org_dir = self.root / "org_nodes"
        org_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", org_dir / "rigid.bin")
        doc_org = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        doc_org["nodes"].append({"name": "SceneRoot"})
        doc_org["scenes"][0]["nodes"].append(len(doc_org["nodes"]) - 1)
        (org_dir / "org.gltf").write_text(json.dumps(doc_org), encoding="utf-8")
        res_org = import_donor_file(org_dir / "org.gltf", self.root / "donor" / "org-run")
        report_org = json.loads(Path(res_org["import"]).read_text(encoding="utf-8"))
        self.assertNotIn("SceneRoot", report_org["sockets"])
        self.assertIn("socket_weapon_left", report_org["sockets"])

        # G11: mirrored node (det < 0) without NORMAL computes outward world geometric normal.
        mir_dir = self.root / "mirrored"
        mir_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", mir_dir / "rigid.bin")
        doc_mir = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        for mesh in doc_mir["meshes"]:
            for prim in mesh["primitives"]:
                prim["attributes"].pop("NORMAL", None)
        doc_mir["nodes"][0]["scale"] = [-1.0, 1.0, 1.0]
        (mir_dir / "mirrored.gltf").write_text(json.dumps(doc_mir), encoding="utf-8")
        res_mir = import_donor_file(mir_dir / "mirrored.gltf", self.root / "donor" / "mir-run")
        preview_mir = json.loads(
            (Path(res_mir["import"]).parent / "preview.json").read_text(encoding="utf-8")
        )
        torso_verts = next(o for o in preview_mir["objects"] if o["name"] == "Torso")["vertices"]
        p0, p1, p2 = (
            torso_verts[0]["position"],
            torso_verts[1]["position"],
            torso_verts[2]["position"],
        )
        ab = [p1[i] - p0[i] for i in range(3)]
        ac = [p2[i] - p0[i] for i in range(3)]
        expected_n = [
            ab[1] * ac[2] - ab[2] * ac[1],
            ab[2] * ac[0] - ab[0] * ac[2],
            ab[0] * ac[1] - ab[1] * ac[0],
        ]
        dot = sum(a * b for a, b in zip(torso_verts[0]["normal"], expected_n))
        self.assertGreater(dot, 0.0, "Mirrored node geometric normal pointed inward.")

    def test_uv_omission_accuracy_obj_partial_uv_stl_and_blender(self) -> None:
        # G10: OBJ without UVs and OBJ with partial UVs + uv_generation="box" report generated_uvs
        # and do NOT report no_uvs.
        partial_obj = self.root / "partial_uv.obj"
        partial_obj.write_text(
            "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\n"
            "usemtl with_uv\nf 1/1 2/2 3/3\n"
            "usemtl without_uv\nf 1 2 3\n",
            encoding="utf-8",
        )
        res_partial = import_donor_file(
            partial_obj, self.root / "donor" / "obj-partial-box", uv_generation="box"
        )
        doc_partial = json.loads(Path(res_partial["import"]).read_text(encoding="utf-8"))
        self.assertIn("generated_uvs", doc_partial["omissions"])
        self.assertNotIn("no_uvs", doc_partial["omissions"])

        # G10: STL with uv_generation="box" records generated_uvs and not no_uvs.
        stl_res = import_donor_file(FIXTURES / "plain.stl", self.root / "donor" / "stl-gen-uv")
        stl_doc = json.loads(Path(stl_res["import"]).read_text(encoding="utf-8"))
        self.assertIn("generated_uvs", stl_doc["omissions"])
        self.assertNotIn("no_uvs", stl_doc["omissions"])

        # G10: UV-less FBX via Blender mock: uv_generation="box" clears no_uvs and sets generated_uvs;
        # uv_generation="none" reports no_uvs and does not set generated_uvs.
        fake_blender = self.root / "blender.exe"
        fake_blender.write_bytes(b"fake-blender")
        no_uv_dir = self.root / "no_uv_base"
        no_uv_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", no_uv_dir / "rigid.bin")
        raw_gltf = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        for mesh in raw_gltf["meshes"]:
            for prim in mesh["primitives"]:
                prim["attributes"].pop("TEXCOORD_0", None)
        (no_uv_dir / "bare.gltf").write_text(json.dumps(raw_gltf), encoding="utf-8")
        bare_res = import_donor_file(no_uv_dir / "bare.gltf", self.root / "donor" / "bare-base")

        fbx_file = self.root / "nouv_box.fbx"
        fbx_file.write_bytes(_build_fbx_binary([("FBXHeaderExtension", [], [])], version=7400))

        def fake_blender_nouv(_exe, _inp, staging_dir, _ext, **_kw):
            shutil.copyfile(Path(bare_res["exterior"]), staging_dir / "exterior.glb")
            return {
                "units": 1.0,
                "unit_system": "METRIC",
                "units_valid": True,
                "had_source_uvs": False,
                "has_uvs": False,
                "had_source_materials": True,
                "blender_version": "5.2.2",
                "blender_sha256": "a" * 64,
            }

        with mock.patch("donor_file_import.run_blender_import", side_effect=fake_blender_nouv):
            res_box = import_donor_file(
                fbx_file, self.root / "donor" / "fbx-box", blender=fake_blender, uv_generation="box"
            )
            res_none = import_donor_file(
                fbx_file,
                self.root / "donor" / "fbx-none",
                blender=fake_blender,
                uv_generation="none",
            )
        doc_box = json.loads(Path(res_box["import"]).read_text(encoding="utf-8"))
        self.assertNotIn("no_uvs", doc_box["omissions"])
        self.assertIn("generated_uvs", doc_box["omissions"])
        doc_none = json.loads(Path(res_none["import"]).read_text(encoding="utf-8"))
        self.assertIn("no_uvs", doc_none["omissions"])
        self.assertNotIn("generated_uvs", doc_none["omissions"])

        # G10: Mixed Blender source materials/UVs in _blender_run report had_source_uvs=False,
        # had_source_materials=False, has_uvs=False (all, not any), while keeping export_texcoords=True.
        from donor_blender_import import _blender_run

        export_calls: list[dict] = []

        class _ExportOp:
            def get_rna_type(self) -> None:
                pass

            def __call__(self, **kwargs) -> None:
                export_calls.append(kwargs)
                Path(kwargs["filepath"]).write_bytes(b"glb-placeholder")

        mesh_with = types.SimpleNamespace(
            type="MESH",
            name="A_WithUvMat",
            data=types.SimpleNamespace(uv_layers=[object()], materials=[object()]),
        )
        mesh_without = types.SimpleNamespace(
            type="MESH",
            name="B_WithoutUvMat",
            data=types.SimpleNamespace(uv_layers=[], materials=[]),
        )
        fake_bpy = types.SimpleNamespace(
            data=types.SimpleNamespace(objects=[mesh_with, mesh_without]),
            context=types.SimpleNamespace(
                view_layer=types.SimpleNamespace(update=lambda: None),
                scene=types.SimpleNamespace(
                    objects=[mesh_with, mesh_without],
                    unit_settings=types.SimpleNamespace(system="METRIC", scale_length=1.0),
                ),
            ),
            ops=types.SimpleNamespace(
                export_scene=types.SimpleNamespace(gltf=_ExportOp()),
            ),
        )
        fake_mathutils = types.SimpleNamespace(
            Matrix=types.SimpleNamespace(Identity=lambda _n: None)
        )
        cfg_path = self.root / "blender_mixed_cfg.json"
        meta_out = self.root / "blender_mixed_meta.json"
        ext_out = self.root / "blender_mixed_ext.glb"
        cfg_path.write_text(
            json.dumps(
                {
                    "input": str(self.root / "dummy.blend"),
                    "source_ext": ".blend",
                    "operator": None,
                    "exterior_out": str(ext_out),
                    "metadata_out": str(meta_out),
                    "plain_color": None,
                    "uv_generation": "none",
                }
            ),
            encoding="utf-8",
        )
        with mock.patch.dict(sys.modules, {"bpy": fake_bpy, "mathutils": fake_mathutils}):
            _blender_run(cfg_path)
        meta = json.loads(meta_out.read_text(encoding="utf-8"))
        self.assertFalse(meta["had_source_uvs"])
        self.assertFalse(meta["had_source_materials"])
        self.assertFalse(meta["has_uvs"])
        self.assertEqual(len(export_calls), 1)
        self.assertTrue(export_calls[0]["export_texcoords"])

    def test_embedded_image_glb_succeeds_under_scaled_budget(self) -> None:
        # G12: Real valid embedded-image GLB (~128 KiB PNG) under a 1 MiB scaled allocation budget.
        # Old code charged 3x Glb(exterior_path, budget) (> 1.2 MiB, failing budget); new code
        # reuses the unchanged Glb reader (~450 KiB) and emits exact texture bytes and geometry.
        import zlib

        def png_chunk(kind: bytes, payload: bytes) -> bytes:
            return (
                struct.pack(">I", len(payload))
                + kind
                + payload
                + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
            )

        png_bytes = (
            b"\x89PNG\r\n\x1a\n"
            + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0))
            + png_chunk(b"IDAT", zlib.compress(b"\x00\x20\x80\xff"))
            + png_chunk(b"tEXt", b"pad\x00" + b"A" * (128 * 1024))
            + png_chunk(b"IEND", b"")
        )
        src_dir = self.root / "g12_build_src"
        src_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", src_dir / "rigid.bin")
        (src_dir / "albedo.png").write_bytes(png_bytes)
        gltf_doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        gltf_doc["images"] = [{"uri": "albedo.png"}]
        gltf_doc["textures"] = [{"source": 0}]
        gltf_doc["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
        (src_dir / "embedded.gltf").write_text(json.dumps(gltf_doc), encoding="utf-8")

        built = import_donor_file(src_dir / "embedded.gltf", self.root / "g12_built")
        glb_src = self.root / "embedded_128k.glb"
        shutil.copyfile(Path(built["exterior"]), glb_src)

        out_dir = self.root / "donor" / "g12-scaled-budget"
        with mock.patch("mech_model_converter.data.MAX_ALLOCATION_BYTES", 1024 * 1024):
            res = import_donor_file(glb_src, out_dir)
        self.assertTrue(res["ok"])
        report = json.loads(Path(res["import"]).read_text(encoding="utf-8"))
        tex_entry = next(iter(report["textures"].values()))
        self.assertEqual((out_dir / tex_entry["path"]).read_bytes(), png_bytes)
        preview = json.loads((out_dir / report["preview"]["path"]).read_text(encoding="utf-8"))
        self.assertEqual(sorted(o["name"] for o in preview["objects"]), ["LeftArm", "Torso"])

    def test_malformed_obj_and_stl_inputs_raise_donor_file_import_error(self) -> None:
        # G16/M5: malformed OBJ face index / vertex number / float32 overflow / UTF-8
        # and malformed ASCII STL numbers / UTF-8 must raise DonorFileImportError.
        cases: list[tuple[str, str, bytes]] = [
            ("obj_bad_vertex", "bad_v.obj", b"v 0 abc 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"),
            ("obj_bad_face_index", "bad_f.obj", b"v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1/bad 2 3\n"),
            ("obj_float32_overflow", "overflow.obj", b"v 1e39 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"),
            ("obj_bad_utf8", "bad_utf8.obj", b"\xff\xfe\xfdnot-utf8-obj"),
            (
                "stl_bad_ascii_normal",
                "bad_norm.stl",
                b"solid s\nfacet normal 0 bad 1\nouter loop\nvertex 0 0 0\n"
                b"vertex 1 0 0\nvertex 0 1 0\nendloop\nendfacet\nendsolid s\n",
            ),
            (
                "stl_bad_ascii_vertex",
                "bad_vert.stl",
                b"solid s\nfacet normal 0 0 1\nouter loop\nvertex 0 bad 0\n"
                b"vertex 1 0 0\nvertex 0 1 0\nendloop\nendfacet\nendsolid s\n",
            ),
            ("stl_bad_utf8", "bad_utf8.stl", b"\xff\xfe\xfdnot-utf8-stl"),
        ]
        for label, filename, payload in cases:
            with self.subTest(malformed=label):
                bad_path = self.root / filename
                bad_path.write_bytes(payload)
                with self.assertRaises(DonorFileImportError):
                    import_donor_file(bad_path, self.root / "donor" / f"malformed-{label}")

    def test_obj_names_with_spaces_preserved(self) -> None:
        # G16: OBJ o/g/usemtl preserve names containing spaces.
        space_dir = self.root / "space_mtl"
        space_dir.mkdir()
        (space_dir / "s.mtl").write_text("newmtl Hull Steel\nKd 0.5 0.5 0.5\n", encoding="utf-8")
        (space_dir / "s.obj").write_text(
            "mtllib s.mtl\n"
            "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
            "o Left Arm Assembly\nusemtl Hull Steel\nf 1 2 3\n"
            "g Upper Hull Plate\nusemtl Hull Steel\nf 1 2 3\n",
            encoding="utf-8",
        )
        res = import_donor_file(space_dir / "s.obj", self.root / "donor" / "space-mtl-run")
        scene = Glb(Path(res["exterior"])).scene(allow_missing_attributes=True)
        self.assertEqual(
            sorted(o["name"] for o in scene["objects"]), ["Left Arm Assembly", "Upper Hull Plate"]
        )
        self.assertTrue(all(o["material"] == "Hull Steel" for o in scene["objects"]))

    def test_fallback_material_name_collision_is_disambiguated(self) -> None:
        # G16: existing material named "donor_fallback_1" must not collide with generated fallback.
        coll_dir = self.root / "fallback_collision"
        coll_dir.mkdir()
        shutil.copyfile(FIXTURES / "rigid.bin", coll_dir / "rigid.bin")
        doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))
        doc["materials"] = [
            {
                "name": "donor_fallback_1",
                "pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.1, 0.1, 1.0]},
            }
        ]
        doc["meshes"][0]["primitives"][0]["material"] = 0
        doc["meshes"][1]["primitives"][0].pop("material", None)
        (coll_dir / "coll.gltf").write_text(json.dumps(doc), encoding="utf-8")

        res = import_donor_file(
            coll_dir / "coll.gltf",
            self.root / "donor" / "fallback-coll-run",
            plain_color=[0.2, 0.3, 0.4],
        )
        reader = Glb(Path(res["exterior"]))
        mat_names = [m["name"] for m in reader.doc["materials"]]
        self.assertEqual(len(mat_names), 2)
        self.assertEqual(len(set(mat_names)), 2)
        self.assertIn("donor_fallback_1", mat_names)
        self.assertIn("donor_fallback_1_2", mat_names)

    def test_blender_smart_uv_switches_to_object_mode_before_deselect(self) -> None:
        # G17: _blender_apply_uv_smart_project switches to OBJECT mode before DESELECT.
        calls: list[tuple[str, object]] = []

        class _SmartOp:
            def get_rna_type(self) -> None:
                pass

            def __call__(self) -> None:
                calls.append(("smart_project", None))

        fake_obj = types.SimpleNamespace(
            data=types.SimpleNamespace(uv_layers=[]),
            select_set=lambda v: calls.append(("select_set", v)),
        )
        fake_obj.data.uv_layers = type(
            "_UvLayers", (), {"__bool__": lambda s: False, "new": lambda s, name: None}
        )()
        fake_bpy = types.SimpleNamespace(
            context=types.SimpleNamespace(
                mode="EDIT_MESH",
                view_layer=types.SimpleNamespace(objects=types.SimpleNamespace(active=None)),
            ),
            ops=types.SimpleNamespace(
                uv=types.SimpleNamespace(smart_project=_SmartOp()),
                object=types.SimpleNamespace(
                    mode_set=lambda mode: calls.append(("mode_set", mode)),
                    select_all=lambda action: calls.append(("select_all", action)),
                ),
                mesh=types.SimpleNamespace(
                    select_all=lambda action: calls.append(("mesh_select_all", action))
                ),
            ),
        )
        with mock.patch.dict(sys.modules, {"bpy": fake_bpy}):
            _blender_apply_uv_smart_project([fake_obj])
        self.assertEqual(calls[0], ("mode_set", "OBJECT"))
        self.assertEqual(calls[1], ("select_all", "DESELECT"))

    def test_load_donor_import_request_refuses_reparse_point_with_valid_payload(self) -> None:
        # G19: valid donor-import-request-v1 JSON succeeds normally, but is refused when
        # the request file is a symlink/reparse point.
        from donor_import import load_donor_import_request

        req = self.root / "valid_req.json"
        req.write_text(
            json.dumps(
                {
                    "version": 1,
                    "source_kind": "file",
                    "input": str(FIXTURES / "plain.stl"),
                    "output": str(self.root / "donor" / "import-001"),
                }
            ),
            encoding="utf-8",
        )
        loaded = load_donor_import_request(req)
        self.assertEqual(loaded["version"], 1)

        with mock.patch("donor_blend_scan.is_reparse_or_link", return_value=True):
            with self.assertRaisesRegex(DonorFileImportError, "Linked or reparse"):
                load_donor_import_request(req)

    def test_validate_relative_dep_refuses_windows_trailing_dots_spaces_and_reserved_devices(
        self,
    ) -> None:
        # G19: importer relative path validator rejects trailing dots/spaces and Windows device names.
        import donor_file_import as importer

        for bad_rel in ("tex/a.png.", "tex/a.png ", "CON", "NUL.png", "sub/COM1.mtl", "LPT9.bin"):
            with self.subTest(rel=bad_rel):
                with self.assertRaisesRegex(DonorFileImportError, "reserved Windows"):
                    importer._validate_relative_dep(bad_rel, self.root, self.root, "test")

        # Public OBJ import path also refuses reserved device name in mtllib.
        obj_path = self.root / "bad_dev.obj"
        obj_path.write_text(
            "mtllib CON.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8"
        )
        with self.assertRaisesRegex(DonorFileImportError, "reserved Windows"):
            import_donor_file(obj_path, self.root / "donor" / "bad-dev-obj")

    def test_pack_gltf_to_glb_refuses_traversal_and_absolute_buffer_uri_directly(self) -> None:
        # M4: _pack_gltf_to_glb itself must refuse ../outside.bin and absolute local paths
        # even when the target file exists and discovery was bypassed.
        import donor_file_import as importer
        from mech_model_converter.data import Budget

        outside_bin = self.root / "outside.bin"
        outside_bin.write_bytes((FIXTURES / "rigid.bin").read_bytes())
        sub = self.root / "sub"
        sub.mkdir()
        base_doc = json.loads((FIXTURES / "rigid.gltf").read_text(encoding="utf-8"))

        for label, uri, pattern in (
            ("traversal", "../outside.bin", "traversal"),
            ("absolute", str(outside_bin), "Absolute"),
        ):
            with self.subTest(uri_case=label):
                doc = json.loads(json.dumps(base_doc))
                doc["buffers"][0]["uri"] = uri
                gltf_path = sub / f"{label}.gltf"
                gltf_path.write_text(json.dumps(doc), encoding="utf-8")
                with self.assertRaisesRegex(DonorFileImportError, pattern):
                    importer._pack_gltf_to_glb(gltf_path, Budget())

    def test_user_facing_messages_use_clean_utf8_without_mojibake(self) -> None:
        # G15/M8: exact UTF-8 ellipsis assertions (no mojibake).
        expected_phrase = "File > Set Blender\u2026"
        mojibake_markers = ("\u00c3", "\u00e2\u20ac", "\u00c2")

        with self.assertRaises(BlenderImportError) as ctx_none:
            qualify_blender(None)
        self.assertIn(expected_phrase, str(ctx_none.exception))
        for marker in mojibake_markers:
            self.assertNotIn(marker, str(ctx_none.exception))

        with self.assertRaises(BlenderImportError) as ctx_missing:
            qualify_blender(self.root / "no-such-blender.exe")
        self.assertIn(expected_phrase, str(ctx_missing.exception))
        for marker in mojibake_markers:
            self.assertNotIn(marker, str(ctx_missing.exception))

        with self.assertRaises(DonorFileImportError) as ctx_import:
            import_donor_file(
                FIXTURES / "plain.stl",
                self.root / "donor" / "utf8-check",
                uv_generation="blender_smart_project",
                blender=None,
            )
        self.assertIn(expected_phrase, str(ctx_import.exception))
        for marker in mojibake_markers:
            self.assertNotIn(marker, str(ctx_import.exception))


if __name__ == "__main__":
    unittest.main()
