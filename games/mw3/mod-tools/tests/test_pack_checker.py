"""The pack checker runs the contract 1 check and shows the runtime's content report.

Run from the repository root:
    python -m unittest discover -s games/mw3/mod-tools/tests -p "test_pack_checker.py"
or run this file directly. Standard library only, like tools/packs/test_example_packs.py.
The shared example packs in tests/fixtures/packs are the inputs. No test runs a real
mw3 executable: the one function that starts the runtime, pack_checker.run_content_report,
is replaced in every test that asks for a runtime.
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

    def runtime_arguments(self, pack: Path) -> list[str]:
        return [str(pack), "--runtime", "mw3", "--install", str(self.install)]

    def test_the_contract_check_is_imported_not_copied(self) -> None:
        self.assertIs(pack_checker.check_pack, check_pack)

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

    def test_a_timeout_exits_2(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(
            error=subprocess.TimeoutExpired(cmd="mw3", timeout=pack_checker.RUNTIME_TIMEOUT_SECONDS)
        )

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("did not answer", output)

    def test_a_missing_runtime_exits_2(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(error=FileNotFoundError("mw3"))

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("no runtime found", output)

    def test_a_nonzero_runtime_exit_exits_2(self) -> None:
        pack = copy_pack(EXAMPLES / "valid" / "gameplay-only", self.root / "gameplay-only")
        runtime = FakeRuntime(
            error=pack_checker.RuntimeFailedError("the runtime exited with code 3: boom")
        )

        exit_code, output = self.run_checker(self.runtime_arguments(pack), runtime)

        self.assertEqual(exit_code, 2)
        self.assertIn("exited with code 3", output)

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
        completed = subprocess.CompletedProcess(
            args=[], returncode=0, stdout='{"report_version": "1.0"}', stderr=""
        )
        with unittest.mock.patch.object(
            pack_checker.subprocess, "run", return_value=completed
        ) as run:
            output = pack_checker.run_content_report(
                Path("mw3"), Path("game"), Path("write"), Path("lib")
            )

        self.assertEqual(output, '{"report_version": "1.0"}')
        command = run.call_args.args[0]
        self.assertEqual(
            command,
            [
                "mw3",
                "--content-report",
                "--install",
                str(Path("game")),
                "--write-dir",
                str(Path("write")),
                "--pack-library",
                str(Path("lib")),
            ],
        )
        keywords = run.call_args.kwargs
        self.assertEqual(keywords["timeout"], pack_checker.RUNTIME_TIMEOUT_SECONDS)
        self.assertEqual(keywords["check"], False)
        self.assertTrue(keywords["capture_output"])

    def test_run_content_report_raises_on_a_nonzero_exit(self) -> None:
        failed = subprocess.CompletedProcess(args=[], returncode=3, stdout="", stderr="boom")
        with (
            unittest.mock.patch.object(pack_checker.subprocess, "run", return_value=failed),
            self.assertRaises(pack_checker.RuntimeFailedError) as raised,
        ):
            pack_checker.run_content_report(Path("mw3"), Path("game"), Path("write"), Path("lib"))
        message = str(raised.exception)
        self.assertIn("code 3", message)
        self.assertIn("boom", message)


if __name__ == "__main__":
    unittest.main()
