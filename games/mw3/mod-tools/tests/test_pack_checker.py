"""The pack checker runs the contract 1 check and shows the runtime's content report.

Run from the repository root:
    python -m unittest discover -s games/mw3/mod-tools/tests -p "test_pack_checker.py"
or run this file directly. Standard library only, like tools/packs/test_example_packs.py.
The shared example packs in tests/fixtures/packs are the inputs. No test runs a real
mw3 executable: the tests that ask for a runtime replace the one function that starts
it, pack_checker.run_content_report, and the tests of the runtime call itself replace
subprocess.run and write into the files it is given, so no stand-in executable is
started either.
"""

from __future__ import annotations

import hashlib
import io
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
import unittest.mock
import zipfile
from contextlib import redirect_stdout
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
sys.path.insert(0, str(MOD_TOOLS_DIR))
sys.path.insert(0, str(REPO_ROOT / "tools" / "packs"))

import check_pack
import fill_file_table
import pack_builder
import pack_checker

EXAMPLES = REPO_ROOT / "tests" / "fixtures" / "packs"
EXAMPLE_REPORT = EXAMPLES / "example-content-report.json"

# Broken example packs the contract 1 check itself rejects, so the checker must stop
# before the runtime is called.
BROKEN_BEFORE_RUNTIME = [
    "manifest-unknown-field",
    "payload-executable",
    "visual-target-invalid",
]


def tree_digest(folder: Path) -> str:
    """A hash over every file's path and content, to prove a folder was untouched."""
    digest = hashlib.sha256()
    for path in sorted(folder.rglob("*")):
        if path.is_file():
            digest.update(path.relative_to(folder).as_posix().encode("utf-8"))
            digest.update(path.read_bytes())
    return digest.hexdigest()


def copy_pack(fixture: Path, destination: Path) -> Path:
    shutil.copytree(fixture, destination)
    return destination


def make_report(pack_id: str, **source_overrides) -> dict:
    """A small valid content report whose one pack source has the given id."""
    source = {
        "id": pack_id,
        "name": f"Pack {pack_id}",
        "version": "1.0.0",
        "origin": "pack",
        "location": f"packs/{pack_id}",
        "used": True,
        "counts_for_multiplayer": True,
        "adds": {},
        "ticked_for": ["ia", "mp"],
        "problems": [],
    }
    source.update(source_overrides)
    return {
        "report_version": "1.0",
        "game_id": "mw3",
        "runtime_version": "0.0.0-test",
        "sources": [source],
        "problems": [],
    }


class FakeRuntime:
    """A stand-in for pack_checker.run_content_report.

    Records what it was given — the pack library's files and the write dir as they
    were during the call — and returns the output the test set, or raises its error.
    """

    def __init__(self, output: str | None = None, error: Exception | None = None) -> None:
        self.output = output
        self.error = error
        self.calls: list[dict] = []

    def __call__(self, runtime_exe, install_dir, write_dir, pack_library) -> str:
        pack_library = Path(pack_library)
        write_dir = Path(write_dir)
        self.calls.append(
            {
                "runtime_exe": str(runtime_exe),
                "install_dir": Path(install_dir),
                "write_dir": write_dir,
                "write_dir_exists": write_dir.is_dir(),
                "ia_ticks": (write_dir / "campaigns/ia/mods.txt").read_text(encoding="utf-8")
                if (write_dir / "campaigns/ia/mods.txt").is_file()
                else None,
                "pack_library": pack_library,
                "library_files": sorted(
                    path.relative_to(pack_library).as_posix()
                    for path in pack_library.rglob("*")
                    if path.is_file()
                ),
            }
        )
        if self.error is not None:
            raise self.error
        assert self.output is not None
        return self.output


class RecordedRun:
    """A stand-in for subprocess.run that writes into the files it is given.

    No stand-in executable is started: the checker's one call to subprocess.run is
    replaced, and this fake writes the bytes the test chose into the open file
    objects the checker passed as stdout= and stderr=, the way the real runtime
    writes into them. A timeout is simulated by raising, like subprocess.run does
    after it has killed the process.
    """

    def __init__(
        self,
        stdout: bytes = b"",
        stderr: bytes = b"",
        returncode: int = 0,
        raises: Exception | None = None,
    ) -> None:
        self.stdout = stdout
        self.stderr = stderr
        self.returncode = returncode
        self.raises = raises
        self.calls: list[dict] = []

    def __call__(self, command, **kwargs):
        self.calls.append({"command": command, "kwargs": kwargs})
        if self.raises is not None:
            raise self.raises
        for key, payload in (("stdout", self.stdout), ("stderr", self.stderr)):
            stream = kwargs.get(key)
            if stream is not None and stream is not subprocess.PIPE:
                stream.write(payload)
                stream.flush()
        return subprocess.CompletedProcess(command, self.returncode)


class PackCheckerTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "game"
        self.install.mkdir()

    def run_checker(
        self, arguments: list[str], runtime: FakeRuntime | None = None
    ) -> tuple[int, str]:
        """Run pack_checker.main with the fake runtime in place; return (exit code, output)."""
        if runtime is None:
            runtime = FakeRuntime(error=AssertionError("the runtime must not be called"))
        printed = io.StringIO()
        runtime_replaced = unittest.mock.patch.object(pack_checker, "run_content_report", runtime)
        with runtime_replaced, redirect_stdout(printed):
            exit_code = pack_checker.main(arguments)
        return exit_code, printed.getvalue()

    def run_checker_with_a_recorded_run(
        self, arguments: list[str], recorded: RecordedRun
    ) -> tuple[int, str]:
        """Run pack_checker.main with subprocess.run replaced; return (exit code, output).

        run_content_report itself is NOT replaced here: these tests go through the
        real runtime call, with only the process start faked.
        """
        printed = io.StringIO()
        run_replaced = unittest.mock.patch.object(pack_checker.subprocess, "run", recorded)
        with run_replaced, redirect_stdout(printed):
            exit_code = pack_checker.main(arguments)
        return exit_code, printed.getvalue()

    def runtime_call_paths(self) -> tuple[Path, Path, Path, Path]:
        """A write dir inside this test's temporary folder, for direct calls."""
        write_dir = self.root / "write-dir"
        write_dir.mkdir(exist_ok=True)
        return Path("mw3"), self.install, write_dir, self.root / "pack-library"

    def runtime_arguments(self, pack: Path) -> list[str]:
        return [str(pack), "--runtime", "mw3", "--install", str(self.install)]

    def test_the_contract_check_is_imported_not_copied(self) -> None:
        self.assertIs(pack_checker.check_pack, check_pack)

    def test_stock_shares_use_the_supplied_native_runtime_and_install(self) -> None:
        pack = copy_pack(EXAMPLES / "valid/gameplay-only", self.root / "shares")
        registry = pack / "mod/zbd/mech-stock-shares.json"
        registry.parent.mkdir(parents=True, exist_ok=True)
        registry.write_text('{"version":1,"shares":[]}', encoding="utf-8")
        manifest_path = pack / "pack.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest["files"]["mod/zbd/mech-stock-shares.json"] = {
            "sha256": hashlib.sha256(registry.read_bytes()).hexdigest(),
            "bytes": registry.stat().st_size,
        }
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        report = FakeRuntime(output=json.dumps(make_report(manifest["id"])))
        for accepted in (True, False):
            with self.subTest(accepted=accepted):
                native = subprocess.CompletedProcess(
                    [],
                    0 if accepted else 1,
                    stdout="stock-shares-v1: valid\n" if accepted else "stock target missing\n",
                    stderr="",
                )
                with unittest.mock.patch.object(
                    check_pack.subprocess, "run", return_value=native
                ) as run:
                    exit_code, output = self.run_checker(self.runtime_arguments(pack), report)
                self.assertEqual(exit_code, 0 if accepted else 1, output)
                self.assertEqual(len(run.call_args_list), 1)
                command = run.call_args.args[0]
                self.assertEqual(command[0], str(Path("mw3").resolve()))
                self.assertEqual(command[-1], str(self.install.resolve()))
                self.assertIn("--check-stock-shares", command)
        exit_code, output = self.run_checker([str(pack)])
        self.assertEqual(exit_code, 1)
        self.assertIn("resolution not verified", output)
        exit_code, output = self.run_checker(
            [str(pack), "--runtime", "mw3", "--install", str(self.root / "absent")]
        )
        self.assertEqual(exit_code, 2, output)
        self.assertIn("no game folder", output)

    def test_valid_example_packs_pass_and_print_the_report(self) -> None:
        for fixture in sorted((EXAMPLES / "valid").iterdir()):
            with self.subTest(pack=fixture.name):
                pack = copy_pack(fixture, self.root / fixture.name)
                manifest = json.loads((pack / "pack.json").read_text(encoding="utf-8"))
                pack_id = manifest["id"]
                report = make_report(
                    pack_id,
                    adds={
                        "mechs": [{"name": "example_thor_b", "title": "Example Thor B"}],
                        "visuals": [
                            {
                                "name": "mech-model:thor/model/0",
                                "target": "mech-model:thor",
                                "kind": "model",
                            }
                        ],
                    },
                )
                runtime = FakeRuntime(output=json.dumps(report))

                exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

                self.assertEqual(exit_code, 0)
                self.assertIn("the pack passes the contract 1 check", output)
                self.assertIn(f"pack {pack_id}", output)
                self.assertIn("the game uses this pack, ticked for ia, mp", output)
                self.assertIn("adds mechs:", output)
                self.assertIn("example_thor_b (Example Thor B)", output)
                self.assertIn("adds visuals:", output)
                self.assertIn("mech-model:thor/model/0, target mech-model:thor, model", output)
                self.assertIn("0 errors, 0 warnings", output)
                # The runtime was called once, with the pack in a temporary library
                # folder named by the pack's id, a write dir and the game folder.
                self.assertEqual(len(runtime.calls), 1)
                call = runtime.calls[0]
                self.assertEqual(call["runtime_exe"], "mw3")
                self.assertEqual(call["install_dir"], self.install)
                self.assertTrue(call["write_dir_exists"])
                manifest = json.loads((pack / "pack.json").read_text(encoding="utf-8"))
                self.assertEqual(
                    call["ia_ticks"], f"mod={manifest['id']}\n" if "gameplay" in manifest else None
                )
                self.assertIn(f"{pack_id}/pack.json", call["library_files"])
                # The temporary folder was removed once the check ended.
                self.assertFalse(call["pack_library"].exists())
                self.assertFalse(call["write_dir"].exists())

    def test_broken_example_packs_stop_before_the_runtime(self) -> None:
        self.assertGreaterEqual(len(BROKEN_BEFORE_RUNTIME), 3)
        for name in BROKEN_BEFORE_RUNTIME:
            with self.subTest(pack=name):
                pack = copy_pack(EXAMPLES / "broken" / name, self.root / name)
                runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))

                exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

                self.assertEqual(exit_code, 1)
                self.assertIn(f"{name}:", output)
                self.assertIn("the game was not asked", output)
                self.assertEqual(runtime.calls, [])

    def test_no_runtime_runs_the_contract_check_only(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(output=json.dumps(make_report("example-gameplay")))

        exit_code, output = self.run_checker([str(pack)], runtime)

        self.assertEqual(exit_code, 0)
        self.assertIn("the pack passes the contract 1 check", output)
        self.assertIn("the game was not asked", output)
        self.assertEqual(runtime.calls, [])

    def test_no_runtime_with_a_broken_pack_exits_1(self) -> None:
        pack = copy_pack(EXAMPLES / "broken" / "payload-executable", self.root / "broken")
        exit_code, output = self.run_checker([str(pack)])
        self.assertEqual(exit_code, 1)
        self.assertIn("payload-executable:", output)
        self.assertIn("the game was not asked", output)

    def test_report_with_unused_item_and_problems(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "visuals-only", self.root / "visuals-only")
        report = make_report(
            "example-visuals",
            adds={
                "skins": [
                    {
                        "name": "Example Stripe",
                        "target": "mech-model:no_such_model",
                        "used": False,
                    }
                ]
            },
        )
        report["sources"][0]["problems"] = [
            {
                "code": "visual-target-unknown",
                "severity": "error",
                "message": "The skin Example Stripe is for a model nothing provides.",
                "file": "pack.json",
            },
            {
                "code": "mod-needs-missing",
                "severity": "warning",
                "message": "It needs Base, which is not in the mods folder.",
                "file": "mod.txt",
                "line": 6,
            },
        ]
        # A problem that belongs to no single source is printed too.
        report["problems"] = [
            {
                "code": "mod-conflicts",
                "severity": "warning",
                "message": "It conflicts with another mod.",
            }
        ]
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 1)
        self.assertIn("adds skins:", output)
        self.assertIn("Example Stripe, target mech-model:no_such_model -- not used", output)
        self.assertIn(
            "error visual-target-unknown: The skin Example Stripe is for a model nothing "
            "provides. (pack.json)",
            output,
        )
        self.assertIn(
            "warning mod-needs-missing: It needs Base, which is not in the mods folder. "
            "(mod.txt, line 6)",
            output,
        )
        self.assertIn("warning mod-conflicts: It conflicts with another mod.", output)
        # Errors print before warnings.
        self.assertLess(
            output.index("error visual-target-unknown"),
            output.index("warning mod-needs-missing"),
        )
        self.assertLess(
            output.index("error visual-target-unknown"),
            output.index("warning mod-conflicts"),
        )
        self.assertIn("1 error, 2 warnings", output)

    def test_a_problem_with_an_absolute_path_prints_no_path_of_the_players_machine(self) -> None:
        # Contract 3 keeps an absolute path of the player's machine out of a
        # report's message; whatever the runtime put there, the checker prints
        # "(a path was removed)" for a message — in every form: a drive letter
        # with either slash, two leading backslashes, and a leading slash.
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        absolute_paths = [
            r"C:\Users\player\packs\example-gameplay\mod.txt",
            r"D:/packs/example-gameplay/mod.txt",
            r"\\server\share\packs\example-gameplay\mod.txt",
            "/home/player/packs/example-gameplay/mod.txt",
        ]
        problems = []
        for index, path in enumerate(absolute_paths):
            problems.append(
                {
                    "code": "mod-needs-missing",
                    "severity": "warning",
                    "message": f"It failed at {path} just now.",
                    "file": "mod.txt",
                }
            )
        report = make_report("example-gameplay")
        report["sources"][0]["problems"] = problems
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 0)
        for path in absolute_paths:
            self.assertNotIn(path, output)
        self.assertEqual(output.count("(a path was removed)"), len(absolute_paths))
        self.assertEqual(output.count("(mod.txt)"), len(absolute_paths))
        self.assertIn("0 errors, 4 warnings", output)

    def test_report_problem_files_are_portable_pack_paths(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        paths = [
            ("skins (v2)/stripe.bwtex", True), ("visuals/é/x.bwtex", True),
            ("visuals/Ã©/x.bwtex", True), ("a+b/c.bwtex", True),
            ("skins (/stripe.bwtex", True),
            ("/x", False), (r"C:\x", False), ("C:/x", False), (r"\\server\x", False),
            ("../x", False), ("a/../x", False), (r"a\x", False), ("", False),
            ("a//x", False), ("./x", False), ("a/./x", False), ("a/", False),
            ("C:x", False), ("a./x", False), ("a /x", False), ("a\n/x", False),
            ("a?/x", False), ("CON/x", False),
        ]
        for global_problem in [False, True]:
            for path, accepted in paths:
                with self.subTest(path=path, global_problem=global_problem):
                    report = make_report("example-gameplay")
                    source = report["sources"][0]
                    problems = report["problems"] if global_problem else source["problems"]
                    problems.append({
                        "code": "visual-skin-lod-fallback", "severity": "warning",
                        "message": "Model thor uses a base texture.", "file": path,
                    })
                    runtime = FakeRuntime(output=json.dumps(report))
                    exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)
                    self.assertEqual(exit_code, 0 if accepted else 2)
                    if accepted:
                        self.assertIn(f"({path})", output)
                    else:
                        self.assertIn("the runtime's report could not be read", output)
                        self.assertIn("unsafe file path", output)
                        self.assertNotIn("0 errors", output)

    def test_warnings_alone_exit_zero_and_are_counted(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = make_report("example-gameplay")
        report["sources"][0]["problems"] = [
            {
                "code": "mod-needs-missing",
                "severity": "warning",
                "message": "It needs Base, which is not in the mods folder.",
                "file": "mod.txt",
                "line": 6,
            }
        ]
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 0)
        self.assertIn("warning mod-needs-missing", output)
        self.assertIn("0 errors, 1 warning", output)

    def test_a_pack_the_runtime_leaves_out_is_said_so(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = make_report("example-gameplay", used=False)
        report["sources"][0]["problems"] = [
            {
                "code": "pack-id-clash",
                "severity": "error",
                "message": "A player mod has the same name.",
            }
        ]
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 1)
        self.assertIn("the game leaves this whole pack out", output)
        self.assertIn("error pack-id-clash", output)
        self.assertIn("1 error, 0 warnings", output)

    def test_runtime_only_problem_is_found(self) -> None:
        # broken/visual-target-unknown passes the contract 1 check; only the
        # runtime can find that nothing provides the skin's target.
        pack = copy_pack(EXAMPLES / "broken" / "visual-target-unknown", self.root / "vtu")
        self.assertEqual(check_pack.check_pack(pack), [])
        manifest = json.loads((pack / "pack.json").read_text(encoding="utf-8"))
        report = make_report(
            manifest["id"],
            adds={
                "skins": [
                    {
                        "name": "Example Stripe",
                        "target": "mech-model:no_such_model",
                        "used": False,
                    }
                ]
            },
        )
        report["sources"][0]["problems"] = [
            {
                "code": "visual-target-unknown",
                "severity": "error",
                "message": "No enabled pack or the game provides the model no_such_model.",
                "file": "pack.json",
            }
        ]
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 1)
        self.assertIn("the pack passes the contract 1 check", output)
        self.assertIn("error visual-target-unknown", output)
        self.assertIn("-- not used", output)
        self.assertIn("1 error, 0 warnings", output)

    def test_report_1_4_skin_lod_items_are_read_and_displayed(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "visuals-only", self.root / "visuals-only")
        text = (EXAMPLES / "example-content-report-skin-lod.json").read_text(encoding="utf-8")
        report = pack_checker.parse_report(text)
        self.assertEqual(report["report_version"], "1.4")
        runtime = FakeRuntime(output=text)

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 0)
        self.assertIn("Example Stripe (LOD 0)", output)
        self.assertIn("Example Stripe (LOD 1)", output)
        self.assertIn("0 errors, 0 warnings", output)

        for name in ["Desert (Alt)", "Foo.", "Stripe!", "Stripe+", "Stripe "]:
            with self.subTest(name=name):
                for item in report["sources"][1]["adds"]["skins"]:
                    item["name"] = name
                    item["used"] = item["lod"] == 0
                runtime = FakeRuntime(output=json.dumps(report))
                exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)
                self.assertEqual(exit_code, 0)
                lines = output.splitlines()
                self.assertTrue(any(f"{name} (LOD 0)" in line and "-- not used" not in line
                                    for line in lines))
                self.assertTrue(any(f"{name} (LOD 1)" in line and "-- not used" in line
                                    for line in lines))

        self.assertEqual(pack_checker._item_line({"name": "Vintage (Alt)", "kind": "skin"}),
                         "Vintage (Alt), skin")

    def test_report_with_an_unknown_major_version_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = make_report("example-gameplay")
        report["report_version"] = "2.0"
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("2.0", output)
        self.assertNotIn("0 errors", output)

    def test_report_with_an_unknown_field_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = make_report("example-gameplay")
        report["sources"][0]["surprise"] = 1
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("unknown field", output)

    def test_report_missing_a_required_field_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = make_report("example-gameplay")
        del report["runtime_version"]
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("runtime_version", output)

    def test_report_that_is_not_json_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(output="the runtime printed something else")

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)

    def test_report_that_does_not_name_the_pack_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(output=json.dumps(make_report("some-other-pack")))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("does not name pack example-gameplay", output)

    def test_a_report_naming_the_pack_more_than_once_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = make_report("example-gameplay")
        # A second source for the same pack, this one with an error: with two
        # sources for one pack the report is ambiguous — one may be clean while
        # the other holds an error — so it is unreadable, never a clean pack.
        clashing = make_report("example-gameplay")["sources"][0]
        clashing["problems"] = [
            {
                "code": "pack-id-clash",
                "severity": "error",
                "message": "A player mod has the same name.",
            }
        ]
        report["sources"].append(clashing)
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("it names pack example-gameplay more than once", output)
        self.assertNotIn("0 errors", output)

    def test_a_timeout_exits_2(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(
            error=subprocess.TimeoutExpired(cmd="mw3", timeout=pack_checker.RUNTIME_TIMEOUT_SECONDS)
        )

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("did not answer", output)

    def test_a_missing_runtime_exits_2(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(error=FileNotFoundError("mw3"))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("no runtime found", output)

    def test_a_nonzero_runtime_exit_exits_2(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(
            error=pack_checker.RuntimeFailedError("the runtime exited with code 3: boom")
        )

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("exited with code 3", output)

    def test_a_report_that_is_not_utf8_exits_2(self) -> None:
        # These tests go through the real run_content_report with only
        # subprocess.run replaced, so no stand-in executable is started.
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = json.dumps(make_report("example-gameplay")).encode("utf-8")
        # A broken byte inside a pack name: a reader that repairs invalid bytes
        # would let this report through and the pack would check clean.
        report = report.replace(b"Pack example-gameplay", b"Pack example-gameplay\xff")
        recorded = RecordedRun(stdout=report)

        exit_code, output = self.run_checker_with_a_recorded_run(
            self.runtime_arguments(pack), recorded
        )

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("not UTF-8", output)
        self.assertNotIn("0 errors", output)
        self.assertEqual(len(recorded.calls), 1)

    def test_a_report_larger_than_the_cap_exits_2(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        recorded = RecordedRun(stdout=b"x" * (pack_checker.MAX_REPORT_BYTES + 1))

        exit_code, output = self.run_checker_with_a_recorded_run(
            self.runtime_arguments(pack), recorded
        )

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("longer than", output)
        self.assertNotIn("0 errors", output)
        self.assertEqual(len(recorded.calls), 1)

    def test_a_large_standard_error_with_a_valid_report_still_succeeds(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = json.dumps(make_report("example-gameplay")).encode("utf-8")
        # Far more standard error than the failure-message limit: read through a
        # capped pipe this would block the runtime on a full pipe and be reported
        # as a timeout.
        recorded = RecordedRun(stdout=report, stderr=b"noise\n" * 200_000)

        exit_code, output = self.run_checker_with_a_recorded_run(
            self.runtime_arguments(pack), recorded
        )

        self.assertEqual(exit_code, 0)
        self.assertIn("0 errors, 0 warnings", output)
        self.assertEqual(len(recorded.calls), 1)

    def test_a_timeout_exits_2_with_the_standard_phrase(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        recorded = RecordedRun(
            raises=subprocess.TimeoutExpired(
                cmd="mw3", timeout=pack_checker.RUNTIME_TIMEOUT_SECONDS
            )
        )

        exit_code, output = self.run_checker_with_a_recorded_run(
            self.runtime_arguments(pack), recorded
        )

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("did not answer", output)
        self.assertEqual(len(recorded.calls), 1)

    def test_the_runtime_is_started_with_files_not_pipes(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        report = json.dumps(make_report("example-gameplay")).encode("utf-8")
        recorded = RecordedRun(stdout=report)

        exit_code, _output = self.run_checker_with_a_recorded_run(
            self.runtime_arguments(pack), recorded
        )

        self.assertEqual(exit_code, 0)
        self.assertEqual(len(recorded.calls), 1)
        call = recorded.calls[0]
        # The command is a list of arguments, started with no shell.
        self.assertIsInstance(call["command"], list)
        self.assertEqual(call["command"][0], "mw3")
        self.assertIn("--content-report", call["command"])
        self.assertFalse(call["kwargs"].get("shell", False))
        self.assertIs(call["kwargs"].get("stdin"), subprocess.DEVNULL)
        self.assertEqual(call["kwargs"].get("timeout"), pack_checker.RUNTIME_TIMEOUT_SECONDS)
        stdout_file = call["kwargs"].get("stdout")
        stderr_file = call["kwargs"].get("stderr")
        for stream in (stdout_file, stderr_file):
            # Each stream is its own open file, not subprocess.PIPE, inside the
            # temporary folder the run already has.
            self.assertIsInstance(stream, io.IOBase)
            self.assertIsNot(stream, subprocess.PIPE)
            self.assertTrue(Path(stream.name).parent.name.startswith("mw3pack-check-"))
        self.assertNotEqual(stdout_file.name, stderr_file.name)
        self.assertEqual(Path(stdout_file.name).parent, Path(stderr_file.name).parent)

    def test_a_missing_game_folder_exits_2(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(output=json.dumps(make_report("example-gameplay")))

        exit_code, output = self.run_checker(
            [str(pack), "--runtime", "mw3", "--install", str(self.root / "no-such-game")],
            runtime,
        )

        self.assertEqual(exit_code, 2)
        self.assertIn("no game folder", output)
        self.assertEqual(runtime.calls, [])

    def test_runtime_without_install_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        exit_code, output = self.run_checker([str(pack), "--runtime", "mw3"])
        self.assertEqual(exit_code, 2)
        self.assertIn("--install", output)

    def test_install_without_runtime_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        exit_code, output = self.run_checker([str(pack), "--install", str(self.install)])
        self.assertEqual(exit_code, 2)
        self.assertIn("--runtime", output)

    def test_an_argument_that_is_no_pack_exits_2(self) -> None:
        exit_code, output = self.run_checker([str(self.root / "missing")])
        self.assertEqual(exit_code, 2)
        self.assertIn("not a pack folder", output)

    def test_mw3pack_input_is_unpacked_checked_and_left_unchanged(self) -> None:
        source = copy_pack(EXAMPLES / "valid" / "gameplay-and-visuals", self.root / "source")
        archive = pack_builder.build_pack(source, self.root / "out")
        original_bytes = archive.read_bytes()
        report = make_report(
            "example-both",
            adds={"mechs": [{"name": "example_thor_b", "title": "Example Thor B"}]},
        )
        runtime = FakeRuntime(output=json.dumps(report))

        exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)

        self.assertEqual(exit_code, 0)
        self.assertIn("the pack passes the contract 1 check", output)
        self.assertIn("adds mechs:", output)
        self.assertIn("0 errors, 0 warnings", output)
        # The archive was unpacked into the temporary library, not modified.
        self.assertEqual(archive.read_bytes(), original_bytes)
        call = runtime.calls[0]
        self.assertIn("example-both/pack.json", call["library_files"])
        self.assertIn("example-both/mod/mod.txt", call["library_files"])
        self.assertFalse(call["pack_library"].exists())

    def test_a_cleanup_failure_keeps_the_exit_code_and_hides_the_folder(self) -> None:
        # Both temporary folders (the unpack one and the run one) are made with
        # ignore_cleanup_errors: on Windows a process that outlives the runtime can
        # still hold a file in one for a moment, so removing it can fail once. That
        # failure must not change the exit code or print the folder's path.
        source = copy_pack(EXAMPLES / "valid" / "gameplay-and-visuals", self.root / "source")
        archive = pack_builder.build_pack(source, self.root / "out")
        runtime = FakeRuntime(output=json.dumps(make_report("example-both")))
        created: list[str] = []
        kwargs_seen: list[dict] = []
        real_temporary_directory = tempfile.TemporaryDirectory

        def recording_temporary_directory(*args, **kwargs):
            kwargs_seen.append(kwargs)
            directory = real_temporary_directory(*args, **kwargs)
            created.append(directory.name)
            return directory

        def failing_unlink(path, *args, **kwargs):
            # A file in a temporary folder is still held open, so removing it fails.
            raise OSError(f"cannot remove {path} right now")

        with (
            unittest.mock.patch.object(
                tempfile, "TemporaryDirectory", recording_temporary_directory
            ),
            unittest.mock.patch.object(os, "unlink", failing_unlink),
        ):
            exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)

        self.assertEqual(exit_code, 0)
        self.assertIn("0 errors, 0 warnings", output)
        # Both temporary folders asked for cleanup errors to be ignored, and
        # neither folder's path was printed.
        self.assertEqual(len(kwargs_seen), 2)
        for kwargs in kwargs_seen:
            self.assertTrue(kwargs.get("ignore_cleanup_errors"))
        for name in created:
            self.assertNotIn(name, output)
        # Remove what the failing cleanup left behind, now that unlink works again.
        for name in created:
            shutil.rmtree(name, ignore_errors=True)

    def test_mw3pack_with_an_unsafe_entry_is_refused(self) -> None:
        archive = self.root / "evil.mw3pack"
        with zipfile.ZipFile(archive, "w") as evil:
            evil.writestr("../evil.txt", "nope")
            evil.writestr("pack.json", "{}")
        runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))

        exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("refusing to unpack", output)
        self.assertIn("../evil.txt", output)
        self.assertEqual(runtime.calls, [])

    def test_mw3pack_with_a_link_entry_is_refused(self) -> None:
        archive = self.root / "link.mw3pack"
        with zipfile.ZipFile(archive, "w") as linked:
            info = zipfile.ZipInfo("linked.txt")
            # A ZIP entry is a link when its Unix mode says S_IFLNK.
            info.external_attr = (stat.S_IFLNK | 0o777) << 16
            linked.writestr(info, "pack.json")
        runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))

        exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("is a link", output)
        self.assertEqual(runtime.calls, [])

    def test_mw3pack_with_a_repeated_entry_name_is_refused(self) -> None:
        archive = self.root / "repeated.mw3pack"
        with zipfile.ZipFile(archive, "w") as repeated:
            repeated.writestr("pack.json", "{}")
            repeated.writestr("mod/mod.txt", "first")
            repeated.writestr("mod/mod.txt", "second")
        runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))

        exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("refusing to unpack", output)
        self.assertIn("appears more than once", output)
        self.assertIn("mod/mod.txt", output)
        self.assertEqual(runtime.calls, [])

    def test_mw3pack_with_entries_clashing_in_letter_case_is_refused(self) -> None:
        archive = self.root / "case-clash.mw3pack"
        with zipfile.ZipFile(archive, "w") as clashing:
            clashing.writestr("pack.json", "{}")
            clashing.writestr("mod/skin.bwtex", "one")
            clashing.writestr("mod/Skin.bwtex", "two")
        runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))

        exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("refusing to unpack", output)
        self.assertIn("differ only in letter case", output)
        self.assertIn("mod/skin.bwtex", output)
        self.assertIn("mod/Skin.bwtex", output)
        self.assertEqual(runtime.calls, [])

    def test_mw3pack_with_a_file_and_a_folder_of_the_same_name_is_refused(self) -> None:
        archive = self.root / "file-folder.mw3pack"
        with zipfile.ZipFile(archive, "w") as clashing:
            clashing.writestr("pack.json", "{}")
            clashing.writestr("mod", "a file")
            clashing.writestr("mod/skin.bwtex", "inside it")
        runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))

        exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("both a file and a folder", output)
        self.assertIn("'mod'", output)
        self.assertEqual(runtime.calls, [])

    def test_mw3pack_with_a_file_and_a_dir_entry_of_the_same_name_is_refused(self) -> None:
        # "mod/" and "mod" are the same entry name once the trailing slash is gone.
        archive = self.root / "dir-file.mw3pack"
        with zipfile.ZipFile(archive, "w") as clashing:
            clashing.writestr("pack.json", "{}")
            clashing.writestr("mod/", "")
            clashing.writestr("mod", "a file")
        runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))

        exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("appears more than once", output)
        self.assertIn("'mod'", output)
        self.assertEqual(runtime.calls, [])

    def test_a_refused_archive_is_not_unpacked_at_all(self) -> None:
        archive = self.root / "clash.mw3pack"
        with zipfile.ZipFile(archive, "w") as clashing:
            clashing.writestr("pack.json", "{}")
            clashing.writestr("mod/skin.bwtex", "one")
            clashing.writestr("mod/Skin.bwtex", "two")
        destination = self.root / "unpacked"

        with self.assertRaises(pack_checker.UnsafeArchiveError) as raised:
            pack_checker.unpack_archive(archive, destination)

        self.assertIn("differ only in letter case", str(raised.exception))
        # The clash was rejected before anything was extracted.
        self.assertFalse(destination.exists())

    def test_mw3pack_over_the_entry_limit_is_refused(self) -> None:
        archive = self.root / "too-many.mw3pack"
        with zipfile.ZipFile(archive, "w") as many:
            many.writestr("pack.json", "{}")
            many.writestr("a.txt", "a")
            many.writestr("b.txt", "b")
        runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))
        destination = self.root / "unpacked"

        with unittest.mock.patch.object(pack_checker, "MAX_ARCHIVE_ENTRIES", 2):
            exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)
            with self.assertRaises(pack_checker.UnsafeArchiveError) as raised:
                pack_checker.unpack_archive(archive, destination)

        self.assertEqual(exit_code, 2)
        self.assertIn("more than the limit", output)
        self.assertIn("3 entries", output)
        self.assertEqual(runtime.calls, [])
        self.assertIn("more than the limit of 2", str(raised.exception))
        self.assertFalse(destination.exists())

    def test_mw3pack_over_the_total_size_limit_is_refused(self) -> None:
        archive = self.root / "too-big.mw3pack"
        with zipfile.ZipFile(archive, "w") as big:
            big.writestr("pack.json", "{}")
            big.writestr("payload.bin", "x" * 100)
        runtime = FakeRuntime(output=json.dumps(make_report("any-pack")))
        destination = self.root / "unpacked"

        with unittest.mock.patch.object(pack_checker, "MAX_ARCHIVE_UNCOMPRESSED_BYTES", 10):
            exit_code, output = self.run_checker(self.runtime_arguments(archive), runtime)
            with self.assertRaises(pack_checker.UnsafeArchiveError) as raised:
                pack_checker.unpack_archive(archive, destination)

        self.assertEqual(exit_code, 2)
        self.assertIn("more than the limit", output)
        self.assertIn("uncompressed", output)
        self.assertEqual(runtime.calls, [])
        self.assertIn("more than the limit of 10", str(raised.exception))
        self.assertFalse(destination.exists())

    def test_unpack_stops_an_entry_that_passes_its_declared_size(self) -> None:
        archive = self.root / "lying.mw3pack"
        with zipfile.ZipFile(archive, "w") as lying:
            lying.writestr("pack.json", "{}")
            lying.writestr("big.bin", b"x" * 100)
        real_infolist = zipfile.ZipFile.infolist
        real_open = zipfile.ZipFile.open

        def lying_infolist(self):
            infos = real_infolist(self)
            for info in infos:
                if info.filename == "big.bin":
                    info.file_size = 5
            return infos

        def lying_open(self, info, *args, **kwargs):
            if info.filename == "big.bin":
                return io.BytesIO(b"x" * 100)
            return real_open(self, info, *args, **kwargs)

        destination = self.root / "unpacked"
        with (
            unittest.mock.patch.object(zipfile.ZipFile, "infolist", lying_infolist),
            unittest.mock.patch.object(zipfile.ZipFile, "open", lying_open),
            self.assertRaises(pack_checker.UnsafeArchiveError) as raised,
        ):
            pack_checker.unpack_archive(archive, destination)

        self.assertIn("more than its declared 5 bytes", str(raised.exception))
        self.assertIn("big.bin", str(raised.exception))

    def test_copy_entry_copies_an_honest_entry_completely(self) -> None:
        sink = io.BytesIO()
        pack_checker._copy_entry(io.BytesIO(b"hello"), sink, 100, "ok.bin")
        self.assertEqual(sink.getvalue(), b"hello")

    def test_copy_entry_refuses_an_entry_past_its_declared_size(self) -> None:
        sink = io.BytesIO()
        with self.assertRaises(pack_checker.UnsafeArchiveError) as raised:
            pack_checker._copy_entry(io.BytesIO(b"x" * 100), sink, 5, "big.bin")
        self.assertIn("more than its declared 5 bytes", str(raised.exception))
        # Copying stopped one byte past the declared size.
        self.assertEqual(len(sink.getvalue()), 6)

    def test_a_pack_folder_with_a_case_clash_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        (pack / "mod" / "a.txt").write_text("a\n", encoding="utf-8")
        (pack / "mod" / "A.txt").write_text("A\n", encoding="utf-8")
        if len(list((pack / "mod").iterdir())) < 4:
            # A case-insensitive file system cannot hold both spellings at once
            # (the second write replaces the first, leaving three entries).
            self.skipTest("this file system cannot hold two names differing only in case")

        exit_code, output = self.run_checker(self.runtime_arguments(pack))

        self.assertEqual(exit_code, 2)
        self.assertIn("differ only in letter case", output)
        self.assertIn("a.txt", output)

    def test_a_pack_folder_listing_with_a_case_clash_is_refused(self) -> None:
        # This goes through the checker itself, so the clash check cannot be dropped
        # from the folder path unnoticed: the listing is patched to hold two
        # pack-relative paths that differ only in letter case (a case-sensitive disk
        # is not always at hand).
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        clashing = ["mod/mod.txt", "mod/MOD.TXT"]
        with unittest.mock.patch.object(pack_checker, "_pack_file_paths", return_value=clashing):
            exit_code, output = self.run_checker(self.runtime_arguments(pack))
        self.assertEqual(exit_code, 2)
        self.assertIn("differ only in letter case", output)
        self.assertIn("mod/MOD.TXT", output)

    def test_a_pack_folder_that_is_a_link_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        link = self.root / "linked-pack"
        try:
            os.symlink(pack, link)
        except (OSError, NotImplementedError) as error:
            # Windows refuses to create symlinks without the privilege; then there
            # is no link to test with here.
            self.skipTest(f"cannot create a symbolic link: {error}")

        exit_code, output = self.run_checker(self.runtime_arguments(link))

        self.assertEqual(exit_code, 2)
        self.assertIn("symbolic link or junction", output)
        self.assertIn("linked-pack", output)

    def test_runtime_output_longer_than_the_limit_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(output="x" * (pack_checker.MAX_REPORT_BYTES + 1))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("the runtime's report could not be read", output)
        self.assertIn("longer than", output)
        self.assertNotIn("0 errors", output)

    def test_a_pack_folder_is_never_modified(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        digest = tree_digest(pack)
        runtime = FakeRuntime(output=json.dumps(make_report("example-gameplay")))

        exit_code, _ = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 0)
        self.assertEqual(tree_digest(pack), digest)

    def test_a_folder_containing_a_symbolic_link_is_refused(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        outside = self.root / "outside.txt"
        outside.write_text("content from outside the pack\n", encoding="utf-8")
        try:
            os.symlink(outside, pack / "mod" / "linked.txt")
        except (OSError, NotImplementedError) as error:
            # Windows refuses to create symlinks without the privilege; then there
            # is no link to test with here.
            self.skipTest(f"cannot create a symbolic link: {error}")

        exit_code, output = self.run_checker(self.runtime_arguments(pack))

        self.assertEqual(exit_code, 2)
        self.assertIn("symbolic link or junction", output)
        self.assertIn("linked.txt", output)

    def test_parse_report_accepts_the_example_report(self) -> None:
        report = pack_checker.parse_report(EXAMPLE_REPORT.read_text(encoding="utf-8"))
        self.assertEqual(report["report_version"], "1.0")
        self.assertIsNotNone(pack_checker.find_pack_source(report, "example-both"))
        self.assertIsNone(pack_checker.find_pack_source(report, "no-such-pack"))

    def test_run_content_report_builds_the_contract_command(self) -> None:
        recorded = RecordedRun(stdout=b'{"report_version": "1.0"}')
        runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()
        with unittest.mock.patch.object(pack_checker.subprocess, "run", recorded):
            output = pack_checker.run_content_report(
                runtime_exe, install_dir, write_dir, pack_library
            )

        self.assertEqual(output, '{"report_version": "1.0"}')
        self.assertEqual(len(recorded.calls), 1)
        call = recorded.calls[0]
        self.assertEqual(
            call["command"],
            [
                "mw3",
                "--content-report",
                "--install",
                str(install_dir),
                "--write-dir",
                str(write_dir),
                "--pack-library",
                str(pack_library),
            ],
        )
        keywords = call["kwargs"]
        # The streams are open files, each its own file in the temporary folder
        # that holds write_dir — never pipes — and the runtime is started with no
        # shell, no standard input and the time limit.
        self.assertIs(keywords["stdin"], subprocess.DEVNULL)
        self.assertEqual(keywords["timeout"], pack_checker.RUNTIME_TIMEOUT_SECONDS)
        self.assertFalse(keywords.get("shell", False))
        for key in ("stdout", "stderr"):
            stream = keywords[key]
            self.assertIsInstance(stream, io.IOBase)
            self.assertIsNot(stream, subprocess.PIPE)
            self.assertEqual(Path(stream.name).parent, write_dir.parent)
        self.assertNotEqual(keywords["stdout"].name, keywords["stderr"].name)

    def test_run_content_report_raises_on_a_nonzero_exit(self) -> None:
        runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()
        # The runtime repeats the path it was given and prints an invalid byte; the
        # message must keep the words, replace the byte, and not show the
        # temporary folder's absolute path.
        stderr = b"boom at " + str(write_dir).encode("utf-8") + b" \xff"
        recorded = RecordedRun(returncode=3, stderr=stderr)
        with (
            unittest.mock.patch.object(pack_checker.subprocess, "run", recorded),
            self.assertRaises(pack_checker.RuntimeFailedError) as raised,
        ):
            pack_checker.run_content_report(runtime_exe, install_dir, write_dir, pack_library)
        message = str(raised.exception)
        self.assertIn("code 3", message)
        self.assertIn("boom", message)
        self.assertIn("\ufffd", message)
        self.assertNotIn(str(write_dir.parent), message)
        self.assertIn("<temporary folder>", message)

    def test_the_temporary_folder_path_is_replaced_in_both_slash_spellings_and_any_case(
        self,
    ) -> None:
        # A path comes in both slash spellings and, on Windows, in any letter case
        # (the file system there ignores case), so the replacement covers them all.
        root = Path(r"C:\Users\player\AppData\Local\Temp\mw3pack-check-abc")
        text = (
            r"one C:\Users\player\AppData\Local\Temp\mw3pack-check-abc, "
            "two C:/Users/player/AppData/Local/Temp/mw3pack-check-abc, "
            r"three C:\USERS\PLAYER\APPDATA\LOCAL\TEMP\MW3PACK-CHECK-ABC"
        )
        with unittest.mock.patch.object(os, "name", "nt"):
            replaced = pack_checker._without_temporary_root(text, root)
        self.assertEqual(
            replaced,
            "one <temporary folder>, two <temporary folder>, three <temporary folder>",
        )

    def test_run_content_report_keeps_the_end_of_a_long_standard_error(self) -> None:
        # A runtime that floods standard error leaves its last words at the end;
        # only the tail is kept for the message, so the start is not shown.
        stderr = (
            b"start noise\n" + b"y" * (pack_checker.MAX_RUNTIME_DETAIL_BYTES + 100) + b"final boom"
        )
        recorded = RecordedRun(returncode=1, stderr=stderr)
        runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()
        with (
            unittest.mock.patch.object(pack_checker.subprocess, "run", recorded),
            self.assertRaises(pack_checker.RuntimeFailedError) as raised,
        ):
            pack_checker.run_content_report(runtime_exe, install_dir, write_dir, pack_library)
        message = str(raised.exception)
        self.assertIn("final boom", message)
        self.assertNotIn("start noise", message)

    def test_run_content_report_refuses_output_that_is_not_utf8(self) -> None:
        recorded = RecordedRun(stdout=b'{"report_version": "1.0", "name": "\xff"}')
        runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()
        with (
            unittest.mock.patch.object(pack_checker.subprocess, "run", recorded),
            self.assertRaises(pack_checker.ReportUnreadableError) as raised,
        ):
            pack_checker.run_content_report(runtime_exe, install_dir, write_dir, pack_library)
        self.assertIn("not UTF-8", str(raised.exception))

    def test_run_content_report_accepts_a_leading_byte_order_mark(self) -> None:
        recorded = RecordedRun(stdout=b"\xef\xbb\xbf" + b'{"report_version": "1.0"}')
        runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()
        with unittest.mock.patch.object(pack_checker.subprocess, "run", recorded):
            output = pack_checker.run_content_report(
                runtime_exe, install_dir, write_dir, pack_library
            )
        self.assertEqual(output, '{"report_version": "1.0"}')

    def test_run_content_report_refuses_output_longer_than_the_report_limit(self) -> None:
        # One byte more than the limit proves the runtime printed without end. The
        # limit is enforced by reading at most MAX_REPORT_BYTES + 1 bytes from the
        # one open of the output file; stat is not called first.
        recorded = RecordedRun(stdout=b"x" * (pack_checker.MAX_REPORT_BYTES + 1))
        runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()

        def no_stat(*args, **kwargs):
            raise AssertionError("the report's size must be learned by reading it, not by stat")

        with (
            unittest.mock.patch.object(pack_checker.subprocess, "run", recorded),
            unittest.mock.patch.object(Path, "stat", no_stat),
            self.assertRaises(pack_checker.ReportUnreadableError) as raised,
        ):
            pack_checker.run_content_report(runtime_exe, install_dir, write_dir, pack_library)
        self.assertIn("longer than", str(raised.exception))
        self.assertIn(str(pack_checker.MAX_REPORT_BYTES), str(raised.exception))

    def test_run_content_report_accepts_output_up_to_the_limit(self) -> None:
        text = "x" * pack_checker.MAX_REPORT_BYTES
        recorded = RecordedRun(stdout=text.encode("utf-8"))
        runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()
        with unittest.mock.patch.object(pack_checker.subprocess, "run", recorded):
            output = pack_checker.run_content_report(
                runtime_exe, install_dir, write_dir, pack_library
            )
        self.assertEqual(output, text)

    def test_run_content_report_propagates_a_timeout(self) -> None:
        # subprocess.run has killed the runtime and raised; nothing else waits.
        recorded = RecordedRun(
            raises=subprocess.TimeoutExpired(
                cmd="mw3", timeout=pack_checker.RUNTIME_TIMEOUT_SECONDS
            )
        )
        runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()
        with (
            unittest.mock.patch.object(pack_checker.subprocess, "run", recorded),
            self.assertRaises(subprocess.TimeoutExpired),
        ):
            pack_checker.run_content_report(runtime_exe, install_dir, write_dir, pack_library)

    def test_run_content_report_propagates_a_missing_executable(self) -> None:
        _runtime_exe, install_dir, write_dir, pack_library = self.runtime_call_paths()
        with self.assertRaises(FileNotFoundError):
            pack_checker.run_content_report(
                self.root / "no-such-mw3.exe", install_dir, write_dir, pack_library
            )

    def development_source(self, min_version: str = "0.0.0") -> Path:
        """A build source whose pack.json carries the given min_engine_version."""
        source = self.root / f"dev-src-{min_version}-{len(list(self.root.iterdir()))}"
        (source / "mod").mkdir(parents=True)
        (source / "mod" / "mod.txt").write_text("name=Dev pack\n", encoding="utf-8")
        manifest = {
            "schema_version": 3,
            "game_id": "mw3",
            "id": "dev-pack",
            "name": "Dev pack",
            "version": "0.1.0",
            "gameplay": {"root": "mod"},
            "min_engine_version": min_version,
        }
        (source / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        return source

    def development_pack(self, min_version: str = "0.0.0") -> Path:
        """A checkable pack folder (correct files table) with the given version."""
        source = self.development_source(min_version)
        pack = self.root / f"dev-pack-{min_version}"
        shutil.copytree(source, pack)
        manifest = json.loads((pack / "pack.json").read_text(encoding="utf-8"))
        manifest["files"] = fill_file_table.build_file_table(pack, {})
        (pack / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        return pack

    def test_reserved_development_version_refused_by_default_on_folder_and_archive(self) -> None:
        pack = self.development_pack()
        source = self.development_source()
        archive = pack_builder.build_pack(source, self.root / "out", local_mod_studio=True)
        for argument in (str(pack), str(archive)):
            with self.subTest(argument=argument):
                exit_code, output = self.run_checker([argument])
                self.assertEqual(exit_code, 1)
                self.assertIn("min-engine-version-reserved:", output)
                self.assertIn("the game was not asked", output)
                exit_code, output = self.run_checker([argument, "--local-mod-studio"])
                self.assertEqual(exit_code, 0)
                self.assertIn("the pack passes the contract 1 check", output)
        # check_pack_folder takes the same keyword.
        printed = io.StringIO()
        with redirect_stdout(printed):
            self.assertEqual(pack_checker.check_pack_folder(pack, None, None), 1)
        self.assertIn("min-engine-version-reserved", printed.getvalue())
        printed = io.StringIO()
        with redirect_stdout(printed):
            self.assertEqual(
                pack_checker.check_pack_folder(pack, None, None, local_mod_studio=True), 0
            )

    def test_forged_flag_and_unknown_version_formats_through_the_checker(self) -> None:
        # A payload file claiming local origin does not grant the context.
        source = self.development_source()
        (source / "mod" / "local-development.json").write_text(
            json.dumps({"local_mod_studio": True}), encoding="utf-8"
        )
        pack = self.development_pack()
        shutil.copyfile(source / "mod" / "local-development.json", pack / "mod" / "local-development.json")
        manifest = json.loads((pack / "pack.json").read_text(encoding="utf-8"))
        manifest["files"] = fill_file_table.build_file_table(pack, {})
        (pack / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        exit_code, output = self.run_checker([str(pack)])
        self.assertEqual(exit_code, 1)
        self.assertIn("min-engine-version-reserved:", output)
        # A manifest field cannot carry it either: the closed schema refuses it
        # even with the local switch, which relaxes no other check.
        source = self.development_source()
        manifest = json.loads((source / "pack.json").read_text(encoding="utf-8"))
        manifest["local_mod_studio"] = True
        (source / "pack.json").write_text(json.dumps(manifest), encoding="utf-8")
        pack = self.root / "dev-forged-field"
        shutil.copytree(source, pack)
        manifest = json.loads((pack / "pack.json").read_text(encoding="utf-8"))
        manifest["files"] = fill_file_table.build_file_table(pack, {})
        (pack / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        exit_code, output = self.run_checker([str(pack), "--local-mod-studio"])
        self.assertEqual(exit_code, 1)
        self.assertIn("manifest-unknown-field:", output)
        # Unknown version formats are refused even in the local context.
        for bad in ("1.0", "1.0.0.0", "0.0.0-dev"):
            with self.subTest(version=bad):
                exit_code, output = self.run_checker(
                    [str(self.development_pack(bad)), "--local-mod-studio"]
                )
                self.assertEqual(exit_code, 1)
                self.assertIn("manifest-invalid:", output)


class PrintablePaths(unittest.TestCase):
    """What is printed from a report's problem: machine paths go, pack paths stay."""

    def test_a_pack_relative_path_is_printed_whole(self) -> None:
        # The slash inside these is not the start of an absolute path, whatever
        # character the folder name ends with.
        paths = (
            "my-mod/mod.txt",
            "mod/mod.txt",
            # A folder name may end in "-", "_" or ".", none of which starts a path.
            "skins_/red.bwtex",
            "pack-/mod.txt",
            "v1./mod.txt",
        )
        for path in paths:
            with self.subTest(path=path):
                problem = {"severity": "warning", "code": "pack-invalid",
                           "message": "Missing entry.", "file": path}
                self.assertTrue(pack_checker._problem_line(problem).endswith(f"({path})"))
                message = f"Missing entry in {path}"
                self.assertEqual(pack_checker._printable_message(message), message)

    def test_a_target_is_printed_whole(self) -> None:
        message = "The skin is for mech-model:thor and mission:c1/2"
        self.assertEqual(pack_checker._printable_message(message), message)

    def test_an_absolute_path_is_removed_from_a_message(self) -> None:
        for path in ("C:/Users/someone/pack/mod.txt", "/home/someone/pack/mod.txt"):
            with self.subTest(path=path):
                printed = pack_checker._printable_message(f"Cannot read {path} here")
                self.assertEqual(printed, "Cannot read (a path was removed) here")


class CorruptArchive(unittest.TestCase):
    def test_a_cut_off_compressed_entry_is_refused_not_a_crash(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            archive_path = Path(folder) / "cut.mw3pack"
            with zipfile.ZipFile(archive_path, "w", zipfile.ZIP_DEFLATED) as archive:
                archive.writestr("pack.json", "{}")
                archive.writestr("mod/data.bin", b"abcdefgh" * 4096)
            whole = archive_path.read_bytes()
            # Damage the compressed bytes of the second entry, leaving the table
            # at the end of the file readable.
            start = whole.index(b"mod/data.bin") + len(b"mod/data.bin") + 4
            damaged = whole[:start] + bytes(40) + whole[start + 40 :]
            archive_path.write_bytes(damaged)
            with self.assertRaises(pack_checker.UnsafeArchiveError):
                pack_checker.unpack_archive(archive_path, Path(folder) / "out")


if __name__ == "__main__":
    unittest.main()
