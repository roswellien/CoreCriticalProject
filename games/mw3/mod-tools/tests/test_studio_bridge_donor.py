"""Asset-free guard and command contracts; only the native MW3 reader is available."""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
FLAG = "CORE_CRITICAL_STUDIO_DONOR_IMPORT"
OPERATIONS = ("donor-import", "mw3-read-controller", "donor-suggest", "donor-fit", "prepare-export")


class DonorBridgeTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def run_bridge(self, *arguments, flag=None, script=None, pythonpath=None, isolated=True):
        environment = dict(os.environ)
        environment.pop(FLAG, None)
        if flag is not None:
            environment[FLAG] = flag
        if pythonpath is not None:
            environment["PYTHONPATH"] = str(pythonpath)
        result = subprocess.run(
            [sys.executable, *(["-I"] if isolated else []), "-B",
             str(script or TOOLS / "studio_bridge.py"), *arguments],
            env=environment, cwd=self.root, capture_output=True, text=True, timeout=15,
        )
        self.assertEqual(len(result.stdout.splitlines()), 1, result.stdout + result.stderr)
        self.assertNotIn("Traceback", result.stderr)
        payload = json.loads(result.stdout)
        self.assertEqual(result.returncode == 0, payload["ok"], payload)
        return payload

    def arguments(self, operation):
        arguments = [operation, "--request", str(self.root / "missing-request.json")]
        if operation in ("mw3-read-controller", "donor-suggest", "prepare-export"):
            arguments += ["--runtime", str(self.root / "unused-runtime.exe"),
                          "--install", str(self.root / "unused-stock")]
        return arguments

    def test_guard_and_capabilities(self):
        for flag in (None, "0", "1", "true", ""):
            with self.subTest(flag=flag):
                version = self.run_bridge("version", flag=flag)
                expected_caps = (
                    {
                        "donor-import": "available",
                        "mw3-read-controller": "available",
                        "donor-suggest": "available",
                        "donor-fit": "available",
                        "prepare-export": "unavailable",
                    }
                    if flag == "1"
                    else dict.fromkeys(OPERATIONS, "guarded")
                )
                self.assertEqual(version["capabilities"], expected_caps)
                self.assertIn("numpy", version)
                for operation in OPERATIONS:
                    payload = self.run_bridge(*self.arguments(operation), flag=flag)
                    expected_fields = {"ok", "context", "message"}
                    if flag == "1" and operation == "donor-fit":
                        expected_fields.add("ids")
                        self.assertEqual(payload["ids"], ["donor-fit"])
                    self.assertEqual(set(payload), expected_fields)
                    self.assertEqual(payload["context"], operation)
                    if flag != "1":
                        self.assertIn("disabled", payload["message"])
                    elif operation == "donor-import":
                        self.assertIn("not found", payload["message"])
                    elif operation == "mw3-read-controller":
                        self.assertIn("Request", payload["message"])
                    elif operation in ("donor-suggest", "donor-fit"):
                        self.assertIn("missing-request.json", payload["message"])
                    else:
                        self.assertIn("unavailable", payload["message"])
                self.assertEqual(list(self.root.iterdir()), [])

    def test_required_machine_arguments_and_absolute_request(self):
        for operation in ("mw3-read-controller", "donor-suggest", "prepare-export"):
            for missing in ("--runtime", "--install"):
                arguments = self.arguments(operation)
                index = arguments.index(missing)
                del arguments[index:index + 2]
                payload = self.run_bridge(*arguments, flag="1")
                self.assertEqual(payload["context"], "arguments")
                self.assertIn(missing, payload["message"])
        payload = self.run_bridge("donor-import", "--request", "relative.json", flag="1")
        self.assertIn("absolute", payload["message"])
        arguments = self.arguments("prepare-export")
        arguments[arguments.index("--runtime") + 1] = "relative.exe"
        self.assertIn("absolute", self.run_bridge(*arguments, flag="1")["message"])

    def test_ordinary_machine_paths(self):
        for request in (r"\\server\share\request.json", r"\\?\C:\request.json"):
            with self.subTest(request=request):
                payload = self.run_bridge("donor-import", "--request", request, flag="1")
                self.assertIn("absolute", payload["message"])
        for blender in ("relative/blender.exe", r"\\server\share\blender.exe"):
            with self.subTest(blender=blender):
                payload = self.run_bridge(*self.arguments("donor-import"), "--blender", blender, flag="1")
                self.assertIn("--blender", payload["message"])
                self.assertIn("absolute", payload["message"])

    def test_fixed_sibling_loader_ignores_search_path_and_preloaded_names(self):
        copied = self.root / "copied"
        copied.mkdir()
        script = copied / "studio_bridge.py"
        shutil.copyfile(TOOLS / script.name, script)
        fake = self.root / "search"
        fake.mkdir()
        (fake / "studio_bridge_donor.py").write_text("raise RuntimeError('search hijacked')")
        for isolated in (False, True):
            payload = self.run_bridge(*self.arguments("donor-import"), script=script,
                                      pythonpath=fake, isolated=isolated)
            self.assertEqual(payload["context"], "bridge")
            self.assertIn("missing local sibling studio_bridge_donor.py", payload["message"])
        shutil.copyfile(TOOLS / "studio_bridge_donor.py", copied / "studio_bridge_donor.py")
        for isolated in (False, True):
            payload = self.run_bridge(*self.arguments("donor-import"), script=script,
                                      pythonpath=fake, isolated=isolated)
            self.assertEqual(payload["context"], "donor-import")
            self.assertIn("disabled", payload["message"])

        # The dispatcher must replace a cached module from a different path as well.
        probe = (
            "import importlib.util,sys,types,json; "
            "spec=importlib.util.spec_from_file_location('probe',sys.argv[1]); "
            "bridge=importlib.util.module_from_spec(spec); spec.loader.exec_module(bridge); "
            "fake=types.ModuleType('studio_bridge_donor'); fake.__file__=sys.argv[2]; "
            "sys.modules['studio_bridge_donor']=fake; "
            "module=bridge._load_area_module(bridge.DONOR_AREA_MODULE,bridge.DONOR_AREA_PATH); "
            "print(json.dumps({'ok':hasattr(module,'OPERATIONS')}))"
        )
        result = subprocess.run([sys.executable, "-I", "-B", "-c", probe, str(script),
                                 str(fake / "studio_bridge_donor.py")],
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout), {"ok": True})

    def test_result_field_spellings_and_flag_is_resolved_once(self):
        probe = (
            "import sys,os,json; sys.path.insert(0,sys.argv[1]); import studio_bridge_donor as d; "
            "os.environ[d.FEATURE_ENVIRONMENT]='0'; "
            "print(json.dumps({'enabled':d.ENABLED,'fields':d.RESULT_FIELDS,'capabilities':d.capabilities()}))"
        )
        result = subprocess.run([sys.executable, "-I", "-B", "-c", probe, str(TOOLS)],
                                env=dict(os.environ, **{FLAG: "1"}), capture_output=True,
                                text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertTrue(payload["enabled"])
        self.assertEqual(
            payload["capabilities"],
            {
                "donor-import": "available",
                "mw3-read-controller": "available",
                "donor-suggest": "available",
                "donor-fit": "available",
                "prepare-export": "unavailable",
            },
        )
        self.assertEqual(payload["fields"]["mw3-read-controller"],
                         ["definition", "controllers", "motions", "summary"])
        self.assertEqual(payload["fields"]["prepare-export"],
                         ["prepared_source", "report", "inventory", "provenance"])
