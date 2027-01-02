"""Isolated-Python bridge integration tests for `studio_bridge.py donor-import`."""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

MOD_TOOLS = Path(__file__).resolve().parents[1]
REPO_ROOT = MOD_TOOLS.parents[2]
FIXTURES = REPO_ROOT / "tests" / "fixtures" / "donor-import" / "files"
BRIDGE = MOD_TOOLS / "studio_bridge.py"
FLAG = "CORE_CRITICAL_STUDIO_DONOR_IMPORT"


class StudioBridgeDonorFileTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def run_bridge(self, *args: str, flag: str | None = "1") -> tuple[int, dict]:
        env = dict(os.environ)
        env.pop(FLAG, None)
        if flag is not None:
            env[FLAG] = flag
        proc = subprocess.run(
            [sys.executable, "-I", "-B", str(BRIDGE), *args],
            env=env,
            cwd=self.root,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(len(proc.stdout.splitlines()), 1, proc.stdout + proc.stderr)
        self.assertNotIn("Traceback", proc.stderr)
        payload = json.loads(proc.stdout)
        self.assertEqual(proc.returncode == 0, payload["ok"], payload)
        return proc.returncode, payload

    def test_bridge_donor_import_end_to_end_and_guard(self) -> None:
        out_dir = self.root / "project" / "donor" / "import-001"
        req = self.root / "req.json"
        req.write_text(
            json.dumps(
                {
                    "version": 1,
                    "source_kind": "file",
                    "input": str(FIXTURES / "rigid.gltf"),
                    "output": str(out_dir),
                }
            ),
            encoding="utf-8",
        )

        # Disabled by default -> refuses without creating output.
        code, payload = self.run_bridge("donor-import", "--request", str(req), flag="0")
        self.assertNotEqual(code, 0)
        self.assertIn("disabled", payload["message"])
        self.assertFalse(out_dir.exists())

        # Enabled -> imports into immutable run directory with copied inputs & matching hashes.
        code, payload = self.run_bridge("donor-import", "--request", str(req), flag="1")
        self.assertEqual(code, 0)
        self.assertEqual(set(payload), {"ok", "import", "skeleton", "exterior", "cockpit"})
        self.assertTrue(Path(payload["import"]).is_file())
        self.assertTrue(Path(payload["exterior"]).is_file())
        self.assertIsNone(payload["skeleton"])

        import_text = Path(payload["import"]).read_text(encoding="utf-8")
        self.assertNotIn(str(FIXTURES), import_text)
        import_doc = json.loads(import_text)
        self.assertEqual(
            sorted(entry["path"] for entry in import_doc["inputs"].values()),
            ["inputs/rigid.bin", "inputs/rigid.gltf"],
        )
        for entry in import_doc["inputs"].values():
            copied = out_dir / entry["path"]
            self.assertTrue(copied.is_file())
            self.assertEqual(copied.stat().st_size, entry["bytes"])
            self.assertEqual(
                hashlib.sha256(copied.read_bytes()).hexdigest(), entry["sha256"]
            )

        # Direct neutral .glb roundtrip through isolated bridge (no sidecars).
        glb_src = self.root / "direct.glb"
        shutil.copyfile(Path(payload["exterior"]), glb_src)
        out_glb = self.root / "project" / "donor" / "import-002"
        req_glb = self.root / "req-glb.json"
        req_glb.write_text(
            json.dumps(
                {
                    "version": 1,
                    "source_kind": "file",
                    "input": str(glb_src),
                    "output": str(out_glb),
                }
            ),
            encoding="utf-8",
        )
        code_glb, payload_glb = self.run_bridge("donor-import", "--request", str(req_glb), flag="1")
        self.assertEqual(code_glb, 0)
        self.assertTrue((out_glb / "inputs" / "direct.glb").is_file())

        # Missing glTF sidecar through isolated bridge fails closed without creating output.
        orphan = self.root / "orphan.gltf"
        shutil.copyfile(FIXTURES / "rigid.gltf", orphan)
        out_orphan = self.root / "project" / "donor" / "import-003"
        req_orphan = self.root / "req-orphan.json"
        req_orphan.write_text(
            json.dumps(
                {
                    "version": 1,
                    "source_kind": "file",
                    "input": str(orphan),
                    "output": str(out_orphan),
                }
            ),
            encoding="utf-8",
        )
        code_orphan, payload_orphan = self.run_bridge(
            "donor-import", "--request", str(req_orphan), flag="1"
        )
        self.assertNotEqual(code_orphan, 0)
        self.assertFalse(payload_orphan["ok"])
        self.assertFalse(out_orphan.exists())

    def test_bridge_rejects_duplicate_keys_unknown_fields_and_nonfinite_request(self) -> None:
        bad_requests = [
            ("duplicate_key", '{"version":1,"version":1,"source_kind":"file","input":"C:/a.stl","output":"C:/b"}'),
            ("unknown_field", '{"version":1,"source_kind":"file","input":"C:/a.stl","output":"C:/b","extra":1}'),
            ("nonfinite", '{"version":NaN,"source_kind":"file","input":"C:/a.stl","output":"C:/b"}'),
            ("wrong_version", '{"version":2,"source_kind":"file","input":"C:/a.stl","output":"C:/b"}'),
            ("relative_input", '{"version":1,"source_kind":"file","input":"relative.stl","output":"C:/b"}'),
        ]
        for name, raw in bad_requests:
            with self.subTest(case=name):
                req = self.root / f"{name}.json"
                req.write_text(raw, encoding="utf-8")
                code, payload = self.run_bridge("donor-import", "--request", str(req), flag="1")
                self.assertNotEqual(code, 0)
                self.assertFalse(payload["ok"])

    def test_bridge_stl_plain_color_and_uv_options_and_version_capabilities(self) -> None:
        _, ver = self.run_bridge("version", flag="1")
        self.assertEqual(
            ver["capabilities"],
            {
                "donor-import": "available",
                "mw3-read-controller": "available",
                "donor-suggest": "available",
                "donor-fit": "available",
                "prepare-export": "unavailable",
            },
        )

        out_dir = self.root / "project" / "donor" / "import-001"
        req = self.root / "stl-req.json"
        req.write_text(
            json.dumps(
                {
                    "version": 1,
                    "source_kind": "file",
                    "input": str(FIXTURES / "islands.stl"),
                    "output": str(out_dir),
                }
            ),
            encoding="utf-8",
        )
        code, payload = self.run_bridge(
            "donor-import",
            "--request",
            str(req),
            "--plain-color",
            "0.35,0.42,0.32",
            "--uv-generation",
            "box",
            flag="1",
        )
        self.assertEqual(code, 0)
        doc = json.loads(Path(payload["import"]).read_text(encoding="utf-8"))
        self.assertEqual(doc["import_settings"]["plain_color"], [0.35, 0.42, 0.32])
        self.assertEqual(doc["import_settings"]["uv_generation"], "box")


if __name__ == "__main__":
    unittest.main()
