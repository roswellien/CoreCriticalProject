"""Development pack policy: the reserved 0.0.0 min_engine_version and the engine gates.

The reserved development value is schema-valid but never a real release, so every
ordinary entry point refuses it by default and only the explicit local Mod Studio
context (local_mod_studio=True / --local-mod-studio) accepts it. Nothing inside a
pack, project or archive can grant that context, and it relaxes no other check.

Run from the repository root:
    python -B -m unittest discover -s tests -p test_development_pack_policy.py -v
"""

from __future__ import annotations

import io
import json
import subprocess
import sys
import tempfile
import unittest
import zipfile
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
MOD_TOOLS = ROOT / "games/mw3" / "mod-tools"
for _path in (str(MOD_TOOLS), str(ROOT / "tools" / "packs")):
    if _path not in sys.path:
        sys.path.insert(0, _path)

import check_pack
import complete_mech_builder
import donor_engine_gates
import fill_file_table
import json_schema_subset
import pack_builder
import pack_checker
import studio_bridge
import studio_bridge_mech  # noqa: F401  (loads once so the bridge reuses this module)

MANIFEST_SCHEMA = ROOT / "docs" / "packs" / "schemas" / "pack-manifest-v3.schema.json"
RESERVED = check_pack.DEVELOPMENT_ENGINE_VERSION
RESERVED_CODE = "min-engine-version-reserved"


def base_manifest() -> dict:
    return {
        "schema_version": 3,
        "game_id": "mw3",
        "id": "dev-pack",
        "name": "Dev pack",
        "version": "0.1.0",
        "gameplay": {"root": "mod"},
        "files": {},
    }


def write_source(folder: Path, manifest: dict, files: dict[str, str] | None = None) -> Path:
    """A build source: pack.json plus payload text files (the builder fills the table)."""
    folder.mkdir(parents=True)
    (folder / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    for relative, content in (files or {"mod/mod.txt": "name=Dev pack\n"}).items():
        path = folder / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
    return folder


def checked_pack(source: Path, destination: Path) -> Path:
    """Copy a source into a checkable pack folder with a correct files table."""
    destination.mkdir(parents=True)
    for path in sorted(source.rglob("*")):
        if path.is_file() and path.name != "pack.json":
            target = destination / path.relative_to(source)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(path.read_bytes())
    manifest = json.loads((source / "pack.json").read_text(encoding="utf-8"))
    manifest["files"] = fill_file_table.build_file_table(destination, {})
    (destination / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return destination


def unpack(archive: Path, folder: Path) -> Path:
    with zipfile.ZipFile(archive) as stream:
        stream.extractall(folder)
    return folder


class DevelopmentPackPolicyTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def development_source(self, manifest_extra: dict | None = None,
                           files: dict[str, str] | None = None) -> Path:
        manifest = base_manifest()
        manifest.update(manifest_extra or {})
        return write_source(self.root / f"src-{len(list(self.root.iterdir()))}", manifest, files)

    # -- the reserved value and the schema -------------------------------------

    def test_reserved_version_is_schema_valid_and_other_formats_are_not(self) -> None:
        schema = json.loads(MANIFEST_SCHEMA.read_text(encoding="utf-8"))
        manifest = base_manifest()
        manifest["min_engine_version"] = RESERVED
        self.assertEqual(json_schema_subset.find_violations(manifest, schema), [])
        for bad in ("1.0", "1.0.0.0", "0.0.0-dev", "v1.0.0", "", "0.0.0 "):
            with self.subTest(version=bad):
                manifest["min_engine_version"] = bad
                self.assertTrue(json_schema_subset.find_violations(manifest, schema))

    # -- check_pack: directory, archive and bare manifest -----------------------

    def test_check_pack_refuses_by_default_on_directory_and_bare_manifest(self) -> None:
        source = self.development_source({"min_engine_version": RESERVED})
        pack = checked_pack(source, self.root / "pack")
        problems = check_pack.check_pack(pack)
        self.assertEqual([problem.code for problem in problems], [RESERVED_CODE])
        self.assertEqual(check_pack.check_pack(pack, local_mod_studio=True), [])
        # Bare manifest checking refuses it by default too.
        manifest = json.loads((pack / "pack.json").read_text(encoding="utf-8"))
        self.assertEqual(
            [p.code for p in check_pack.check_manifest(manifest)], [RESERVED_CODE]
        )
        self.assertEqual(check_pack.check_manifest(manifest, local_mod_studio=True), [])
        # An unknown version format is refused even in the local context.
        for bad in ("1.0", "1.0.0.0", "0.0.0-dev"):
            with self.subTest(version=bad):
                manifest["min_engine_version"] = bad
                self.assertEqual(
                    [p.code for p in check_pack.check_manifest(manifest, local_mod_studio=True)],
                    ["manifest-invalid"],
                )

    def test_other_spellings_of_zero_are_also_reserved(self) -> None:
        # The manifest schema accepts leading zeros, so a text comparison would let these through.
        for spelling in ("00.0.0", "0.00.0", "0.0.00000"):
            with self.subTest(spelling=spelling):
                manifest = base_manifest() | {"min_engine_version": spelling}
                codes = [problem.code for problem in check_pack.check_manifest(manifest)]
                self.assertEqual(codes, [RESERVED_CODE])
        released = base_manifest() | {"min_engine_version": "0.0.1"}
        self.assertEqual(check_pack.check_manifest(released), [])

    def test_check_pack_cli_switch(self) -> None:
        source = self.development_source({"min_engine_version": RESERVED})
        pack = checked_pack(source, self.root / "pack")
        printed = io.StringIO()
        with redirect_stdout(printed):
            exit_code = check_pack.main([str(pack)])
        self.assertEqual(exit_code, 1)
        self.assertIn(f"{RESERVED_CODE}:", printed.getvalue())
        printed = io.StringIO()
        with redirect_stdout(printed):
            exit_code = check_pack.main([str(pack), "--local-mod-studio"])
        self.assertEqual(exit_code, 0)
        self.assertIn("valid", printed.getvalue())

    # -- the builder and the checker ---------------------------------------------

    def test_builder_refuses_by_default_and_builds_locally(self) -> None:
        source = self.development_source({"min_engine_version": RESERVED})
        with self.assertRaises(pack_builder.PackBuildError) as raised:
            pack_builder.build_pack(source, self.root / "out")
        self.assertEqual([p.code for p in raised.exception.problems], [RESERVED_CODE])
        self.assertEqual(list(self.root.glob("out/*.mw3pack")), [])
        archive = pack_builder.build_pack(source, self.root / "out-local", local_mod_studio=True)
        self.assertTrue(archive.is_file())
        # The archive carries 0.0.0, so ordinary archive checking still refuses it.
        unpacked = unpack(archive, self.root / "unpacked")
        self.assertEqual(
            [p.code for p in check_pack.check_pack(unpacked)], [RESERVED_CODE]
        )
        self.assertEqual(check_pack.check_pack(unpacked, local_mod_studio=True), [])

    def test_checker_refuses_by_default_on_folder_and_archive(self) -> None:
        source = self.development_source({"min_engine_version": RESERVED})
        pack = checked_pack(source, self.root / "pack")
        archive = pack_builder.build_pack(source, self.root / "out", local_mod_studio=True)
        for argument in (str(pack), str(archive)):
            with self.subTest(argument=argument):
                printed = io.StringIO()
                with redirect_stdout(printed):
                    exit_code = pack_checker.main([argument])
                self.assertEqual(exit_code, 1)
                self.assertIn(f"{RESERVED_CODE}:", printed.getvalue())
                printed = io.StringIO()
                with redirect_stdout(printed):
                    exit_code = pack_checker.main([argument, "--local-mod-studio"])
                self.assertEqual(exit_code, 0)
                self.assertIn("the pack passes the contract 1 check", printed.getvalue())
        # check_pack_folder takes the same keyword.
        printed = io.StringIO()
        with redirect_stdout(printed):
            self.assertEqual(pack_checker.check_pack_folder(pack, None, None), 1)
        self.assertIn(RESERVED_CODE, printed.getvalue())
        printed = io.StringIO()
        with redirect_stdout(printed):
            self.assertEqual(
                pack_checker.check_pack_folder(pack, None, None, local_mod_studio=True), 0
            )

    def test_forged_flag_inside_a_pack_never_grants_the_context(self) -> None:
        forged = json.dumps({"local_mod_studio": True, "origin": "local Mod Studio"})
        source = self.development_source(
            {"min_engine_version": RESERVED}, {"mod/local-development.json": forged}
        )
        with self.assertRaises(pack_builder.PackBuildError) as raised:
            pack_builder.build_pack(source, self.root / "out")
        self.assertIn(RESERVED_CODE, {p.code for p in raised.exception.problems})
        # A manifest field cannot carry it either: the schema is closed, and the
        # local flag relaxes no other check.
        source = self.development_source({"min_engine_version": RESERVED, "local_mod_studio": True})
        with self.assertRaises(pack_builder.PackBuildError) as raised:
            pack_builder.build_pack(source, self.root / "out", local_mod_studio=True)
        self.assertEqual(
            [p.code for p in raised.exception.problems], ["manifest-unknown-field"]
        )

    def test_ordinary_packs_are_unchanged_by_the_flag(self) -> None:
        examples = ROOT / "tests" / "fixtures" / "packs" / "valid"
        fixture = sorted(examples.iterdir())[0]
        plain = write_source(
            self.root / "plain",
            json.loads((fixture / "pack.json").read_text(encoding="utf-8")),
            {},
        )
        for path in sorted(fixture.rglob("*")):
            if path.is_file() and path.name != "pack.json":
                target = plain / path.relative_to(fixture)
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(path.read_bytes())
        first = pack_builder.build_pack(plain, self.root / "out-a")
        second = pack_builder.build_pack(plain, self.root / "out-b", local_mod_studio=True)
        self.assertEqual(first.read_bytes(), second.read_bytes())

    # -- complete_mech_builder and the bridge ------------------------------------

    def complete_source(self) -> Path:
        source = self.root / "complete-source"
        payload = source / "payload"
        (payload / "mod").mkdir(parents=True)
        (source / "mech-source.json").write_text(
            json.dumps({"version": 1, "roster": "devmech", "model": "devmech",
                        "stock_services": [], "soils": []}),
            encoding="utf-8",
        )
        manifest = base_manifest()
        manifest["min_engine_version"] = RESERVED
        (payload / "pack.json").write_text(json.dumps(manifest), encoding="utf-8")
        (payload / "mod" / "mod.txt").write_text(
            "name=Dev pack\nmech=devmech tech=clan mass=70 class=heavy model=devmech\n",
            encoding="utf-8",
        )
        return source

    def fake_native_admission(self) -> subprocess.CompletedProcess:
        # The native admission call is the only subprocess the builder starts here.
        return subprocess.CompletedProcess([], 0, stdout="mech-source-v1: valid\n", stderr="")

    def test_complete_mech_builder_refuses_by_default_and_builds_locally(self) -> None:
        source = self.complete_source()
        runtime = self.root / "runtime.exe"
        runtime.write_bytes(b"authored fixture")
        stock = self.root / "stock"
        (stock / "zbd").mkdir(parents=True)
        with patch.object(subprocess, "run", return_value=self.fake_native_admission()):
            with self.assertRaises(pack_builder.PackBuildError) as raised:
                complete_mech_builder.build_complete_mech(
                    source, self.root / "out", native_runtime=runtime, stock_root=stock
                )
            self.assertIn(RESERVED_CODE, str(raised.exception))
            self.assertEqual(list(self.root.glob("out/*.mw3pack")), [])
            archive = complete_mech_builder.build_complete_mech(
                source, self.root / "out-local", native_runtime=runtime, stock_root=stock,
                local_mod_studio=True,
            )
        self.assertTrue(archive.is_file())

    def test_bridge_build_pack_and_check_pack_forward_the_context(self) -> None:
        source = self.complete_source()
        runtime = self.root / "runtime.exe"
        runtime.write_bytes(b"authored fixture")
        install = self.root / "stock"
        (install / "zbd").mkdir(parents=True)
        seen: list[bool] = []

        def fake_build(*_arguments, **keywords):
            seen.append(bool(keywords.get("local_mod_studio", False)))
            return self.root / "candidate.mw3pack"

        def fake_checker(arguments):
            seen.append("--local-mod-studio" in arguments)
            return 0

        for flag in (False, True):
            extra = ["--local-mod-studio"] if flag else []
            with patch.object(complete_mech_builder, "build_complete_mech", fake_build):
                printed = io.StringIO()
                with redirect_stdout(printed):
                    exit_code = studio_bridge.main(
                        ["build-pack", "--source", str(source), "--output", str(self.root / "out"),
                         "--runtime", str(runtime), "--install", str(install), *extra]
                    )
            self.assertEqual(exit_code, 0, printed.getvalue())
            self.assertEqual(json.loads(printed.getvalue())["ok"], True)
            with patch.object(pack_checker, "main", fake_checker):
                printed = io.StringIO()
                with redirect_stdout(printed):
                    exit_code = studio_bridge.main(
                        ["check-pack", "--pack", "a.mw3pack", "--runtime", str(runtime),
                         "--install", str(install), *extra]
                    )
            self.assertEqual(exit_code, 0, printed.getvalue())
            self.assertEqual(seen[-1], flag)
        self.assertEqual(seen, [False, False, True, True])

    def test_bridge_check_pack_end_to_end_on_a_reserved_pack(self) -> None:
        source = self.development_source({"min_engine_version": RESERVED})
        pack = checked_pack(source, self.root / "pack")
        report = {
            "report_version": "1.0",
            "game_id": "mw3",
            "runtime_version": "0.0.0-test",
            "sources": [{
                "id": "dev-pack", "name": "Dev pack", "version": "0.1.0", "origin": "pack",
                "location": "packs/dev-pack", "used": True, "counts_for_multiplayer": True,
                "adds": {}, "ticked_for": ["ia"], "problems": [],
            }],
            "problems": [],
        }
        install = self.root / "install"
        install.mkdir()
        for flag, expected_ok in ((False, False), (True, True)):
            extra = ["--local-mod-studio"] if flag else []
            with patch.object(pack_checker, "run_content_report", return_value=json.dumps(report)):
                printed = io.StringIO()
                with redirect_stdout(printed):
                    exit_code = studio_bridge.main(
                        ["check-pack", "--pack", str(pack), "--runtime", "mw3",
                         "--install", str(install), *extra]
                    )
            payload = json.loads(printed.getvalue())
            self.assertEqual(exit_code, 0 if expected_ok else 1, payload)
            self.assertEqual(payload["ok"], expected_ok)
            if not expected_ok:
                self.assertIn(RESERVED_CODE, payload["context"] + ": " + payload["message"])

    # -- engine gates -------------------------------------------------------------

    def test_engine_gates_release_mode_refused_while_a_gate_is_null(self) -> None:
        gates = donor_engine_gates.load_gates()
        self.assertIsNone(gates["first_release"]["stock_shares_v1"])
        self.assertIsNone(gates["first_release"]["cockpit_visual_v1"])
        for feature in ("stock_shares_v1", "cockpit_visual_v1"):
            with self.subTest(gate=feature), self.assertRaisesRegex(ValueError, "null"):
                donor_engine_gates.release_minimum({feature})
        self.assertEqual(donor_engine_gates.development_minimum(), RESERVED)
        assigned = json.loads(json.dumps(gates))
        assigned["first_release"] = {"stock_shares_v1": "1.2.0", "cockpit_visual_v1": "1.10.0"}
        self.assertEqual(
            donor_engine_gates.release_minimum({"stock_shares_v1", "cockpit_visual_v1"}, assigned),
            "1.10.0",
        )
        self.assertEqual(donor_engine_gates.release_minimum({"stock_shares_v1"}, assigned), "1.2.0")

    def test_engine_gates_reject_zero_as_an_assigned_release(self) -> None:
        gates = donor_engine_gates.load_gates()
        forged = json.loads(json.dumps(gates))
        forged["first_release"]["cockpit_visual_v1"] = RESERVED
        path = self.root / "forged-gates.json"
        path.write_text(json.dumps(forged), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "never an assigned release"):
            donor_engine_gates.load_gates(path)


if __name__ == "__main__":
    unittest.main()
