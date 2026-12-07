"""Authored fixtures for conversion, input failures and offline packaging."""

import argparse
import copy
import hashlib
import importlib.util
import json
import math
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
from zipfile import BadZipFile, LargeZipFile, ZipFile

import numpy as np

STUDIO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(STUDIO))
import build_firepoint_pack as builder
from pack_builder import OutputExistsError, UnsafeSourceError

# Mod Tools also has a package_studio.py; select the exact entry point rather
# than relying on sys.path side effects or the order of test discovery.
_spec = importlib.util.spec_from_file_location(
    "firepoint_studio_package", STUDIO / "package_studio.py"
)
packager = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(packager)


def node(name, parents, children, transform, model_index=-1):
    return {
        "name": name,
        "parent_indices": parents,
        "child_indices": children,
        "model_index": model_index,
        "data": {"Object3d": {"transform": transform}},
    }


def donor_bytes(name="torso"):
    data = bytearray(64 + 196 + 160)
    data[:8] = b"BWMESH4\0"
    struct.pack_into("<4I", data, 8, 1, 1, 1, 0)
    data[260:292] = name.encode("ascii").ljust(32, b"\0")
    struct.pack_into("<16d", data, 292, 1, 0, 0, 4, 0, 3, 0, 6, 0, 0, 1, -1, 0, 0, 0, 1)
    return bytes(data)


class SceneFixture(unittest.TestCase):
    def setUp(self):
        translated = {
            "RotateTranslateScale": {
                "translate": {"x": 1, "y": -2, "z": 3},
                "scale": {"x": 2, "y": 3, "z": 4},
                "rotate": {"x": math.pi / 2, "y": 0, "z": math.pi / 2},
                "original": None,
            }
        }
        self.model = {
            "nodes": [
                node("Torso", [], [1], "Initial", 0),
                node("arm_parent", [0], [2, 3], translated, 1),
                node("firepoint01", [1], [], copy.deepcopy(translated)),
                node("firepoint02", [1], [], "Initial"),
            ],
            "models": [{"id": 1}],
        }
        self.refs = {"torso": np.array([[1, 0, 0, 4], [0, 3, 0, 6], [0, 0, 1, -1], [0, 0, 0, 1]])}


class FirepointTests(SceneFixture):
    def test_preserved_native_matrix_controls_marker_position(self):
        # The native JSON reader uses `original` instead of recomputed Euler
        # fields. Both the owning part and marker can carry that exact matrix.
        original = {
            f"r{col}{row}": value
            for row, values in enumerate([[1, 0, 0, 1], [0, 1, 0, 2], [0, 0, 1, 3]])
            for col, value in enumerate(values)
        }
        self.model["nodes"][1]["data"]["Object3d"]["transform"]["RotateTranslateScale"][
            "original"
        ] = dict(original)
        marker = self.model["nodes"][2]["data"]["Object3d"]["transform"]["RotateTranslateScale"]
        marker["original"] = dict(original)
        # Local (2,-1,.5) -> parent (3,1,3.5) -> axes (-3.5,-3,1)
        # -> donor (.5,-3,0). Euler fields intentionally disagree with original.
        updated, _ = builder.update_positions(self.model, {"firepoint01": [0.5, -3, 0]}, self.refs)
        result = updated["nodes"][2]["data"]["Object3d"]["transform"]["RotateTranslateScale"]
        np.testing.assert_allclose(list(result["translate"].values()), [2, -1, 0.5])
        np.testing.assert_allclose([result["original"][f"r3{i}"] for i in range(3)], [2, -1, 0.5])
        for key in original.keys() - {"r30", "r31", "r32"}:
            self.assertEqual(result["original"][key], original[key])
        self.assertEqual(marker["original"], original)

    def test_transform_and_preserve_unrelated_fields(self):
        original = copy.deepcopy(self.model)
        # Hand calculation: (2,-1,.5) -> scale (4,-3,2) -> Rx (4,-2,-3)
        # -> Rz (2,4,-3) -> translate (3,2,0) -> axes (0,-3,2)
        # -> donor scale/translate (4,-3,1). No production math builds the input.
        updated, mounts = builder.update_positions(
            self.model, {"firepoint01": [4, -3, 1]}, self.refs
        )
        result = updated["nodes"][2]["data"]["Object3d"]["transform"]["RotateTranslateScale"]
        np.testing.assert_allclose(list(result["translate"].values()), [2, -1, 0.5])
        self.assertEqual(mounts, {"firepoint01": ("arm_parent", "torso")})
        self.assertEqual(self.model, original)
        self.assertEqual(updated["nodes"][3], original["nodes"][3])
        self.assertEqual(updated["models"], original["models"])
        old = original["nodes"][2]["data"]["Object3d"]["transform"]["RotateTranslateScale"]
        for field in ("rotate", "scale", "original"):
            self.assertEqual(result[field], old[field])

    def test_matrix_and_initial_transforms(self):
        matrix = {
            f"r{col}{row}": value
            for row, values in enumerate([[2, 1, 0, 1], [0, 3, 0, -2], [0, 0, 4, 3]])
            for col, value in enumerate(values)
        }
        self.model["nodes"][1]["data"]["Object3d"]["transform"] = {"Matrix": matrix}
        self.model["nodes"][2]["data"]["Object3d"]["transform"] = {"Matrix": dict(matrix)}
        for index in (2, 3):
            with self.subTest(index=index):
                # Parent: (2,-1,.5) -> (4,-5,5); axes -> (-5,-4,-5);
                # donor -> (-1,-6,-6). Off-diagonal r10 detects transposition.
                name = self.model["nodes"][index]["name"]
                updated, _ = builder.update_positions(self.model, {name: [-1, -6, -6]}, self.refs)
                transform = updated["nodes"][index]["data"]["Object3d"]["transform"]
                if index == 2:
                    np.testing.assert_allclose(
                        [transform["Matrix"][f"r3{i}"] for i in range(3)], [2, -1, 0.5]
                    )
                    self.assertEqual(transform["Matrix"]["r10"], 1)
                else:
                    data = transform["RotateTranslateScale"]
                    np.testing.assert_allclose(list(data["translate"].values()), [2, -1, 0.5])
                    self.assertEqual(data["rotate"], dict.fromkeys("xyz", 0))
                    self.assertEqual(data["scale"], dict.fromkeys("xyz", 1))

    def test_reference_table_and_name_normalization(self):
        refs = builder.reference_frames(donor_bytes(" TorSO "))
        self.assertEqual(set(refs), {"torso"})
        np.testing.assert_array_equal(refs["torso"], self.refs["torso"])
        for index in (0, 1, 2):
            self.model["nodes"][index]["name"] = (
                " " + self.model["nodes"][index]["name"].upper() + " "
            )
        _, mounts = builder.update_positions(self.model, {"firepoint01": [4, -3, 1]}, refs)
        self.assertEqual(mounts, {"firepoint01": ("arm_parent", "torso")})
        for data in (b"bad", donor_bytes()[:-1]):
            with self.subTest(length=len(data)), self.assertRaises(ValueError):
                builder.reference_frames(data)

    def test_multihop_and_cycle(self):
        extra = {
            "Matrix": {
                f"r{col}{row}": value
                for row, values in enumerate([[1, 0, 0, 1], [0, 1, 0, 2], [0, 0, 1, 3]])
                for col, value in enumerate(values)
            }
        }
        self.model["nodes"][0]["child_indices"] = [4]
        self.model["nodes"][1]["parent_indices"] = [4]
        self.model["nodes"].append(node("extra", [0], [1], extra))
        updated, _ = builder.update_positions(self.model, {"firepoint01": [1, -6, 3]}, self.refs)
        data = updated["nodes"][2]["data"]["Object3d"]["transform"]["RotateTranslateScale"]
        np.testing.assert_allclose(list(data["translate"].values()), [2, -1, 0.5])
        self.model["nodes"][0]["parent_indices"] = [1]
        self.model["nodes"][1]["child_indices"].append(0)
        with self.assertRaisesRegex(ValueError, "matching donor control"):
            builder.controller_frame(self.model["nodes"], 1, {})

    def test_reject_duplicate_or_unowned_point(self):
        self.model["nodes"].append(copy.deepcopy(self.model["nodes"][2]))
        with self.assertRaisesRegex(ValueError, "exactly one"):
            builder.update_positions(self.model, {"firepoint01": [1, 2, 3]}, self.refs)
        with self.assertRaisesRegex(ValueError, "matching donor control"):
            builder.update_positions(self.model, {"firepoint02": [1, 2, 3]}, {})

    def test_malformed_node_types(self):
        for field, value in (
            ("name", None),
            ("data", None),
            ("data", {"Object3d": None}),
            ("data", {"Object3d": {"transform": []}}),
        ):
            with self.subTest(field=field, value=value):
                document = copy.deepcopy(self.model)
                document["nodes"][1][field] = value
                with self.assertRaises(TypeError):
                    builder.update_positions(document, {"firepoint01": [1, 2, 3]}, self.refs)


class BuildTests(SceneFixture):
    def setUp(self):
        super().setUp()
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.args = argparse.Namespace(
            bindings=self.root / "bindings.json",
            mesh=self.root / "donor.bwmesh",
            gameplay=self.root / "mechlib.zip",
            output=self.root / "packs",
            model="thor",
            id="test-firepoints",
            name="Test firepoints",
            version="1.0.0",
        )
        self.args.mesh.write_bytes(donor_bytes())
        self.args.bindings.write_text(
            json.dumps(
                {
                    "schema": "mw3-gameplay-firepoints-v1",
                    "model": {"sha256": hashlib.sha256(donor_bytes()).hexdigest()},
                    "bindings": [{"firepoint": "firepoint01", "xyz": [4, -3, 1]}],
                }
            )
        )
        self.write_gameplay()

    def write_gameplay(self, distance=None):
        with ZipFile(self.args.gameplay, "w") as archive:
            for suffix, document in (("", self.model), ("_1", distance or self.model)):
                archive.writestr(f"mech_{self.args.model}{suffix}.flt.json", json.dumps(document))

    def test_build_lods_mod_bytes_and_mismatch(self):
        output = builder.build(self.args)
        with ZipFile(output) as archive:
            archive.extractall(self.root / "unpacked")
            self.assertEqual(
                archive.read("mod/mod.txt"), b"name=test-firepoints\nversion=1.0.0\nfor=mw3 1.2\n"
            )
            for suffix in ("", "_1"):
                document = json.loads(archive.read(f"mod/zbd/mechlib/mech_thor{suffix}.flt.json"))
                data = document["nodes"][2]["data"]["Object3d"]["transform"]["RotateTranslateScale"]
                np.testing.assert_allclose(list(data["translate"].values()), [2, -1, 0.5])
        result = subprocess.run(
            [
                sys.executable,
                str(packager.ROOT / "tools/packs/check_pack.py"),
                str(self.root / "unpacked"),
            ],
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        distance = copy.deepcopy(self.model)
        distance["nodes"][1]["name"] = "other_arm"
        self.write_gameplay(distance)
        with self.assertRaisesRegex(ValueError, "different mounts"):
            builder.build(self.args)

    def test_model_name_bounds(self):
        for index, (name, valid) in enumerate(
            (
                ("a", True),
                ("a" * 32, True),
                ("a" * 33, False),
                ("", False),
                ("_thor", False),
                ("Thor", False),
                ("a_b-2", True),
            )
        ):
            with self.subTest(name=name):
                self.args.model, self.args.id = name, f"test-{index}"
                self.write_gameplay()
                if valid:
                    self.assertTrue(builder.build(self.args).is_file())
                else:
                    with self.assertRaises(ValueError):
                        builder.build(self.args)

    def cli(self, script=None):
        command = [sys.executable, str(script or STUDIO / "build_firepoint_pack.py")]
        for key, value in vars(self.args).items():
            command.extend(("--" + key, str(value)))
        return subprocess.run(command, capture_output=True, text=True, check=False)

    def test_cli_bad_zip_and_existing_output(self):
        builder.build(self.args)
        for bad_zip in (False, True):
            if bad_zip:
                self.args.gameplay.write_bytes(b"not a zip")
            with self.subTest(bad_zip=bad_zip):
                result = self.cli()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Could not export firepoints", result.stderr)
                self.assertNotIn("Traceback", result.stderr)

    def test_cli_exception_classes(self):
        argv = [part for key, value in vars(self.args).items() for part in ("--" + key, str(value))]
        for kind in (
            OutputExistsError,
            UnsafeSourceError,
            BadZipFile,
            LargeZipFile,
            RuntimeError,
            AttributeError,
        ):
            with self.subTest(kind=kind), patch.object(builder, "build", side_effect=kind("test")):
                with self.assertRaises(SystemExit) as raised:
                    builder.main(argv)
                self.assertEqual(raised.exception.code, 1)

    def test_input_size_and_regular_file_guards(self):
        for field, limit in (
            ("bindings", "MAX_BINDINGS_BYTES"),
            ("mesh", "MAX_MODEL_BYTES"),
            ("gameplay", "MAX_GAMEPLAY_BYTES"),
        ):
            with (
                self.subTest(field=field),
                patch.object(builder, limit, 1),
                self.assertRaisesRegex(ValueError, "size limit"),
            ):
                builder.build(self.args)
        self.args.bindings = self.root
        with self.assertRaisesRegex(ValueError, "regular file"):
            builder.build(self.args)

    def test_zip_entry_size_guard(self):
        with (
            patch.object(builder, "MAX_GAMEPLAY_JSON_BYTES", 1),
            self.assertRaisesRegex(ValueError, "gameplay model entry"),
        ):
            builder.build(self.args)

    def test_json_guards(self):
        for contents in (b'{"schema":1,"schema":2}', b'{"bad":NaN}'):
            with self.subTest(contents=contents), self.assertRaises(ValueError):
                builder.read_json(contents)
        for contents in (b"null", b'{"model":null}', b'{"model":{},"bindings":null}'):
            with self.subTest(contents=contents):
                self.args.bindings.write_bytes(contents)
                with self.assertRaises((TypeError, KeyError)):
                    builder.build(self.args)

    def test_packaged_builder_standalone(self):
        destination = self.root / "offline.zip"
        packager.package(destination)
        extracted = self.root / "extracted"
        with ZipFile(destination) as archive:
            self.assertIn("OPEN-STUDIO.html", archive.namelist())
            archive.extractall(extracted)
        result = self.cli(extracted / packager.STUDIO / "build_firepoint_pack.py")
        self.assertEqual(result.returncode, 0, result.stderr)


class PackageTests(unittest.TestCase):
    def test_normal_check_registration(self):
        cmake = (packager.ROOT / "CMakeLists.txt").read_text()
        self.assertRegex(cmake, r"add_test\(NAME firepoint_studio\s+COMMAND")
        self.assertIn("-s games/mw3/mod-tools/muzzle-marker-studio/tests", cmake)

    def test_atomic_failure_and_retry(self):
        with tempfile.TemporaryDirectory() as directory:
            destination = Path(directory) / "nested/studio.zip"
            destination.parent.mkdir()
            destination.write_bytes(b"previous valid output")
            with (
                patch.object(packager, "FILES", [Path("LICENSE"), Path("missing-studio-input")]),
                self.assertRaises(OSError),
            ):
                packager.package(destination)
            self.assertEqual(destination.read_bytes(), b"previous valid output")
            self.assertEqual(list(destination.parent.iterdir()), [destination])
            packager.package(destination)
            with ZipFile(destination) as archive:
                self.assertIsNone(archive.testzip())

    def test_deterministic_archive_and_parent_creation(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            a, b = root / "nested/a.zip", root / "nested/b.zip"
            packager.package(a)
            packager.package(b)
            self.assertEqual(a.read_bytes(), b.read_bytes())
            with ZipFile(a) as archive:
                self.assertEqual(archive.namelist(), sorted(archive.namelist()))
                for item in archive.infolist():
                    self.assertEqual(item.date_time, (1980, 1, 1, 0, 0, 0))
                    self.assertEqual(item.external_attr >> 16, 0o100644)

    def test_packager_cli_error(self):
        with tempfile.TemporaryDirectory() as directory:
            result = subprocess.run(
                [sys.executable, str(STUDIO / "package_studio.py"), "--output", directory],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Could not package studio", result.stderr)
            self.assertNotIn("Traceback", result.stderr)

    def test_browser_input_errors(self):
        result = subprocess.run(
            ["node", str(STUDIO / "tests/test_studio.js")],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
