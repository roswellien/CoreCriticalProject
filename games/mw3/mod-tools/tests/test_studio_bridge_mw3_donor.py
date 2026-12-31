"""Native-reader orchestration fixtures, plus explicitly attended CLI checks.

The ordinary suite never starts mw3. A later owner-run CLI check requires the
separate MW3_DONOR_CLI_RUNTIME opt-in and uses only authored inputs.
"""

from __future__ import annotations

import copy
import hashlib
import json
import os
import subprocess
import struct
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parents[2]
for folder in (TOOLS, ROOT / "tools/packs", ROOT / "tests"):
    sys.path.insert(0, str(folder))
import mw3_donor
from donor_schema_instances import contract_instances, require_instance


class Mw3DonorTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.runtime, self.install = self.root / "chosen-runtime.exe", self.root / "stock"
        self.runtime.write_bytes(b"authored executable identity; never run")
        self.install.mkdir()
        self.request = self.root / "request.json"
        self.output = self.root / "output"
        self.request.write_text(json.dumps({"version": 1, "motion_donor": "orion", "output": str(self.output)}))
        self.calls = []

    def native_fixture(self, runtime, roster, install, output, **kwargs):
        self.calls.append((runtime, roster, install))
        output.mkdir()
        (output / "motions").mkdir()
        summary = copy.deepcopy(contract_instances(ROOT)["stock-summary"])
        summary["motion_donor"] = roster
        summary["definition"]["path"] = "definition.json"
        summary["controllers"] = [dict(summary["definition"], path=f"controller-{lod}.json") for lod in (0, 1)]
        summary["motions"] = {gait: dict(summary["definition"], path=f"motions/{gait}.json")
                              for gait in ("stand", "step", "walk", "trot", "run", "limp")}
        for record in [summary["definition"], *summary["controllers"], *summary["motions"].values()]:
            if record in summary["controllers"]:
                controller = contract_instances(ROOT)["mw3-controller"]
                controller["lod"] = summary["controllers"].index(record)
                data = json.dumps(controller).encode()
            else:
                data = b'["authored", 1, 1.0]'
            (output / record["path"]).write_bytes(data)
            record.update(bytes=len(data), sha256=hashlib.sha256(data).hexdigest())
        return summary

    def test_resolved_inputs_output_hashes_summary_and_previous_run(self):
        with patch.object(mw3_donor, "_run", side_effect=self.native_fixture):
            result = mw3_donor.read_controller(self.request, self.runtime, self.install)
        self.assertEqual(self.calls, [(self.runtime, "orion", self.install)])
        self.assertEqual(set(result), {"ok", "definition", "controllers", "motions", "summary"})
        self.assertTrue(result["ok"])
        summary = json.loads(Path(result["summary"]).read_text())
        contract = json.loads((mw3_donor.SCHEMAS / "stock-summary-v1.schema.json").read_text())
        require_instance(summary, contract)
        before = {path.name: path.read_bytes() for path in self.output.iterdir() if path.is_file()}
        with patch.object(mw3_donor, "_run") as native:
            with self.assertRaisesRegex(ValueError, "new"):
                mw3_donor.read_controller(self.request, self.runtime, self.install)
            native.assert_not_called()
        self.assertEqual(before, {path.name: path.read_bytes() for path in self.output.iterdir() if path.is_file()})

    def test_closed_requests_missing_inputs_depth_bytes_and_nonfinite_refuse_before_launch(self):
        valid = json.loads(self.request.read_text())
        for value in [dict(valid, runtime=str(self.runtime)), dict(valid, install=str(self.install)),
                      dict(valid, version=2), dict(valid, motion_donor="../orion"),
                      dict(valid, output="../escape")]:
            self.request.write_text(json.dumps(value))
            with patch.object(mw3_donor, "_run") as native:
                with self.assertRaises(ValueError):
                    mw3_donor.read_controller(self.request, self.runtime, self.install)
                native.assert_not_called()
        for data in (b'{"version":1,"version":1}', b'[' * 65 + b']' * 65,
                     b'{"number":1e999}', b'{"number":NaN}', b' ' * (mw3_donor.MAX_REQUEST + 1)):
            with self.assertRaises(ValueError):
                mw3_donor.decode(data, mw3_donor.MAX_REQUEST)
            self.request.write_bytes(data)
            with self.assertRaises(ValueError):
                mw3_donor.read_controller(self.request, self.runtime, self.install)
        self.request.write_text(json.dumps(valid))
        for missing in (self.root / "missing.exe",):
            with self.assertRaisesRegex(ValueError, "setup"):
                mw3_donor.read_controller(self.request, missing, self.install)
        with self.assertRaisesRegex(ValueError, "setup"):
            mw3_donor.read_controller(self.request, self.runtime, self.root / "missing-stock")
        self.assertFalse(self.output.exists())

    def test_schema_digest_unknown_outputs_and_cancellation_leave_no_public_output(self):
        for mutation in ("hash", "unknown", "schema", "duplicate", "cancel"):
            cancel = threading.Event()
            def native(*args, **kwargs):
                summary = self.native_fixture(*args, **kwargs)
                output = args[3]
                if mutation == "hash":
                    (output / "definition.json").write_bytes(b"changed")
                elif mutation == "unknown":
                    (output / "hidden.zbd").write_bytes(b"not an output")
                elif mutation == "schema":
                    summary["untrusted"] = True
                elif mutation == "duplicate":
                    (output / summary["controllers"][1]["path"]).unlink()
                    summary["controllers"][1] = dict(summary["controllers"][0])
                else:
                    cancel.set()
                return summary
            with self.subTest(mutation=mutation), patch.object(mw3_donor, "_run", side_effect=native):
                with self.assertRaises(ValueError):
                    mw3_donor.read_controller(self.request, self.runtime, self.install, cancellation=cancel)
            self.assertFalse(self.output.exists())
            self.assertEqual(list(self.root.glob(".mw3-donor-*")), [])

    def test_subprocess_argument_limits_and_termination_without_running_a_runtime(self):
        class Process:
            returncode = None
            killed = False
            def poll(self): return None if not self.killed else 1
            def kill(self): self.killed = True
            def wait(self): return 1
        for cancelled in (False, True):
            process, cancel = Process(), threading.Event()
            if cancelled:
                cancel.set()
            with patch.object(mw3_donor.subprocess, "Popen", return_value=process) as start:
                with self.assertRaisesRegex(ValueError, "cancelled" if cancelled else "timed out"):
                    mw3_donor._run(self.runtime, "orion", self.install, self.output,
                                   cancellation=cancel, timeout=0)
                argv = start.call_args.args[0]
                self.assertEqual(argv, [str(self.runtime), "--export-mech-donor", "orion",
                                        "--install", str(self.install), "--output", str(self.output)])
            self.assertTrue(process.killed)

    def test_absolute_output_boundaries_refuse_before_any_creation(self):
        for output in (self.root.parent / (self.root.name + '-escape'), self.install / 'nested/output'):
            with self.subTest(output=output):
                self.request.write_text(json.dumps({'version': 1, 'motion_donor': 'orion', 'output': str(output)}))
                before = sorted(str(path.relative_to(self.root)) for path in self.root.rglob('*'))
                with patch.object(mw3_donor, '_run') as native:
                    with self.assertRaises(ValueError):
                        mw3_donor.read_controller(self.request, self.runtime, self.install)
                    native.assert_not_called()
                self.assertEqual(before, sorted(str(path.relative_to(self.root)) for path in self.root.rglob('*')))

    @unittest.skipUnless(os.name == 'nt', 'Windows 8.3 aliases')
    def test_existing_ancestor_short_names_compare_as_one_directory(self):
        import ctypes
        def short_name(path):
            buffer = ctypes.create_unicode_buffer(32768)
            count = ctypes.windll.kernel32.GetShortPathNameW(str(path), buffer, len(buffer))
            if not count or Path(buffer.value) == path:
                self.skipTest('8.3 aliases unavailable on this volume')
            return Path(buffer.value)
        self.install = self.root / 'long stock installation'
        self.install.mkdir()
        alias = short_name(self.install)
        output = self.install / 'new-parent/output'
        self.request.write_text(json.dumps({'version': 1, 'motion_donor': 'orion', 'output': str(output)}))
        before = list(self.install.iterdir())
        with patch.object(mw3_donor, '_run') as native:
            with self.assertRaisesRegex(ValueError, 'stock installation'):
                mw3_donor.read_controller(self.request, self.runtime, alias)
            native.assert_not_called()
        self.assertEqual(before, list(self.install.iterdir()))
        self.request.write_text(json.dumps({'version': 1, 'motion_donor': 'orion', 'output': str(self.output)}))
        request_alias = short_name(self.root) / self.request.name
        with patch.object(mw3_donor, '_run', side_effect=self.native_fixture):
            result = mw3_donor.read_controller(request_alias, self.runtime, alias)
        self.assertTrue(Path(result['summary']).is_file())

    def test_dangling_output_and_linked_ancestor_refuse_before_launch(self):
        try:
            self.output.symlink_to(self.root / 'missing', target_is_directory=True)
        except OSError as error:
            self.skipTest('symlink privilege unavailable: ' + str(error))
        with patch.object(mw3_donor, '_run') as native:
            with self.assertRaisesRegex(ValueError, 'Linked|Reparse'):
                mw3_donor.read_controller(self.request, self.runtime, self.install)
            native.assert_not_called()
        self.output.unlink()
        self.output.symlink_to(self.install, target_is_directory=True)
        self.request.write_text(json.dumps({'version': 1, 'motion_donor': 'orion', 'output': str(self.output / 'child')}))
        with patch.object(mw3_donor, '_run') as native:
            with self.assertRaisesRegex(ValueError, 'Linked|Reparse'):
                mw3_donor.read_controller(self.request, self.runtime, self.install)
            native.assert_not_called()

    def test_summary_name_and_motions_directory_are_reserved(self):
        for mutation in ('summary', 'motions'):
            def native(*args, **kwargs):
                summary = self.native_fixture(*args, **kwargs)
                output = args[3]
                if mutation == 'summary':
                    row = summary['definition']
                    (output / row['path']).rename(output / 'stock-summary.json')
                    row['path'] = 'stock-summary.json'
                else:
                    (output / 'motions').rename(output / 'elsewhere')
                    for row in summary['motions'].values():
                        row['path'] = row['path'].replace('motions/', 'elsewhere/')
                return summary
            with self.subTest(mutation=mutation), patch.object(mw3_donor, '_run', side_effect=native):
                with self.assertRaises(ValueError):
                    mw3_donor.read_controller(self.request, self.runtime, self.install)
            self.assertFalse(self.output.exists())
            self.assertEqual([], list(self.root.glob('.mw3-donor-*')))

    def test_cleanup_preserves_primary_error_and_attempts_owned_parents(self):
        self.output = self.root / 'new-parent/output'
        self.request.write_text(json.dumps({'version': 1, 'motion_donor': 'orion', 'output': str(self.output)}))
        remove = mw3_donor.shutil.rmtree
        def cleanup_then_error(path):
            remove(path)
            raise OSError('secondary cleanup error')
        with patch.object(mw3_donor, '_run', side_effect=ValueError('primary native failure')):
            with patch.object(mw3_donor.shutil, 'rmtree', side_effect=cleanup_then_error):
                with self.assertRaisesRegex(ValueError, 'primary native failure'):
                    mw3_donor.read_controller(self.request, self.runtime, self.install)
        self.assertFalse(self.output.parent.exists())

    def test_subprocess_stdout_and_stderr_byte_limits_kill_and_wait(self):
        for stream, on_exit in (('stdout', False), ('stderr', False), ('stdout', True), ('stderr', True)):
            class Process:
                returncode = None
                killed = False
                waited = False
                output = None
                def poll(self):
                    if on_exit:
                        self.output.truncate(33)
                        self.returncode = 0
                        return 0
                    return 1 if self.killed else None
                def kill(self): self.killed = True
                def wait(self): self.waited = True
            process = Process()
            def start(*args, **kwargs):
                process.output = kwargs[stream]
                if not on_exit:
                    process.output.truncate(33)
                return process
            with self.subTest(stream=stream, on_exit=on_exit), patch.object(mw3_donor, 'MAX_JSON', 32), patch.object(mw3_donor, 'MAX_LOG', 32):
                with patch.object(mw3_donor.subprocess, 'Popen', side_effect=start):
                    with self.assertRaisesRegex(ValueError, 'output limit'):
                        mw3_donor._run(self.runtime, 'orion', self.install, self.output, timeout=0.1)
            self.assertEqual(process.killed, not on_exit)
            self.assertTrue(process.waited)

    def test_native_authored_output_matches_p01_schemas(self):
        executable = ROOT / 'build/p02' / ('mw3tests.exe' if os.name == 'nt' else 'mw3tests')
        if not executable.is_file():
            self.skipTest('build/p02 mw3tests is required for native fixture schema validation')
        if os.name == 'nt':
            deadline = time.monotonic() + 45
            while True:
                tasks = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq mw3.exe', '/NH'], capture_output=True, check=True)
                if b'mw3.exe' not in tasks.stdout.lower():
                    break
                self.assertLess(time.monotonic(), deadline, 'mw3.exe is running; native tests were not started')
                time.sleep(1)
        folder = self.root / 'native-contracts'
        folder.mkdir()
        environment = dict(os.environ, MW3_TEST='mech_donor_export_authored_archives_end_to_end,mech_source_inventory',
                           MW3_DONOR_TEST_CONTRACT_DIR=str(folder))
        environment.pop('MW3_SKIP', None)
        result = subprocess.run([str(executable)], cwd=ROOT, env=environment, capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((folder / 'controller-0.json').is_file())
        self.assertTrue((folder / 'controller-1.json').is_file())
        self.assertTrue(list(folder.glob('inventory-*.json')))
        for path in folder.glob('*.json'):
            name = 'stock-inventory'
            if path.name.startswith('controller-'):
                name = 'mw3-controller'
            elif path.name == 'stock-summary.json':
                name = 'stock-summary'
            with self.subTest(path=path.name):
                value = mw3_donor.decode(path.read_bytes())
                schema = json.loads((mw3_donor.SCHEMAS / f'{name}-v1.schema.json').read_text())
                require_instance(value, schema)
                mw3_donor._schema(value, name)


@unittest.skipUnless(os.environ.get("MW3_DONOR_CLI_RUNTIME"), "not run, pending the PC: explicit attended CLI opt-in")
class NativeDonorCliChecks(unittest.TestCase):
    def test_successful_authored_export_does_not_start_profiles(self):
        # These are independent fixture writers, never readers of game data.
        def typed(value):
            if isinstance(value, list):
                return struct.pack("<II", 4, len(value) + 1) + b"".join(typed(item) for item in value)
            if isinstance(value, str):
                data = value.encode("ascii")
                return struct.pack("<II", 3, len(data)) + data
            return struct.pack("<Ii", 1, value)

        def archive(path, members):
            body, entries = bytearray(), bytearray()
            for name, data in members:
                entries += struct.pack("<II64sI64sII", len(body), len(data), name.encode("ascii"), 0, b"", 0, 0)
                body += data
            path.write_bytes(body + entries + struct.pack("<II", 1, len(members)))

        def controller(name):
            node, obj = bytearray(0xD0), bytearray(0x90)
            node[:len(name)] = name.encode("ascii")
            struct.pack_into("<I", node, 52, 5)
            struct.pack_into("<i", node, 48, -1)
            struct.pack_into("<ii", node, 76, -1, -1)
            struct.pack_into("<I", obj, 0, 0x28)
            struct.pack_into("<fff", obj, 36, 1, 1, 1)
            struct.pack_into("<12f", obj, 48, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0)
            return bytes(node + obj)

        runtime = Path(os.environ["MW3_DONOR_CLI_RUNTIME"]).resolve()
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bank, cwd, output = root / "stock/zbd", root / "cwd", root / "snapshot"
            bank.mkdir(parents=True)
            cwd.mkdir()
            archive(bank / "reader.zbd", [("dfn_orion.zrd", typed([
                "version", [2], "chicken", [1], "camera", [], "hud", ["cage", ["authored_cage"]],
                "skins", ["Authored", []], "configurations", ["Fixture", []]]))])
            archive(bank / "mechlib.zbd", [("version", struct.pack("<I", 27)), ("format", struct.pack("<I", 1)),
                                           ("mech_orion.flt", controller("mech_orion")),
                                           ("mech_orion_1.flt", controller("mech_orion_1"))])
            motion = (struct.pack("<IfIIff", 4, 1.0, 1, 1, -1.0, 1.0) + struct.pack("<I", 3) + b"hip" +
                      struct.pack("<I", 12) + struct.pack("<6f", *([0] * 6)) +
                      struct.pack("<8f", 0, 0, 0, 1, 0, 0, 0, 1))
            archive(bank / "motion.zbd", [("orion_" + gait, motion)
                                          for gait in ("stand", "step", "walk", "trot", "run", "limp")])
            result = subprocess.run([str(runtime), "--export-mech-donor", "orion", "--install", str(bank.parent),
                                     "--output", str(output)], cwd=cwd, capture_output=True, timeout=20)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            summary = mw3_donor.decode(result.stdout)
            mw3_donor._schema(summary, "stock-summary")
            self.assertEqual(summary["motion_donor"], "orion")
            mw3_donor._output_files(output, summary)
            self.assertEqual(list(cwd.iterdir()), [])

    def test_dispatch_refuses_authored_inputs_before_profile_startup(self):
        runtime = Path(os.environ["MW3_DONOR_CLI_RUNTIME"]).resolve()
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for arguments in (["--inventory-mech-source", str(root / "source"), "--install", str(root / "stock")],
                              ["--export-mech-donor", "invalid", "--install", str(root / "stock"), "--output", str(root / "out")]):
                result = subprocess.run([str(runtime), *arguments], cwd=root, capture_output=True, timeout=20)
                self.assertNotEqual(result.returncode, 0)
                value = mw3_donor.decode(result.stdout)
                self.assertIs(value["ok"], False)
                self.assertEqual(list(root.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
