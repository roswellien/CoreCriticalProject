"""Asset-free tests for games/mw3/mod-tools/studio_bridge.py.

Exercises the bridge through `python -I studio_bridge.py ...` so isolated-mode
sys.path bootstrapping and the single-JSON-object stdout contract are verified
directly, alongside a fake Blender executable parity check against convert().
The convert command tests reuse the converter's own synthetic fixtures
(fixture, glb_fixture, glb_bytes from test_mech_model_converter).
"""

from __future__ import annotations

import copy
import contextlib
import io
import json
import os
import platform
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
BRIDGE_SCRIPT = MOD_TOOLS_DIR / "studio_bridge.py"
MECH_BRIDGE_SCRIPT = MOD_TOOLS_DIR / "studio_bridge_mech.py"

for _import_dir in (str(MOD_TOOLS_DIR), str(TESTS_DIR)):
    if _import_dir not in sys.path:
        sys.path.insert(0, _import_dir)

import studio_bridge  # noqa: E402
import studio_bridge_mech  # noqa: E402
from mech_model_converter import ConversionError, convert  # noqa: E402
from mech_model_converter.data import identity  # noqa: E402
from test_mech_model_converter import fixture, glb_bytes, glb_fixture  # noqa: E402
import complete_mech_builder  # noqa: E402
import fill_file_table  # noqa: E402
import pack_checker  # noqa: E402
from test_pack_checker import make_report  # noqa: E402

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


def _run_bridge(*arguments: str, cwd: Path | None = None) -> tuple[int, dict]:
    """Run studio_bridge.py in isolated mode and parse its single JSON stdout object."""
    completed = subprocess.run(
        [sys.executable, "-B", "-I", str(BRIDGE_SCRIPT), *arguments],
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=60,
        check=False,
        cwd=cwd,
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
        self.assertEqual(set(payload), {"ok", "bridge_version", "python", "pillow", "numpy", "capabilities"})
        self.assertTrue(payload["ok"])
        self.assertIsInstance(payload["bridge_version"], str)
        self.assertTrue(payload["bridge_version"])
        self.assertEqual(payload["python"], platform.python_version())
        self.assertTrue(payload["pillow"] is None or isinstance(payload["pillow"], str))

        with patch.dict(sys.modules, {"PIL": None, "PIL.Image": None}):
            no_pillow = studio_bridge.command_version()
        self.assertEqual(set(no_pillow), {"ok", "bridge_version", "python", "pillow", "numpy", "capabilities"})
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

        version_args = ["version"]
        mech_args = [
            "inspect-source",
            "--project",
            str(self.root / "unused-project.json"),
            "--lod",
            "0",
            "--geometry-out",
            str(self.root / "unused-scene.json"),
        ]

        # Dispatcher and donor skeleton copied without the mech sibling: both version and mech commands fail with one JSON
        # bridge error naming studio_bridge_mech and never search-path substitute.
        dispatcher_only = self.root / "dispatcher-only"
        dispatcher_only.mkdir()
        dispatcher_copy = dispatcher_only / "studio_bridge.py"
        dispatcher_copy.write_text(BRIDGE_SCRIPT.read_text(encoding="utf-8"), encoding="utf-8")
        (dispatcher_only / "studio_bridge_donor.py").write_bytes(
            (MOD_TOOLS_DIR / "studio_bridge_donor.py").read_bytes())

        search_env = dict(os.environ, PYTHONPATH=str(MOD_TOOLS_DIR))
        for command_label, command_args in (("version", version_args), ("mech", mech_args)):
            for mode_label, command, env in (
                (
                    "isolated",
                    [sys.executable, "-B", "-I", str(dispatcher_copy), *command_args],
                    None,
                ),
                (
                    "pythonpath",
                    [sys.executable, "-B", str(dispatcher_copy), *command_args],
                    search_env,
                ),
            ):
                with self.subTest(case=f"dispatcher-only-{command_label}-{mode_label}"):
                    completed = subprocess.run(
                        command,
                        capture_output=True,
                        text=True,
                        encoding="utf-8",
                        timeout=60,
                        check=False,
                        env=env,
                    )
                    self.assertEqual(completed.returncode, 1)
                    self.assertNotIn("Traceback", completed.stderr)
                    output_lines = [line for line in completed.stdout.splitlines() if line.strip()]
                    self.assertEqual(len(output_lines), 1)
                    payload = json.loads(output_lines[0])
                    self.assertEqual(set(payload), {"ok", "context", "message"})
                    self.assertFalse(payload["ok"])
                    self.assertEqual(payload["context"], "bridge")
                    self.assertIn("studio_bridge_mech", payload["message"])

        # Dispatcher + sibling without mech_model_converter: both version and mech commands
        # emit one JSON bridge failure naming mech_model_converter, exit 1, no traceback,
        # and no SystemExit escaping from import.
        missing_converter = self.root / "missing-converter"
        missing_converter.mkdir()
        bridge_copy = missing_converter / "studio_bridge.py"
        mech_copy = missing_converter / "studio_bridge_mech.py"
        bridge_copy.write_text(BRIDGE_SCRIPT.read_text(encoding="utf-8"), encoding="utf-8")
        mech_copy.write_text(MECH_BRIDGE_SCRIPT.read_text(encoding="utf-8"), encoding="utf-8")
        (missing_converter / "studio_bridge_donor.py").write_bytes(
            (MOD_TOOLS_DIR / "studio_bridge_donor.py").read_bytes())
        for command_label, command_args in (("version", version_args), ("mech", mech_args)):
            with self.subTest(case=f"missing-converter-{command_label}"):
                completed = subprocess.run(
                    [sys.executable, "-B", "-I", str(bridge_copy), *command_args],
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

        import_probe = subprocess.run(
            [
                sys.executable,
                "-B",
                "-I",
                "-c",
                (
                    "import sys; sys.path.insert(0, sys.argv[1]); "
                    "import studio_bridge_mech"
                ),
                str(missing_converter),
            ],
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=60,
            check=False,
        )
        self.assertNotEqual(import_probe.returncode, 0)
        self.assertEqual(import_probe.stdout, "")
        self.assertIn("ImportError", import_probe.stderr)
        self.assertNotIn("SystemExit", import_probe.stderr)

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


class StudioBridgePackTests(unittest.TestCase):
    """Pack transport tests use authored archives; injected native output is not admission."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "stock"
        self.install.mkdir()
        self.runtime = self.root / "absent-runtime.exe"

    def arguments(self, command: str, *options: str) -> list[str]:
        return [
            command, *options, "--runtime", str(self.runtime), "--install", str(self.install)
        ]

    def run_main(self, arguments: list[str]) -> tuple[int, dict]:
        output, errors = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
            exit_code = studio_bridge.main(arguments)
        self.assertEqual(errors.getvalue(), "")
        # Parsing the whole stream rejects a noisy tool's extra stdout, even valid JSON.
        payload = json.loads(output.getvalue())
        self.assertIsInstance(payload, dict)
        return exit_code, payload

    def archive(self, fixture_name: str) -> Path:
        fixture_root = MOD_TOOLS_DIR.parents[2] / "tests/fixtures/packs" / fixture_name
        archive = self.root / (fixture_root.name + ".mw3pack")
        with zipfile.ZipFile(archive, "w") as stream:
            for path in sorted(fixture_root.rglob("*")):
                if path.is_file():
                    stream.write(path, path.relative_to(fixture_root).as_posix())
        return archive

    def test_build_forwards_paths_and_captures_noisy_import_and_output(self) -> None:
        source, output = Path("source spelling"), Path("output spelling")
        archive = output / "candidate.mw3pack"

        def noisy_build(*arguments, **keywords):
            self.assertEqual(arguments, (source, output))
            self.assertEqual(keywords, {"native_runtime": self.runtime, "stock_root": self.install,
                                         "local_mod_studio": False})
            print("builder: progress: detail")
            print("builder stderr", file=sys.stderr)
            return archive

        original_import = __import__

        def noisy_import(name, *arguments, **keywords):
            if name == "complete_mech_builder":
                print("import stdout")
                print("import stderr", file=sys.stderr)
            return original_import(name, *arguments, **keywords)

        with (
            patch.object(complete_mech_builder, "build_complete_mech", noisy_build),
            patch("builtins.__import__", noisy_import),
            patch.object(Path, "resolve", side_effect=AssertionError("expanded caller spelling")),
        ):
            exit_code, payload = self.run_main(self.arguments(
                "build-pack", "--source", str(source), "--output", str(output)
            ))
        self.assertEqual(exit_code, 0)
        self.assertEqual(payload, {"ok": True, "archive": str(archive.absolute())})

    def test_checker_forwarding_status_exits_noise_and_path_spelling(self) -> None:
        diagnostic = "checker: first: detail\nchecker stderr\n"
        for checker_code, raises in ((0, False), (1, False), (2, False), (0, True), (2, True)):
            with self.subTest(code=checker_code, system_exit=raises):
                def noisy_check(arguments):
                    self.assertEqual(arguments, [
                        "--runtime", str(self.runtime), "--install", str(self.install),
                        "--", "-candidate.mw3pack",
                    ])
                    print("checker: first: detail")
                    print("checker stderr", file=sys.stderr)
                    if raises:
                        raise SystemExit(checker_code)
                    return checker_code

                with (
                    patch.object(pack_checker, "main", noisy_check),
                    patch.object(Path, "resolve", side_effect=AssertionError("expanded spelling")),
                ):
                    exit_code, payload = self.run_main(self.arguments(
                        "check-pack", "--pack=-candidate.mw3pack"
                    ))
                self.assertEqual(exit_code, 0 if checker_code == 0 else 1)
                if checker_code == 0:
                    self.assertEqual(payload, {
                        "ok": True, "pack": str(Path("-candidate.mw3pack").absolute()),
                        "message": diagnostic,
                    })
                else:
                    self.assertEqual(payload, {
                        "ok": False, "context": "checker", "message": "first: detail\nchecker stderr\n",
                    })

        # Exercise the real argparse exit, rather than only an injected SystemExit.
        with patch.object(pack_checker, "build_parser", side_effect=lambda: pack_checker.argparse.ArgumentParser()):
            exit_code, payload = self.run_main(self.arguments("check-pack", "--pack", "a.mw3pack"))
        self.assertEqual(exit_code, 1)
        self.assertFalse(payload["ok"])
        self.assertIn("unrecognized arguments", payload["message"])

    def test_pack_errors_preserve_outer_context_and_diagnostics(self) -> None:
        for module, function, arguments in (
            (complete_mech_builder, "build_complete_mech", self.arguments(
                "build-pack", "--source", "source", "--output", "output")),
            (pack_checker, "main", self.arguments("check-pack", "--pack", "a.mw3pack")),
        ):
            with self.subTest(command=arguments[0]):
                def refuse(*args, **kwargs):
                    print("tool progress")
                    print("tool diagnostic: more: detail", file=sys.stderr)
                    raise ConversionError("outer field: refused: detail") from ConversionError("inner: hidden")

                with patch.object(module, function, refuse):
                    exit_code, payload = self.run_main(arguments)
                self.assertEqual(exit_code, 1)
                self.assertEqual(payload, {
                    "ok": False, "context": "outer field",
                    "message": "refused: detail\ntool progress\ntool diagnostic: more: detail\n",
                })

    def test_isolated_build_refusals_preserve_authored_source_and_previous_output(self) -> None:
        source = self.root / "source"
        (source / "payload").mkdir(parents=True)
        (source / "payload/pack.json").write_text("{}", encoding="utf-8")
        previous = self.root / "previous.mw3pack"
        previous.write_bytes(b"earlier export")
        for recipe, output, fragment in (
            (None, self.root / "missing-recipe", "mech-source.json is missing"),
            ('{"version":9}', self.root / "unsupported", "unsupported mech-source.json version"),
            ('{"version":1}', source / "inside", "output is inside the authoring source"),
            ('{"version":1}', self.root / "unavailable", "native complete-mech validation unavailable"),
        ):
            with self.subTest(case=fragment):
                recipe_path = source / "mech-source.json"
                if recipe is not None:
                    recipe_path.write_text(recipe, encoding="utf-8")
                before = {p.relative_to(source): p.read_bytes() for p in source.rglob("*") if p.is_file()}
                exit_code, payload = _run_bridge(*self.arguments(
                    "build-pack", "--source", str(source), "--output", str(output)
                ))
                self.assertEqual(exit_code, 1)
                self.assertEqual(set(payload), {"ok", "context", "message"})
                self.assertFalse(payload["ok"])
                self.assertIn(fragment, payload["context"] + ": " + payload["message"])
                self.assertEqual(before, {p.relative_to(source): p.read_bytes() for p in source.rglob("*") if p.is_file()})
                self.assertEqual(previous.read_bytes(), b"earlier export")
                self.assertEqual(list(output.glob("*.mw3pack")), [])

    def test_authored_archives_check_contract_and_runtime_report_failures(self) -> None:
        for fixture_name, fragment in (
            ("broken/manifest-unknown-field", "the pack fails the contract 1 check"),
            ("valid/gameplay-only", "no runtime found"),
        ):
            with self.subTest(fixture=fixture_name):
                archive = self.archive(fixture_name)
                before = archive.read_bytes()
                exit_code, payload = _run_bridge(*self.arguments("check-pack", "--pack", str(archive)))
                self.assertEqual(exit_code, 1)
                self.assertFalse(payload["ok"])
                self.assertIn(fragment, payload["context"] + ": " + payload["message"])
                self.assertEqual(archive.read_bytes(), before)

        archive = self.archive("valid/gameplay-only")
        before = archive.read_bytes()
        leading_dash_archive = archive.with_name("-candidate.mw3pack")
        archive.rename(leading_dash_archive)
        exit_code, payload = _run_bridge(
            *self.arguments("check-pack", "--pack=-candidate.mw3pack"), cwd=self.root
        )
        self.assertEqual(exit_code, 1)
        self.assertIn("no runtime found", payload["context"] + ": " + payload["message"])
        self.assertEqual(leading_dash_archive.read_bytes(), before)
        leading_dash_archive.rename(archive)
        # The real archive/contract/report parsers run; only native execution is injected.
        report = make_report("example-gameplay")
        error_report = copy.deepcopy(report)
        error_report["sources"][0]["problems"].append({
            "code": "pack-id-clash", "severity": "error", "message": "refused: conflicting pack",
        })
        for output, expected_ok, fragment in (
            (json.dumps(report), True, "0 errors, 0 warnings"),
            (json.dumps(error_report), False, "1 error, 0 warnings"),
            ("not JSON: broken: detail", False, "the runtime's report could not be read"),
        ):
            with self.subTest(report=output):
                with patch.object(pack_checker, "run_content_report", return_value=output) as native:
                    exit_code, payload = self.run_main(self.arguments("check-pack", "--pack", str(archive)))
                self.assertEqual(exit_code, 0 if expected_ok else 1)
                self.assertEqual(payload["ok"], expected_ok)
                self.assertIn(fragment, payload.get("context", "") + ": " + payload["message"])
                self.assertEqual(native.call_args.args[:2], (self.runtime, self.install))
                self.assertEqual(archive.read_bytes(), before)

    def test_pack_commands_missing_inputs_and_required_arguments(self) -> None:
        commands = (
            self.arguments("build-pack", "--source", str(self.root / "absent"), "--output", str(self.root / "out")),
            self.arguments("check-pack", "--pack", str(self.root / "absent.mw3pack")),
        )
        for arguments in commands:
            with self.subTest(command=arguments[0], missing="file"):
                exit_code, payload = _run_bridge(*arguments)
                self.assertEqual(exit_code, 1)
                self.assertFalse(payload["ok"])
            for index in range(1, len(arguments), 2):
                with self.subTest(command=arguments[0], missing=arguments[index]):
                    missing = arguments[:index] + arguments[index + 2:]
                    exit_code, payload = _run_bridge(*missing)
                    self.assertEqual(exit_code, 1)
                    self.assertEqual(payload["context"], "arguments")
                    self.assertFalse(payload["ok"])

    def test_build_pack_and_check_pack_forward_local_mod_studio(self) -> None:
        source, output = Path("source spelling"), Path("output spelling")
        archive = output / "candidate.mw3pack"
        seen: list[bool] = []

        def fake_build(*_arguments, **keywords):
            seen.append(bool(keywords.get("local_mod_studio", False)))
            return archive

        def fake_checker(arguments):
            seen.append("--local-mod-studio" in arguments)
            return 0

        for flag in (False, True):
            extra = ["--local-mod-studio"] if flag else []
            with patch.object(complete_mech_builder, "build_complete_mech", fake_build):
                exit_code, payload = self.run_main(self.arguments(
                    "build-pack", "--source", str(source), "--output", str(output), *extra
                ))
            self.assertEqual(exit_code, 0, payload)
            self.assertEqual(payload, {"ok": True, "archive": str(archive.absolute())})
            with patch.object(pack_checker, "main", fake_checker):
                exit_code, payload = self.run_main(self.arguments(
                    "check-pack", "--pack", "a.mw3pack", *extra
                ))
            self.assertEqual(exit_code, 0, payload)
            self.assertTrue(payload["ok"])
        self.assertEqual(seen, [False, False, True, True])

    def development_pack(self) -> Path:
        """A pack folder whose manifest sets the reserved development 0.0.0."""
        pack = self.root / "dev-pack"
        (pack / "mod").mkdir(parents=True)
        (pack / "mod" / "mod.txt").write_text("name=Dev pack\n", encoding="utf-8")
        manifest = {
            "schema_version": 3,
            "game_id": "mw3",
            "id": "dev-pack",
            "name": "Dev pack",
            "version": "0.1.0",
            "gameplay": {"root": "mod"},
            "min_engine_version": "0.0.0",
        }
        manifest["files"] = fill_file_table.build_file_table(pack, {})
        (pack / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        return pack

    def test_check_pack_refuses_reserved_version_by_default_and_accepts_it_locally(self) -> None:
        pack = self.development_pack()
        report = make_report("dev-pack")
        for flag, expected_ok in ((False, False), (True, True)):
            with self.subTest(local=flag):
                extra = ["--local-mod-studio"] if flag else []
                with patch.object(
                    pack_checker, "run_content_report", return_value=json.dumps(report)
                ):
                    exit_code, payload = self.run_main(self.arguments(
                        "check-pack", "--pack", str(pack), *extra
                    ))
                self.assertEqual(exit_code, 0 if expected_ok else 1, payload)
                self.assertEqual(payload["ok"], expected_ok)
                if not expected_ok:
                    self.assertIn("min-engine-version-reserved",
                                  payload["context"] + ": " + payload["message"])

    def test_build_pack_refuses_reserved_version_by_default(self) -> None:
        # A complete-mech source whose payload sets 0.0.0: the native admission is
        # faked as a success, so the refusal that surfaces is the reserved version.
        source = self.root / "dev-source"
        payload = source / "payload"
        (payload / "mod").mkdir(parents=True)
        (source / "mech-source.json").write_text(json.dumps({
            "version": 1, "roster": "devmech", "model": "devmech",
            "stock_services": [], "soils": [],
        }), encoding="utf-8")
        manifest = {
            "schema_version": 3, "game_id": "mw3", "id": "dev-pack", "name": "Dev pack",
            "version": "0.1.0", "gameplay": {"root": "mod"}, "min_engine_version": "0.0.0",
        }
        (payload / "pack.json").write_text(json.dumps(manifest), encoding="utf-8")
        (payload / "mod" / "mod.txt").write_text(
            "name=Dev pack\nmech=devmech tech=clan mass=70 class=heavy model=devmech\n",
            encoding="utf-8",
        )
        native_success = subprocess.CompletedProcess([], 0, stdout="mech-source-v1: valid\n", stderr="")
        for flag, expected_ok in ((False, False), (True, True)):
            with self.subTest(local=flag):
                extra = ["--local-mod-studio"] if flag else []
                with patch.object(subprocess, "run", return_value=native_success):
                    exit_code, payload = self.run_main(self.arguments(
                        "build-pack", "--source", str(source), "--output", str(self.root / f"out-{flag}"), *extra
                    ))
                self.assertEqual(exit_code, 0 if expected_ok else 1, payload)
                self.assertEqual(payload["ok"], expected_ok)
                if not expected_ok:
                    self.assertIn("min-engine-version-reserved",
                                  payload["context"] + ": " + payload["message"])
                else:
                    archive = next((self.root / f"out-{flag}").glob("*.mw3pack"))
                    self.assertTrue(archive.is_file())


def _isolated_python_has_pillow() -> bool:
    # The bridge runs as `python -I`, which ignores user site-packages; a machine whose
    # Pillow lives only there cannot run conversions through the bridge, so skip them.
    completed = subprocess.run([sys.executable, "-I", "-c", "import PIL.Image"], check=False)
    return completed.returncode == 0


@unittest.skipUnless(_isolated_python_has_pillow(), "Pillow is not importable under python -I")
class StudioBridgeConvertTests(unittest.TestCase):
    """The convert command: success payload, refusal and inner-error contexts."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def _write_scene_project(self, label: str, project: dict, scene: dict) -> Path:
        """Write a project.json plus its normalized scene.json below root/label."""
        case_dir = self.root / label
        case_dir.mkdir()
        (case_dir / "scene.json").write_text(json.dumps(scene), encoding="utf-8")
        project_path = case_dir / "project.json"
        project_path.write_text(json.dumps(project), encoding="utf-8")
        return project_path

    def _write_glb_project(
        self, label: str, project: dict, document: dict, binary: bytes
    ) -> Path:
        """Write a project.json whose two LODs read the given GLB fixture."""
        case_dir = self.root / label
        case_dir.mkdir()
        project = copy.deepcopy(project)
        for lod in project["lods"]:
            lod["source"] = "scene.glb"
        (case_dir / "scene.glb").write_bytes(glb_bytes(document, binary))
        project_path = case_dir / "project.json"
        project_path.write_text(json.dumps(project), encoding="utf-8")
        return project_path

    def _run_convert(self, project_path: Path, output: Path, *extra: str) -> tuple[int, dict]:
        return _run_bridge(
            "convert",
            "--project",
            str(project_path),
            "--output",
            str(output),
            *extra,
        )

    def _snapshot(self) -> dict[str, bytes]:
        """Map every file below the temporary root to its bytes."""
        return {
            str(path.relative_to(self.root)): path.read_bytes()
            for path in sorted(self.root.rglob("*"))
            if path.is_file()
        }

    def test_convert_success_returns_output_and_report_and_matches_direct_conversion(self) -> None:
        project, scene = fixture()
        project_path = self._write_scene_project("ok", project, scene)
        output = project_path.parent / "out"
        exit_code, payload = self._run_convert(project_path, output)
        self.assertEqual(exit_code, 0, payload)
        self.assertEqual(set(payload), {"ok", "output", "report"})
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["output"], str(output.absolute()))
        self.assertEqual(payload["report"], str((output / "report.json").absolute()))
        self.assertTrue((output / "report.json").is_file())

        published = sorted(path.name for path in output.iterdir())
        self.assertEqual(
            published,
            [
                "report.json",
                "walker-lod0.bwmesh",
                "walker-lod0.bwtex",
                "walker-lod1.bwmesh",
                "walker-lod1.bwtex",
            ],
        )

        # The bridge must agree deterministically with calling the converter directly.
        direct_output = project_path.parent / "direct"
        direct_report = convert(project_path, direct_output)
        bridge_report = json.loads((output / "report.json").read_text(encoding="utf-8"))
        self.assertEqual(bridge_report, direct_report)
        for name in published:
            self.assertEqual((output / name).read_bytes(), (direct_output / name).read_bytes())

    def test_convert_refuses_existing_output(self) -> None:
        project, scene = fixture()
        project_path = self._write_scene_project("taken", project, scene)
        output = project_path.parent / "out"
        output.mkdir()
        (output / "keep.txt").write_bytes(b"keep")
        exit_code, payload = self._run_convert(project_path, output)
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(set(payload), {"ok", "context", "message"})
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["context"], str(output.resolve()))
        self.assertIn("output already exists", payload["message"])
        self.assertEqual([path.name for path in output.iterdir()], ["keep.txt"])
        self.assertEqual((output / "keep.txt").read_bytes(), b"keep")

    def test_convert_error_contexts_reach_mod_studio(self) -> None:
        base_project, base_scene = fixture()

        # Top-level field: donor_height is 2, so a target height of 10 is out of range.
        field_project = copy.deepcopy(base_project)
        field_project["target_height"] = 10

        # Bare object name: bone and groups together are rejected with the part label.
        bare_project = copy.deepcopy(base_project)
        bare_project["lods"][0]["parts"]["armor"] = {
            "visibility": {"hip": "hip"},
            "bone": "Pelvis",
            "groups": {"artist_hip": "Pelvis"},
        }

        # LOD-qualified part error: the visibility emitter is not a control node.
        part_project = copy.deepcopy(base_project)
        part_project["lods"][0]["parts"]["armor"]["visibility"] = {"hip": "bogus"}

        # Object/material context: a scene object missing from the part mapping.
        material_scene = copy.deepcopy(base_scene)
        gun_corners = [
            ([0, 0, 0], [0, 0]),
            ([1, 0, 0], [1, 0]),
            ([0, 1, 0], [0, 1]),
        ]
        material_scene["objects"].append(
            {
                "name": "gun",
                "material": "paint",
                "vertices": [
                    {
                        "position": position,
                        "normal": [1, 0, 0],
                        "uv": uv,
                        "weights": [["artist_hip", 1]],
                    }
                    for position, uv in gun_corners
                ],
            }
        )

        # GLB errors raised inside the per-LOD wrapper: primitive context and bare label.
        primitive_document, primitive_binary = glb_fixture()
        primitive_document["meshes"][0]["primitives"][0]["mode"] = 6
        morph_document, morph_binary = glb_fixture()
        morph_document["meshes"][0]["weights"] = [0.0]
        glb_primitive_path = self._write_glb_project(
            "glb-primitive", base_project, primitive_document, primitive_binary
        )
        glb_label_path = self._write_glb_project(
            "glb-label", base_project, morph_document, morph_binary
        )

        cases = [
            (
                "top-level field",
                self._write_scene_project("field", field_project, base_scene),
                "target_height",
                "donor standing height",
            ),
            (
                "bare object name",
                self._write_scene_project("bare", bare_project, base_scene),
                "armor",
                "supply bone or groups, exclusively",
            ),
            (
                "LOD object part error",
                self._write_scene_project("part", part_project, base_scene),
                "LOD 0, object armor",
                "unknown owner/visibility hip/bogus",
            ),
            (
                "object material context",
                self._write_scene_project("material", base_project, material_scene),
                "LOD 0, object gun, material paint",
                "unmapped part",
            ),
            (
                "GLB object primitive error",
                glb_primitive_path,
                "LOD 0, object armor, primitive 0",
                "only uncompressed triangles supported",
            ),
            (
                "GLB bare label error",
                glb_label_path,
                "LOD 0, armor",
                "morph weights unsupported",
            ),
        ]
        for label, project_path, expected_context, message_fragment in cases:
            with self.subTest(case=label):
                output = project_path.parent / "out"
                exit_code, payload = self._run_convert(project_path, output)
                self.assertNotEqual(exit_code, 0)
                self.assertEqual(set(payload), {"ok", "context", "message"})
                self.assertFalse(payload["ok"])
                self.assertEqual(payload["context"], expected_context)
                self.assertIn(message_fragment, payload["message"])
                self.assertFalse(output.exists())

    def test_convert_lod1_failure_publishes_nothing_and_leaves_earlier_files(self) -> None:
        project, scene = fixture()
        project_path = self._write_scene_project("run", project, scene)
        good_output = project_path.parent / "good"
        exit_code, payload = self._run_convert(project_path, good_output)
        self.assertEqual(exit_code, 0, payload)
        self.assertTrue(payload["ok"])

        # Break only LOD 1 after the successful run, then snapshot everything on disk.
        project["lods"][1]["source"] = "missing.json"
        project_path.write_text(json.dumps(project), encoding="utf-8")
        before = self._snapshot()

        bad_output = project_path.parent / "bad"
        exit_code, payload = self._run_convert(project_path, bad_output)
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(set(payload), {"ok", "context", "message"})
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["context"], "LOD 1 (missing.json)")
        self.assertIn("missing.json", payload["message"])
        self.assertFalse(bad_output.exists())
        # Inputs, the earlier successful output and the project file stay byte-identical,
        # and the converter's staging directory is cleaned up.
        self.assertEqual(self._snapshot(), before)

    def test_convert_blender_range_matches_converter(self) -> None:
        fake_blender = _create_fake_blender(self.root)
        project, scene = fixture()
        for lod in project["lods"]:
            lod["source"] = "scene.blend"
        (self.root / "scene.blend").write_bytes(b"fake blend")
        (self.root / "fake_scene.json").write_text(json.dumps(scene), encoding="utf-8")
        project_path = self.root / "project.json"
        project_path.write_text(json.dumps(project), encoding="utf-8")

        version_cases = [
            ("Blender 4.1.9\n", False),
            ("Blender 4.2.0\n", True),
            ("Blender 5.0.0\n", True),
            ("Blender 6.0.0\n", False),
        ]
        for index, (version_text, expected_ok) in enumerate(version_cases):
            with self.subTest(version=version_text.strip()):
                (self.root / "fake_version.txt").write_text(version_text, encoding="utf-8")
                try:
                    convert(project_path, self.root / f"direct-{index}", blender=fake_blender)
                    converter_ok = True
                except ConversionError:
                    converter_ok = False

                output = self.root / f"bridge-{index}"
                exit_code, payload = self._run_convert(
                    project_path, output, "--blender", str(fake_blender)
                )
                bridge_ok = exit_code == 0 and payload.get("ok") is True
                self.assertEqual(bridge_ok, converter_ok)
                self.assertEqual(bridge_ok, expected_ok)
                if expected_ok:
                    self.assertEqual(set(payload), {"ok", "output", "report"})
                    self.assertEqual(payload["output"], str(output.absolute()))
                    self.assertTrue((output / "report.json").is_file())
                else:
                    self.assertEqual(set(payload), {"ok", "context", "message"})
                    self.assertEqual(payload["context"], "LOD 0 Blender")
                    self.assertIn("4.2", payload["message"])
                    self.assertIn("5.x", payload["message"])
                    self.assertFalse(output.exists())

    def test_unwrap_convert_error_keeps_innermost_context_and_wrapper_lod(self) -> None:
        def wrapped(outer_text: str, inner_text: str | None) -> ConversionError:
            error = ConversionError(outer_text)
            if inner_text is not None:
                error.__cause__ = ConversionError(inner_text)
            return error

        cases = [
            # Project wrapper: the inner field context is used, no LOD prefix added.
            (
                wrapped(
                    "project project.json: target_height: outside range",
                    "target_height: outside range",
                ),
                "target_height: outside range",
            ),
            # Per-LOD wrapper around a GLB primitive context: prefix with the wrapper's LOD.
            (
                wrapped(
                    "LOD 1 (scene.glb): object armor, primitive 0: only uncompressed triangles",
                    "object armor, primitive 0: only uncompressed triangles",
                ),
                "LOD 1, object armor, primitive 0: only uncompressed triangles",
            ),
            # Per-LOD wrapper around a bare GLB node label.
            (
                wrapped(
                    "LOD 1 (scene.glb): armor: morph weights unsupported",
                    "armor: morph weights unsupported",
                ),
                "LOD 1, armor: morph weights unsupported",
            ),
            # Inner text already carries a LOD prefix: keep it unchanged.
            (
                wrapped(
                    "LOD 0 (scene.json): LOD 0, object gun, material paint: unmapped part",
                    "LOD 0, object gun, material paint: unmapped part",
                ),
                "LOD 0, object gun, material paint: unmapped part",
            ),
            # Non-ConversionError cause: the wrapper itself is the innermost error.
            (
                wrapped("LOD 1 (missing.json): [Errno 2] No such file", None),
                "LOD 1 (missing.json): [Errno 2] No such file",
            ),
        ]
        for error, expected in cases:
            with self.subTest(expected=expected):
                self.assertEqual(str(studio_bridge_mech.unwrap_convert_error(error)), expected)


if __name__ == "__main__":
    unittest.main()
