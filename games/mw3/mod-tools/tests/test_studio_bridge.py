"""Asset-free tests for games/mw3/mod-tools/studio_bridge.py.

Exercises the bridge through `python -I studio_bridge.py ...` so isolated-mode
sys.path bootstrapping and the single-JSON-object stdout contract are verified
directly, alongside a fake Blender executable parity check against convert().
"""

from __future__ import annotations

import json
import os
import platform
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
BRIDGE_SCRIPT = MOD_TOOLS_DIR / "studio_bridge.py"

for _import_dir in (str(MOD_TOOLS_DIR), str(TESTS_DIR)):
    if _import_dir not in sys.path:
        sys.path.insert(0, _import_dir)

import studio_bridge  # noqa: E402
from mech_model_converter import ConversionError, convert  # noqa: E402
from mech_model_converter.data import identity  # noqa: E402
from test_mech_model_converter import fixture, glb_bytes, glb_fixture  # noqa: E402

FAKE_BLENDER_SCRIPT = """\
import json
import sys
from pathlib import Path

root = Path(__file__).resolve().parent
args = sys.argv[1:]
if "--version" in args:
    sys.stdout.write((root / "fake_version.txt").read_text(encoding="utf-8"))
    raise SystemExit(0)
if (root / "fake_fail.txt").is_file():
    sys.stderr.write((root / "fake_fail.txt").read_text(encoding="utf-8"))
    raise SystemExit(1)
separator = args.index("--")
project_path, lod, destination = args[separator + 1 : separator + 4]
record = {
    "args": args,
    "project": json.loads(Path(project_path).read_text(encoding="utf-8")),
    "lod": lod,
}
(root / "fake_export_record.json").write_text(json.dumps(record), encoding="utf-8")
Path(destination).write_text(
    (root / "fake_scene.json").read_text(encoding="utf-8"),
    encoding="utf-8",
)
"""


def _run_bridge(*arguments: str) -> tuple[int, dict]:
    """Run studio_bridge.py in isolated mode and parse its single JSON stdout object."""
    completed = subprocess.run(
        [sys.executable, "-B", "-I", str(BRIDGE_SCRIPT), *arguments],
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=60,
        check=False,
    )
    output_lines = [line for line in completed.stdout.splitlines() if line.strip()]
    if len(output_lines) != 1:
        raise AssertionError(
            f"Expected one JSON line on stdout, got {len(output_lines)}: "
            f"stdout={completed.stdout!r}, stderr={completed.stderr!r}"
        )
    payload = json.loads(output_lines[0])
    if not isinstance(payload, dict):
        raise AssertionError(f"Expected JSON object on stdout, got {type(payload).__name__}")
    return completed.returncode, payload


def _create_fake_blender(root: Path) -> Path:
    """Create a cross-platform fake Blender executable backed by a Python script."""
    impl = root / "fake_blender_impl.py"
    impl.write_text(FAKE_BLENDER_SCRIPT, encoding="utf-8")
    if os.name == "nt":
        wrapper = root / "fake_blender.cmd"
        wrapper.write_text(
            f'@echo off\r\n"{sys.executable}" -B "{impl}" %*\r\nexit /b %ERRORLEVEL%\r\n',
            encoding="utf-8",
        )
        return wrapper
    wrapper = root / "fake_blender.sh"
    wrapper.write_text(
        f'#!/bin/sh\nexec "{sys.executable}" -B "{impl}" "$@"\n',
        encoding="utf-8",
    )
    wrapper.chmod(0o755)
    return wrapper


class StudioBridgeTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def test_version_isolated_mode_and_missing_pillow(self) -> None:
        exit_code, payload = _run_bridge("version")
        self.assertEqual(exit_code, 0)
        self.assertEqual(set(payload), {"ok", "bridge_version", "python", "pillow"})
        self.assertTrue(payload["ok"])
        self.assertIsInstance(payload["bridge_version"], str)
        self.assertTrue(payload["bridge_version"])
        self.assertEqual(payload["python"], platform.python_version())
        self.assertTrue(payload["pillow"] is None or isinstance(payload["pillow"], str))

        with patch.dict(sys.modules, {"PIL": None, "PIL.Image": None}):
            no_pillow = studio_bridge.command_version()
        self.assertEqual(set(no_pillow), {"ok", "bridge_version", "python", "pillow"})
        self.assertTrue(no_pillow["ok"])
        self.assertIsNone(no_pillow["pillow"])

    def test_inspect_source_glb_writes_valid_normalized_scene(self) -> None:
        document, binary = glb_fixture()
        document["nodes"].append({"name": "gun", "mesh": 0, "skin": 0})
        document["scenes"][0]["nodes"].append(2)
        (self.root / "mech.glb").write_bytes(glb_bytes(document, binary))

        # Inspect works on a fresh project before rig/part/material mappings are authored.
        project = {
            "version": 1,
            "lods": [
                {"source": "mech.glb"},
                {"source": "mech.glb", "objects": ["armor"]},
            ],
        }
        project_path = self.root / "project.json"
        project_path.write_text(json.dumps(project), encoding="utf-8")

        geometry_lod0 = self.root / "out" / "lod0-scene.json"
        exit_code, payload = _run_bridge(
            "inspect-source",
            "--project",
            str(project_path),
            "--lod",
            "0",
            "--geometry-out",
            str(geometry_lod0),
        )
        self.assertEqual(exit_code, 0, payload)
        self.assertEqual(set(payload), {"ok", "lod", "objects", "geometry"})
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["lod"], 0)
        self.assertEqual(
            payload["objects"],
            [
                {"name": "armor", "material": "paint", "triangles": 1},
                {"name": "gun", "material": "paint", "triangles": 1},
            ],
        )
        self.assertTrue(Path(payload["geometry"]).is_absolute())
        self.assertEqual(Path(payload["geometry"]), geometry_lod0.absolute())

        scene = json.loads(geometry_lod0.read_text(encoding="utf-8"))
        self.assertEqual(scene["version"], 1)
        self.assertEqual(len(scene["objects"]), 2)
        self.assertEqual(scene["objects"][0]["name"], "armor")
        self.assertEqual(scene["objects"][0]["material"], "paint")
        self.assertEqual(len(scene["objects"][0]["vertices"]), 3)
        for corner in scene["objects"][0]["vertices"]:
            self.assertEqual(set(corner), {"position", "normal", "uv", "weights"})

        geometry_lod1 = self.root / "out" / "lod1-scene.json"
        exit_code_1, payload_1 = _run_bridge(
            "inspect-source",
            "--project",
            str(project_path),
            "--lod",
            "1",
            "--geometry-out",
            str(geometry_lod1),
        )
        self.assertEqual(exit_code_1, 0, payload_1)
        self.assertEqual(payload_1["lod"], 1)
        self.assertEqual(
            payload_1["objects"],
            [{"name": "armor", "material": "paint", "triangles": 1}],
        )

    def test_inspect_source_error_cases(self) -> None:
        (self.root / "bad.glb").write_bytes(b"glTF")
        (self.root / "model.blend").write_bytes(b"placeholder")
        (self.root / "model.fbx").write_bytes(b"placeholder")

        cases = [
            ("missing project", None, ["0"], "project", "not found"),
            ("malformed JSON", "{not json", ["0"], "project", ""),
            ("duplicate JSON key", '{"version": 1, "version": 1}', ["0"], "project", "duplicate"),
            (
                "unsupported version",
                json.dumps({"version": 2, "lods": []}),
                ["0"],
                "project.version",
                "version",
            ),
            (
                "boolean version",
                json.dumps({"version": True, "lods": []}),
                ["0"],
                "project.version",
                "version",
            ),
            (
                "missing LOD",
                json.dumps({"version": 1, "lods": [{"source": "bad.glb"}]}),
                ["1"],
                "LOD 1",
                "missing LOD",
            ),
            (
                "out of range LOD",
                json.dumps({"version": 1, "lods": [{"source": "bad.glb"}]}),
                ["2"],
                "LOD 2",
                "LOD 0 or 1",
            ),
            (
                "blend without blender",
                json.dumps({"version": 1, "lods": [{"source": "model.blend"}]}),
                ["0"],
                "LOD 0",
                "--blender",
            ),
            (
                "blend with missing blender path",
                json.dumps({"version": 1, "lods": [{"source": "model.blend"}]}),
                ["0", "--blender", str(self.root / "missing-blender.exe")],
                "LOD 0",
                "--blender",
            ),
            (
                "unsupported extension",
                json.dumps({"version": 1, "lods": [{"source": "model.fbx"}]}),
                ["0"],
                "model.fbx",
                "unsupported input",
            ),
            (
                "missing source file",
                json.dumps({"version": 1, "lods": [{"source": "absent.glb"}]}),
                ["0"],
                "LOD 0",
                "not found",
            ),
            (
                "truncated GLB",
                json.dumps({"version": 1, "lods": [{"source": "bad.glb"}]}),
                ["0"],
                "bad.glb",
                "truncated",
            ),
            (
                "blender selector on GLB",
                json.dumps({"version": 1, "lods": [{"source": "bad.glb", "collection": "Close"}]}),
                ["0"],
                "LOD 0",
                "Blender source",
            ),
        ]

        for index, case in enumerate(cases):
            label, project_text, extra_args, context_fragment, message_fragment = case
            with self.subTest(case=label):
                project_path = self.root / f"project-{index}.json"
                if project_text is not None:
                    project_path.write_text(project_text, encoding="utf-8")
                geometry_out = self.root / f"geom-{index}.json"
                lod_arg, *rest = extra_args
                exit_code, payload = _run_bridge(
                    "inspect-source",
                    "--project",
                    str(project_path),
                    "--lod",
                    lod_arg,
                    *rest,
                    "--geometry-out",
                    str(geometry_out),
                )
                self.assertNotEqual(exit_code, 0)
                self.assertEqual(set(payload), {"ok", "context", "message"})
                self.assertFalse(payload["ok"])
                self.assertIn(context_fragment, payload["context"])
                if message_fragment:
                    self.assertIn(message_fragment, payload["message"])
                self.assertFalse(geometry_out.exists())

        # CLI usage errors also emit the standard JSON failure object.
        exit_code, payload = _run_bridge("inspect-source", "--lod", "0")
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(set(payload), {"ok", "context", "message"})
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["context"], "arguments")

    def test_blender_version_range_matches_converter_and_temp_project_is_minimal(self) -> None:
        fake_blender = _create_fake_blender(self.root)
        project, scene = fixture()
        project["lods"][0]["source"] = "scene.blend"
        (self.root / "scene.blend").write_bytes(b"fake blend")
        (self.root / "scene.json").write_text(json.dumps(scene), encoding="utf-8")
        (self.root / "fake_scene.json").write_text(json.dumps(scene), encoding="utf-8")
        project_path = self.root / "project.json"
        project_path.write_text(json.dumps(project), encoding="utf-8")

        version_cases = [
            ("Blender 4.1.9\n", False),
            ("Blender 4.2.0\n", True),
            ("Blender 4.5.1\n", True),
            ("Blender 5.0.0\n", True),
            ("Blender 5.9.9\n", True),
            ("Blender 6.0.0\n", False),
            ("unexpected output\n", False),
        ]
        for index, (version_text, expected_ok) in enumerate(version_cases):
            with self.subTest(version=version_text.strip()):
                (self.root / "fake_version.txt").write_text(version_text, encoding="utf-8")
                record_path = self.root / "fake_export_record.json"
                record_path.unlink(missing_ok=True)

                try:
                    convert(project_path, self.root / f"convert-{index}", blender=fake_blender)
                    converter_ok = True
                except ConversionError:
                    converter_ok = False

                record_path.unlink(missing_ok=True)
                geometry_out = self.root / f"bridge-{index}.json"
                exit_code, payload = _run_bridge(
                    "inspect-source",
                    "--project",
                    str(project_path),
                    "--lod",
                    "0",
                    "--blender",
                    str(fake_blender),
                    "--geometry-out",
                    str(geometry_out),
                )
                bridge_ok = exit_code == 0 and payload.get("ok") is True

                self.assertEqual(bridge_ok, converter_ok)
                self.assertEqual(bridge_ok, expected_ok)
                if expected_ok:
                    self.assertEqual(set(payload), {"ok", "lod", "objects", "geometry"})
                    self.assertEqual(
                        payload["objects"],
                        [{"name": "armor", "material": "paint", "triangles": 1}],
                    )
                    self.assertTrue(geometry_out.is_file())
                    record = json.loads(record_path.read_text(encoding="utf-8"))
                    blend_arg = str((self.root / "scene.blend").resolve())
                    for flag in (
                        "--background",
                        "--factory-startup",
                        "--disable-autoexec",
                        "--offline-mode",
                    ):
                        self.assertIn(flag, record["args"])
                        self.assertLess(record["args"].index(flag), record["args"].index(blend_arg))
                    self.assertEqual(record["project"], {"lods": [{"source": "scene.blend"}]})
                else:
                    self.assertEqual(set(payload), {"ok", "context", "message"})
                    self.assertEqual(payload["context"], "LOD 0 Blender")
                    self.assertIn("4.2", payload["message"])
                    self.assertIn("5.x", payload["message"])
                    self.assertFalse(geometry_out.exists())

        # Inspecting LOD 1 preserves only the five Blender export keys and pads LOD 0.
        (self.root / "fake_version.txt").write_text("Blender 5.0.0\n", encoding="utf-8")
        project["lods"][1].update(
            source="scene.blend",
            collection="Distance",
            objects=["armor"],
            armature="MechRig",
            armature_world=identity(),
        )
        project_path.write_text(json.dumps(project), encoding="utf-8")
        lod1_geometry = self.root / "lod1-blend.json"
        exit_code, payload = _run_bridge(
            "inspect-source",
            "--project",
            str(project_path),
            "--lod",
            "1",
            "--blender",
            str(fake_blender),
            "--geometry-out",
            str(lod1_geometry),
        )
        self.assertEqual(exit_code, 0, payload)
        self.assertEqual(payload["lod"], 1)
        record = json.loads((self.root / "fake_export_record.json").read_text(encoding="utf-8"))
        self.assertEqual(record["lod"], "1")
        self.assertEqual(
            record["project"],
            {
                "lods": [
                    {},
                    {
                        "source": "scene.blend",
                        "armature": "MechRig",
                        "armature_world": identity(),
                        "collection": "Distance",
                        "objects": ["armor"],
                    },
                ]
            },
        )

    def test_blender_export_failure_returns_json_error(self) -> None:
        fake_blender = _create_fake_blender(self.root)
        (self.root / "fake_version.txt").write_text("Blender 5.0.0\n", encoding="utf-8")
        (self.root / "fake_fail.txt").write_text(
            "ValueError: LOD 0, object armor: bake shape keys first\n",
            encoding="utf-8",
        )
        (self.root / "scene.blend").write_bytes(b"fake blend")
        project_path = self.root / "project.json"
        project_path.write_text(
            json.dumps({"version": 1, "lods": [{"source": "scene.blend"}]}),
            encoding="utf-8",
        )
        geometry_out = self.root / "failed.json"
        exit_code, payload = _run_bridge(
            "inspect-source",
            "--project",
            str(project_path),
            "--lod",
            "0",
            "--blender",
            str(fake_blender),
            "--geometry-out",
            str(geometry_out),
        )
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(set(payload), {"ok", "context", "message"})
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["context"], "LOD 0 Blender")
        self.assertIn("bake shape keys first", payload["message"])
        self.assertFalse(geometry_out.exists())

    def test_help_and_missing_converter_emit_one_json_object(self) -> None:
        # Mod Studio never passes -h, but any argparse exit must still print exactly
        # one JSON object with context "arguments" and exit 1, never plain usage text.
        for flag in ("-h", "--help"):
            with self.subTest(flag=flag):
                exit_code, payload = _run_bridge(flag)
                self.assertEqual(exit_code, 1)
                self.assertEqual(set(payload), {"ok", "context", "message"})
                self.assertFalse(payload["ok"])
                self.assertEqual(payload["context"], "arguments")
                self.assertIn("usage", payload["message"].lower())

        exit_code, payload = _run_bridge("bogus-command")
        self.assertEqual(exit_code, 1)
        self.assertEqual(set(payload), {"ok", "context", "message"})
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["context"], "arguments")

        # A copy of the bridge in an empty folder cannot import mech_model_converter;
        # it must still print exactly one JSON failure object and exit 1.
        empty = self.root / "empty"
        empty.mkdir()
        bridge_copy = empty / "studio_bridge.py"
        bridge_copy.write_text(BRIDGE_SCRIPT.read_text(encoding="utf-8"), encoding="utf-8")
        completed = subprocess.run(
            [sys.executable, "-B", "-I", str(bridge_copy), "version"],
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=60,
            check=False,
        )
        self.assertEqual(completed.returncode, 1)
        self.assertNotIn("Traceback", completed.stderr)
        output_lines = [line for line in completed.stdout.splitlines() if line.strip()]
        self.assertEqual(len(output_lines), 1)
        payload = json.loads(output_lines[0])
        self.assertEqual(set(payload), {"ok", "context", "message"})
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["context"], "bridge")
        self.assertIn("mech_model_converter", payload["message"])

    def test_split_error_message(self) -> None:
        self.assertEqual(
            studio_bridge.split_error_message("LOD 0, object torso: unmapped part"),
            ("LOD 0, object torso", "unmapped part"),
        )
        self.assertEqual(
            studio_bridge.split_error_message("LOD 0: outer: inner detail"),
            ("LOD 0", "outer: inner detail"),
        )
        self.assertEqual(
            studio_bridge.split_error_message("bone Pelvis has no owning control"),
            ("bridge", "bone Pelvis has no owning control"),
        )
        self.assertEqual(
            studio_bridge.split_error_message(": leading separator"),
            ("bridge", ": leading separator"),
        )


if __name__ == "__main__":
    unittest.main()
