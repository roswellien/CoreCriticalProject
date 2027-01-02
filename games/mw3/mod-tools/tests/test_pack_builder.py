"""The pack builder turns a source folder into a valid schema 3 `.mw3pack` archive.

Run from the repository root:
    python -m unittest discover -s games/mw3/mod-tools/tests -p "test_pack_builder.py"
or run this file directly. Standard library only, like tools/packs/test_example_packs.py.
The shared example packs in tests/fixtures/packs are the inputs.
"""

from __future__ import annotations

import hashlib
import io
import json
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
import unittest.mock
import zipfile
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
sys.path.insert(0, str(MOD_TOOLS_DIR))
sys.path.insert(0, str(REPO_ROOT / "tools" / "packs"))

import check_pack
import pack_builder

EXAMPLES = REPO_ROOT / "tests" / "fixtures" / "packs"

# Broken example packs whose fault survives the builder rewriting the file table.
# The table faults (file-*, path-unsafe) are what the builder fixes, and
# visual-target-unknown is the runtime's to find, so those are not sources that
# must fail here.
BROKEN_SOURCES = [
    "gameplay-root-invalid",
    "manifest-invalid",
    "manifest-unknown-field",
    "payload-executable",
    "visual-file-undeclared",
    "visual-needs-gameplay",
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


def copy_source(fixture: Path, parent: Path, strip_written_fields: bool) -> Path:
    """Copy an example pack into a source folder, optionally as an author writes it.

    An author's source pack.json can omit generated sizes, hashes and `provides`,
    but must retain any per-file format declarations.
    """
    source = parent / fixture.name
    shutil.copytree(fixture, source)
    if strip_written_fields:
        manifest_path = source / "pack.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        formats = {
            path: {"format": entry["format"]}
            for path, entry in manifest.pop("files", {}).items()
            if "format" in entry
        }
        if formats:
            manifest["files"] = formats
        manifest.pop("provides", None)
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return source


def write_source(folder: Path, manifest: dict, files: dict[str, str]) -> Path:
    """Create a source folder with its pack.json and text payload files."""
    folder.mkdir(parents=True)
    (folder / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    for relative, content in files.items():
        path = folder / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
    return folder


def unpack(archive_path: Path, folder: Path) -> Path:
    with zipfile.ZipFile(archive_path) as archive:
        archive.extractall(folder)
    return folder


def written_archives(folder: Path) -> list[Path]:
    return list(folder.rglob("*.mw3pack")) if folder.is_dir() else []


class PackBuilderTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.output = self.root / "out"


    def named_source(self, name: str) -> Path:
        registry = {"version": 1, "sounds": [{"name": f"mech_{name}", "set": "mech",
                    "file": "audio/voice.wav", "voice": True}], "images": [
                    {"name": f"icon_{name}_{color}", "file": "icons/own.zimg"}
                    for color in ("red", "green", "yellow", "grey")]}
        source = write_source(self.root / name, {
            "schema_version": 3, "game_id": "mw3", "id": name, "name": name,
            "version": "0.1.0", "gameplay": {"root": "mod"}}, {
            "mod/mod.txt": f"name={name}\n",
            "mod/zbd/named-overlays.json": json.dumps(registry)})
        wave = struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 38, b"WAVE", b"fmt ", 16,
                           1, 1, 8000, 8000, 1, 8, b"data", 2) + bytes([31, 31])
        image = struct.pack("<IHHIHHBBH", 9, 1, 1, 0, 1, 0, 0, 255, 0xf800)
        for relative, data in {"audio/voice.wav": wave, "icons/own.zimg": image}.items():
            file = source / "mod" / relative
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(data)
        return source

    def test_named_overlay_packs_build_independently_and_check_clean(self) -> None:
        for name in ("alpha", "beta"):
            source = self.named_source(name)
            before = tree_digest(source)
            archive = pack_builder.build_pack(source, self.output)
            extracted = unpack(archive, self.root / f"unpacked-{name}")
            self.assertEqual(check_pack.check_pack(extracted), [])
            registry = json.loads((extracted / "mod/zbd/named-overlays.json").read_text(encoding="utf-8"))
            self.assertEqual([row["name"] for row in registry["sounds"]], [f"mech_{name}"])
            self.assertEqual(len(registry["images"]), 4)
            self.assertEqual(tree_digest(source), before)

    def test_named_overlay_invalid_sources_produce_no_archive(self) -> None:
        source = self.named_source("alpha")
        registry_file = source / "mod/zbd/named-overlays.json"
        good = registry_file.read_text(encoding="utf-8")
        invalid = ["{", " " * 1_048_577,
                   good.replace('"version": 1', '"version": 2'),
                   good.replace('"version": 1', '"version": true'),
                   good.replace('"version": 1', '"version": 1, "version": 1'),
                   good.replace("icon_alpha_red", "icon_alpha_green"),
                   good.replace('"voice": true', '"voice": 1'),
                   good.replace("mech_alpha", "MECH_ALPHA")]
        for file in ("../out.wav", "/out.wav", "C:/out.wav", "audio//voice.wav", "audio/con.wav",
                     "audio/./voice.wav", "audio/voice..wav/", "audio/missing.wav"):
            invalid.append(good.replace("audio/voice.wav", file))
        many = json.loads(good)
        many["sounds"] *= 257
        invalid.append(json.dumps(many))
        for index, raw in enumerate(invalid):
            with self.subTest(case=index):
                registry_file.write_text(raw, encoding="utf-8")
                with self.assertRaises(pack_builder.PackBuildError) as raised:
                    pack_builder.build_pack(source, self.output)
                self.assertIn("named-overlay-invalid", {p.code for p in raised.exception.problems})
                self.assertEqual(written_archives(self.output), [])
        registry_file.write_text(good, encoding="utf-8")
        image = source / "mod/icons/own.zimg"
        wave = source / "mod/audio/voice.wav"
        for file in (image, wave):
            original = file.read_bytes()
            bad = [b"bad", original + b"extra"]
            if file == image:
                # Matching-length bad index and a forbidden global palette.
                bad.extend([original[:16] + b"\x01" + original[17:], b"\x19" + original[1:]])
            bad.append(bytes(8 * 1024 * 1024 + 1))
            for raw in bad:
                with self.subTest(file=file.name, size=len(raw)):
                    file.write_bytes(raw)
                    with self.assertRaises(pack_builder.PackBuildError):
                        pack_builder.build_pack(source, self.output)
                    self.assertEqual(written_archives(self.output), [])
            file.write_bytes(original)

    def test_named_overlay_identifiers_refuse_trailing_newlines(self) -> None:
        source = self.named_source("alpha")
        registry_file = source / "mod/zbd/named-overlays.json"
        good = json.loads(registry_file.read_text(encoding="utf-8"))
        schema = json.loads((REPO_ROOT / "docs/packs/schemas/named-overlays-v1.schema.json").read_text(encoding="utf-8"))
        for kind, field in (("sounds", "name"), ("sounds", "set"), ("images", "name")):
            with self.subTest(kind=kind, field=field):
                registry = json.loads(json.dumps(good))
                registry[kind][0][field] += "\n"
                self.assertTrue(check_pack.json_schema_subset.find_violations(registry, schema))
                registry_file.write_text(json.dumps(registry), encoding="utf-8")
                with self.assertRaises(pack_builder.PackBuildError):
                    pack_builder.build_pack(source, self.output / kind / field)
                self.assertEqual(written_archives(self.output / kind / field), [])

    def test_named_overlay_dot_only_extensions_are_refused(self) -> None:
        source = self.named_source("alpha")
        registry_file = source / "mod/zbd/named-overlays.json"
        good = json.loads(registry_file.read_text(encoding="utf-8"))
        for kind, relative, original in (("sounds", "audio/.wav", "audio/voice.wav"),
                                         ("images", "icons/.zimg", "icons/own.zimg")):
            with self.subTest(kind=kind):
                registry = json.loads(json.dumps(good))
                registry[kind][0]["file"] = relative
                (source / "mod" / relative).write_bytes((source / "mod" / original).read_bytes())
                registry_file.write_text(json.dumps(registry), encoding="utf-8")
                with self.assertRaises(pack_builder.PackBuildError):
                    pack_builder.build_pack(source, self.output / kind)
                self.assertEqual(written_archives(self.output / kind), [])

    def test_named_overlay_checker_refuses_internal_and_broken_directory_links(self) -> None:
        source = self.named_source("alpha")
        target = source / "mod/linked-target"
        target.mkdir()
        link = source / "mod/linked"
        try:
            os.symlink(target, link, target_is_directory=True)
        except OSError as error:
            if os.name != "nt":
                self.skipTest(f"cannot create a directory link: {error}")
            result = subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(target)],
                                    capture_output=True, text=True)
            if result.returncode:
                self.skipTest(f"cannot create a junction: {result.stderr}")
        # Explicit removal avoids following junction targets during fixture cleanup.
        self.addCleanup(lambda: os.rmdir(link) if os.name == "nt" else link.unlink())
        # Simulate Python 3.11, where Path.is_junction is unavailable.
        with unittest.mock.patch.object(Path, "is_junction", return_value=False, create=True), self.assertRaises(ValueError):
            check_pack._refuse_links(source, "mod/linked/voice.wav", "named media")
        # A broken parent junction must not make a registry look simply absent.
        target.rmdir()
        manifest = {"gameplay": {"root": "mod/linked"}}
        problems = check_pack._named_overlay_problems(source, manifest, {})
        self.assertEqual([problem.code for problem in problems], ["named-overlay-invalid"])

    def test_valid_example_packs_build_unpack_and_check_clean(self) -> None:
        for fixture in sorted((EXAMPLES / "valid").iterdir()):
            with self.subTest(pack=fixture.name):
                manifest = json.loads((fixture / "pack.json").read_text(encoding="utf-8"))
                source = copy_source(fixture, self.root, strip_written_fields=False)
                source_digest = tree_digest(source)
                output = self.root / f"out-{fixture.name}"

                archive_path = pack_builder.build_pack(source, output)

                # The archive is <id>-<version>.mw3pack, a ZIP with pack.json at its
                # root, entries in a fixed order with a fixed timestamp.
                self.assertEqual(
                    archive_path, output / f"{manifest['id']}-{manifest['version']}.mw3pack"
                )
                with zipfile.ZipFile(archive_path) as archive:
                    names = archive.namelist()
                    self.assertIn("pack.json", names)
                    self.assertEqual(names, sorted(names))
                    self.assertFalse(any(name.endswith("/") for name in names))
                    for info in archive.infolist():
                        self.assertEqual(info.date_time, pack_builder.FIXED_ARCHIVE_DATE_TIME)

                # Unpacked, the archive is a pack the contract 1 check accepts, with
                # the same manifest the example pack's expected result has.
                unpacked = unpack(archive_path, self.root / f"unpacked-{fixture.name}")
                self.assertEqual(check_pack.check_pack(unpacked), [])
                built_manifest = json.loads((unpacked / "pack.json").read_text(encoding="utf-8"))
                self.assertEqual(built_manifest, manifest)

                # The source folder was never modified.
                self.assertEqual(tree_digest(source), source_digest)

    def test_author_source_without_generated_fields_builds_the_same_archive(self) -> None:
        for fixture in sorted((EXAMPLES / "valid").iterdir()):
            with self.subTest(pack=fixture.name):
                plain = copy_source(fixture, self.root / "plain", strip_written_fields=False)
                stripped = copy_source(fixture, self.root / "stripped", strip_written_fields=True)
                authored = json.loads((stripped / "pack.json").read_text(encoding="utf-8"))
                self.assertNotIn("provides", authored)
                for entry in authored.get("files", {}).values():
                    self.assertEqual(set(entry), {"format"})
                first = pack_builder.build_pack(plain, self.root / "out-plain")
                second = pack_builder.build_pack(stripped, self.root / "out-stripped")
                self.assertEqual(first.read_bytes(), second.read_bytes())
                extracted = unpack(second, self.root / f"unpacked-{fixture.name}")
                self.assertEqual(check_pack.check_pack(extracted), [])

    def test_declared_hud_formats_survive_rebuilt_hashes_and_sizes(self) -> None:
        for name in ("hud-legacy", "hud-named-artwork"):
            with self.subTest(pack=name):
                source = copy_source(EXAMPLES / "valid" / name, self.root,
                                     strip_written_fields=False)
                manifest_path = source / "pack.json"
                expected = json.loads(manifest_path.read_text(encoding="utf-8"))
                stale = json.loads(json.dumps(expected))
                for entry in stale["files"].values():
                    entry["sha256"] = "0" * 64
                    entry["bytes"] = 0
                manifest_path.write_text(json.dumps(stale), encoding="utf-8")
                before = tree_digest(source)

                archive = pack_builder.build_pack(source, self.output / name)

                extracted = unpack(archive, self.root / f"unpacked-{name}")
                actual = json.loads((extracted / "pack.json").read_text(encoding="utf-8"))
                self.assertEqual(actual["files"], expected["files"])
                self.assertEqual(check_pack.check_pack(extracted), [])
                self.assertEqual(tree_digest(source), before)

    def test_named_hud_images_require_explicit_format_declarations(self) -> None:
        source = copy_source(EXAMPLES / "valid" / "hud-named-artwork", self.root,
                             strip_written_fields=True)
        manifest_path = source / "pack.json"
        declared = json.loads(manifest_path.read_text(encoding="utf-8"))
        for format_value in (None, "MW3H-v2"):
            with self.subTest(format=format_value):
                manifest = json.loads(json.dumps(declared))
                if format_value is None:
                    manifest.pop("files")
                else:
                    manifest["files"]["ui/compass-frame.rgba"]["format"] = format_value
                manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
                before = tree_digest(source)

                with self.assertRaises(pack_builder.PackBuildError) as raised:
                    pack_builder.build_pack(source, self.output)

                self.assertEqual({p.code for p in raised.exception.problems},
                                 {"hud-resource-invalid"})
                self.assertIn("declare format MW3H-v1", str(raised.exception))
                self.assertEqual(written_archives(self.output), [])
                self.assertEqual(tree_digest(source), before)

    def test_building_the_same_source_twice_gives_byte_identical_archives(self) -> None:
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        first = pack_builder.build_pack(source, self.root / "out-first")
        second = pack_builder.build_pack(source, self.root / "out-second")
        self.assertEqual(first.read_bytes(), second.read_bytes())

    def test_broken_packs_produce_no_archive(self) -> None:
        # The issue asks for at least three; every broken pack whose fault is not a
        # wrong file table is tried.
        self.assertGreaterEqual(len(BROKEN_SOURCES), 3)
        for name in BROKEN_SOURCES:
            with self.subTest(pack=name):
                source = copy_source(
                    EXAMPLES / "broken" / name, self.root, strip_written_fields=True
                )
                output = self.root / f"out-{name}"
                with self.assertRaises(pack_builder.PackBuildError) as raised:
                    pack_builder.build_pack(source, output)
                codes = [problem.code for problem in raised.exception.problems]
                self.assertEqual(codes, [name])
                self.assertEqual(written_archives(output), [])

    def test_main_prints_each_problem_with_its_code(self) -> None:
        source = copy_source(
            EXAMPLES / "broken" / "payload-executable", self.root, strip_written_fields=True
        )
        printed = io.StringIO()
        with redirect_stdout(printed):
            exit_code = pack_builder.main([str(source), str(self.output)])
        self.assertEqual(exit_code, 1)
        self.assertIn("payload-executable:", printed.getvalue())
        self.assertEqual(written_archives(self.output), [])

    def test_output_path_must_not_already_exist(self) -> None:
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        first = pack_builder.build_pack(source, self.output)
        original_bytes = first.read_bytes()
        with self.assertRaises(pack_builder.OutputExistsError):
            pack_builder.build_pack(source, self.output)
        self.assertEqual(first.read_bytes(), original_bytes)

    def test_a_failed_write_leaves_no_partial_archive(self) -> None:
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        # The archive file is created, then the write fails partway through the ZIP.
        with (
            unittest.mock.patch.object(
                zipfile.ZipFile, "writestr", side_effect=OSError("simulated write failure")
            ),
            self.assertRaises(OSError),
        ):
            pack_builder.build_pack(source, self.output)
        # Neither the archive nor the temporary .partial file is left behind.
        self.assertEqual(written_archives(self.output), [])
        self.assertEqual(list(self.output.rglob(f"*{pack_builder.PARTIAL_SUFFIX}")), [])

        # main reports the failure with exit code 1 and still writes nothing.
        printed = io.StringIO()
        with (
            unittest.mock.patch.object(
                zipfile.ZipFile, "writestr", side_effect=OSError("simulated write failure")
            ),
            redirect_stdout(printed),
        ):
            exit_code = pack_builder.main([str(source), str(self.output)])
        self.assertEqual(exit_code, 1)
        self.assertIn("build failed", printed.getvalue())
        self.assertEqual(written_archives(self.output), [])
        self.assertEqual(list(self.output.rglob(f"*{pack_builder.PARTIAL_SUFFIX}")), [])

    def test_a_preexisting_temporary_file_fails_the_build_and_is_never_removed(self) -> None:
        # A .partial file that existed before the build — another build running,
        # or an earlier build interrupted — is not this build's to remove or
        # overwrite: the build fails with a message that names the file and says
        # it can be deleted by hand, the file keeps its original bytes, and no
        # archive is written.
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        self.output.mkdir(parents=True)
        manifest = json.loads((source / "pack.json").read_text(encoding="utf-8"))
        name = f"{manifest['id']}-{manifest['version']}.mw3pack"
        partial = self.output / f"{name}{pack_builder.PARTIAL_SUFFIX}"
        original_bytes = b"left by an interrupted run\n"
        partial.write_bytes(original_bytes)

        with self.assertRaises(pack_builder.OutputExistsError) as raised:
            pack_builder.build_pack(source, self.output)

        message = str(raised.exception)
        self.assertIn(str(partial), message)
        self.assertIn("another build may be running", message)
        self.assertIn("earlier build was interrupted", message)
        self.assertIn("deleted by hand", message)
        self.assertEqual(partial.read_bytes(), original_bytes)
        self.assertEqual(written_archives(self.output), [])

    def test_provides_come_from_the_pack_content(self) -> None:
        source = self.root / "src"
        (source / "mod" / "campaigns").mkdir(parents=True)
        (source / "visuals").mkdir(parents=True)
        manifest = {
            "schema_version": 3,
            "game_id": "mw3",
            "id": "test-provides",
            "name": "Provides test",
            "version": "1.0.0",
            "gameplay": {"root": "mod"},
            "visuals": [
                {
                    "target": "mech-model:thor",
                    "kind": "skin",
                    "name": "Test Skin",
                    "files": {"textures": "visuals/skin.bwtex"},
                }
            ],
        }
        (source / "pack.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        (source / "mod" / "mod.txt").write_text(
            "name=Provides test\n"
            "mech=test_mech tech=clan mass=70 class=heavy model=thor title=Test Mech\n"
            "weapon=test_gun ammo=yes tech=clan title=Test Gun\n"
            "ia_world=testworld Test World\n"
            "campaign=campaigns/test.camp\n",
            encoding="utf-8",
        )
        (source / "mod" / "campaigns" / "test.camp").write_text(
            "name=Test Campaign\nmission=testworld 1\nmission=testworld 2\n",
            encoding="utf-8",
        )
        (source / "visuals" / "skin.bwtex").write_text("placeholder texture\n", encoding="utf-8")

        archive_path = pack_builder.build_pack(source, self.output)

        self.assertEqual(archive_path.name, "test-provides-1.0.0.mw3pack")
        unpacked = unpack(archive_path, self.root / "unpacked")
        self.assertEqual(check_pack.check_pack(unpacked), [])
        built_manifest = json.loads((unpacked / "pack.json").read_text(encoding="utf-8"))
        self.assertEqual(
            built_manifest["provides"],
            {
                "mechs": ["test_mech"],
                "weapons": ["test_gun"],
                "skins": ["Test Skin"],
                "maps": ["Test World"],
                "missions": ["testworld/1", "testworld/2"],
                "campaigns": ["Test Campaign"],
            },
        )

    def test_source_containing_a_symbolic_link_is_refused(self) -> None:
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        # A link to a file outside the source: copytree would follow it and package
        # that outside file.
        outside = self.root / "outside.txt"
        outside.write_text("content from outside the source\n", encoding="utf-8")
        link = source / "mod" / "linked.txt"
        try:
            os.symlink(outside, link)
        except (OSError, NotImplementedError) as error:
            # Windows refuses to create symlinks without the privilege; then there
            # is no link to test with here.
            self.skipTest(f"cannot create a symbolic link: {error}")

        with self.assertRaises(pack_builder.UnsafeSourceError) as raised:
            pack_builder.build_pack(source, self.output)
        # The error names the offending entry, and no archive was written.
        self.assertIn("linked.txt", str(raised.exception))
        self.assertEqual(written_archives(self.output), [])

        # main reports it too, with exit code 1 and still no archive.
        printed = io.StringIO()
        with redirect_stdout(printed):
            exit_code = pack_builder.main([str(source), str(self.output)])
        self.assertEqual(exit_code, 1)
        self.assertIn("linked.txt", printed.getvalue())
        self.assertEqual(written_archives(self.output), [])

    def test_is_link_reads_the_reparse_point_attribute_on_windows(self) -> None:
        # Path.is_junction exists only from Python 3.12 — on 3.11 it silently reports
        # "not a junction" — so on Windows every supported Python must detect a
        # junction or symbolic link through FILE_ATTRIBUTE_REPARSE_POINT in lstat.
        reparse_point = unittest.mock.Mock(st_file_attributes=stat.FILE_ATTRIBUTE_REPARSE_POINT)
        plain_file = unittest.mock.Mock(st_file_attributes=stat.FILE_ATTRIBUTE_ARCHIVE)
        # Made before os.name is patched: older Pythons pick the Path class from it, and
        # refuse to make the other platform's.
        path = Path("some/entry")
        with unittest.mock.patch("os.name", "nt"):
            with unittest.mock.patch("os.lstat", return_value=reparse_point):
                self.assertTrue(pack_builder._is_link(path))
            with unittest.mock.patch("os.lstat", return_value=plain_file):
                self.assertFalse(pack_builder._is_link(path))
        # Other platforms keep using os.path.islink.
        with (
            unittest.mock.patch("os.name", "posix"),
            unittest.mock.patch("os.path.islink", return_value=True),
        ):
            self.assertTrue(pack_builder._is_link(path))

    def test_case_clash_helper_names_both_paths(self) -> None:
        # The launcher's installer compares entry names without regard to case, so a
        # source holding both of these must be refused before building. The helper
        # is tested directly, because a case-sensitive disk is not always at hand.
        clash = pack_builder.find_case_clash(["a/skin.bwtex", "a/Skin.bwtex"])
        self.assertEqual(clash, ("a/skin.bwtex", "a/Skin.bwtex"))
        # The clash is found wherever in the list the pair sits.
        clash = pack_builder.find_case_clash(["mod/mod.txt", "a/skin.bwtex", "a/SKIN.BWTEX"])
        self.assertEqual(clash, ("a/skin.bwtex", "a/SKIN.BWTEX"))

    def test_case_clash_helper_finds_no_clash_in_an_ordinary_list(self) -> None:
        paths = ["pack.json", "mod/mod.txt", "textures/skin.bwtex", "textures/gun.bwtex"]
        self.assertIsNone(pack_builder.find_case_clash(paths))

    def test_case_clash_helper_catches_a_file_beside_a_clashing_folder(self) -> None:
        # A file `data` beside `DATA/item.txt` cannot be extracted on Windows, so it
        # clashes even though no two whole paths are equal when case is ignored.
        clash = pack_builder.find_case_clash(["data", "DATA/item.txt"])
        self.assertEqual(clash, ("data", "DATA/item.txt"))

    def test_case_clash_helper_catches_two_spellings_of_a_shared_folder(self) -> None:
        clash = pack_builder.find_case_clash(["Mod/a.txt", "mod/b.txt"])
        self.assertEqual(clash, ("Mod/a.txt", "mod/b.txt"))

    def test_case_clash_helper_accepts_a_folder_spelled_the_same_way(self) -> None:
        # Sharing a folder is fine as long as every path spells it the same.
        paths = ["pack.json", "Mod/a.txt", "Mod/b.txt", "Mod/deep/c.txt"]
        self.assertIsNone(pack_builder.find_case_clash(paths))

    def test_build_pack_refuses_a_case_clash_in_the_source_listing(self) -> None:
        # This goes through build_pack itself, so the clash check cannot be dropped
        # from the build unnoticed: the source listing is patched to hold two
        # pack-relative paths that differ only in letter case.
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        clashing = ["mod/mod.txt", "mod/MOD.TXT"]
        with (
            unittest.mock.patch.object(pack_builder, "_pack_files", return_value=clashing),
            self.assertRaises(pack_builder.UnsafeSourceError) as raised,
        ):
            pack_builder.build_pack(source, self.output)
        self.assertIn("mod/MOD.TXT", str(raised.exception))
        self.assertEqual(written_archives(self.output), [])

    def test_files_table_is_ordered_by_sorted_path_strings(self) -> None:
        # fill_file_table sorts Path objects, whose order differs by platform
        # (Windows compares names case-insensitively), so the written manifest must
        # use plain sorted() on the path strings: "B.txt" (code point 66) comes
        # before "a.txt" (97) on every platform.
        source = write_source(
            self.root / "src",
            {
                "schema_version": 3,
                "game_id": "mw3",
                "id": "test-order",
                "name": "Order test",
                "version": "1.0.0",
            },
            {"a.txt": "lowercase a\n", "B.txt": "uppercase B\n"},
        )

        archive_path = pack_builder.build_pack(source, self.output)

        unpacked = unpack(archive_path, self.root / "unpacked")
        self.assertEqual(check_pack.check_pack(unpacked), [])
        built_manifest = json.loads((unpacked / "pack.json").read_text(encoding="utf-8"))
        file_keys = list(built_manifest["files"])
        self.assertEqual(file_keys, sorted(file_keys))
        self.assertEqual(file_keys, ["B.txt", "a.txt"])

    def test_output_folder_equal_to_the_source_is_refused(self) -> None:
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        digest = tree_digest(source)

        with self.assertRaises(pack_builder.OutputExistsError):
            pack_builder.build_pack(source, source)
        # Nothing was written: no archive exists and the source is untouched.
        self.assertEqual(written_archives(source), [])
        self.assertEqual(tree_digest(source), digest)

        # main reports it through the output error path, with exit code 1.
        printed = io.StringIO()
        with redirect_stdout(printed):
            exit_code = pack_builder.main([str(source), str(source)])
        self.assertEqual(exit_code, 1)
        self.assertEqual(written_archives(source), [])
        self.assertEqual(tree_digest(source), digest)

    def test_output_folder_inside_the_source_is_refused(self) -> None:
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        digest = tree_digest(source)
        output = source / "out"

        with self.assertRaises(pack_builder.OutputExistsError):
            pack_builder.build_pack(source, output)
        self.assertEqual(written_archives(source), [])
        self.assertEqual(tree_digest(source), digest)

    def test_main_refuses_when_the_default_output_is_the_source_folder(self) -> None:
        # Running the command from the source folder with no output argument used
        # to write the archive into the source.
        source = copy_source(
            EXAMPLES / "valid" / "gameplay-only", self.root, strip_written_fields=True
        )
        digest = tree_digest(source)
        previous_directory = os.getcwd()
        os.chdir(source)
        self.addCleanup(os.chdir, previous_directory)

        printed = io.StringIO()
        with redirect_stdout(printed):
            exit_code = pack_builder.main([str(source)])

        self.assertEqual(exit_code, 1)
        self.assertEqual(written_archives(source), [])
        self.assertEqual(tree_digest(source), digest)

    def test_campaign_row_with_backslash_separators_is_in_provides(self) -> None:
        # The runtime loads `campaign=campaigns\test.camp` on Windows; the builder
        # must read the same campaign file, not drop it from provides.
        source = write_source(
            self.root / "src",
            {
                "schema_version": 3,
                "game_id": "mw3",
                "id": "test-backslash-campaign",
                "name": "Backslash campaign test",
                "version": "1.0.0",
                "gameplay": {"root": "mod"},
            },
            {
                "mod/mod.txt": "name=Backslash campaign test\ncampaign=campaigns\\test.camp\n",
                "mod/campaigns/test.camp": (
                    "name=Backslash Campaign\nmission=testworld 1\nmission=testworld 2\n"
                ),
            },
        )

        archive_path = pack_builder.build_pack(source, self.output)

        unpacked = unpack(archive_path, self.root / "unpacked")
        self.assertEqual(check_pack.check_pack(unpacked), [])
        built_manifest = json.loads((unpacked / "pack.json").read_text(encoding="utf-8"))
        self.assertEqual(
            built_manifest["provides"],
            {
                "missions": ["testworld/1", "testworld/2"],
                "campaigns": ["Backslash Campaign"],
            },
        )

    def stock_share_source(self) -> tuple[Path, Path]:
        source = write_source(self.root / "shares", {
            "schema_version": 3, "game_id": "mw3", "id": "shares", "name": "Shares",
            "version": "0.1.0", "gameplay": {"root": "mod"}}, {
            "mod/mod.txt": "name=Shares\nmech=alpha tech=clan mass=70 class=heavy model=alpha\n",
            "mod/zbd/mech-stock-shares.json": json.dumps({"version": 1, "shares": [
                {"mech": "alpha", "kind": "voice", "slot": "model", "stock": "mech_thor"}]})})
        stock = self.root / "stock"
        (stock / "zbd").mkdir(parents=True)
        (stock / "zbd/sounds.zrd").write_text(
            '\"SYNTAX\" (2) \"SETS\" (\"mech\" ((\"mech_thor\" \"voice.wav\")))', encoding="utf-8")
        wave = struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 38, b"WAVE", b"fmt ", 16,
                           1, 1, 8000, 8000, 1, 8, b"data", 2) + bytes([31, 31])
        (stock / "zbd/voice.wav").write_bytes(wave)
        return source, stock

    def test_stock_shares_cannot_package_without_native_resolution(self) -> None:
        source, _ = self.stock_share_source()
        with self.assertRaises(pack_builder.PackBuildError) as refused:
            pack_builder.build_pack(source, self.output)
        self.assertEqual([p.code for p in refused.exception.problems], ["stock-share-invalid"])
        self.assertIn("resolution not verified", str(refused.exception))
        self.assertEqual(list(self.output.glob("*.mw3pack")), [])

    @unittest.skipUnless(os.environ.get("MW3_STOCK_SHARE_RUNTIME"), "requires built native runtime")
    def test_stock_shares_refuse_missing_or_invalid_native_inputs(self) -> None:
        source, stock = self.stock_share_source()
        runtime = Path(os.environ["MW3_STOCK_SHARE_RUNTIME"])
        invalid_runtime = self.root / "invalid-runtime.exe"
        invalid_runtime.write_bytes(b"not an executable")
        cases = [
            (None, stock),
            (self.root / "missing-runtime.exe", stock),
            (invalid_runtime, stock),
            (runtime, None),
            (runtime, self.root / "missing-stock"),
        ]
        for index, (native_runtime, stock_root) in enumerate(cases):
            with self.subTest(native_runtime=native_runtime, stock_root=stock_root):
                destination = self.root / f"invalid-input-{index}"
                with self.assertRaises(pack_builder.PackBuildError) as refused:
                    pack_builder.build_pack(source, destination,
                                            native_runtime=native_runtime, stock_root=stock_root)
                self.assertEqual([p.code for p in refused.exception.problems], ["stock-share-invalid"])
                self.assertEqual(list(destination.glob("*.mw3pack")), [])

    @unittest.skipUnless(os.environ.get("MW3_STOCK_SHARE_RUNTIME"), "requires built native runtime")
    def test_stock_shares_build_and_refuse_with_real_native_readers(self) -> None:
        source, stock = self.stock_share_source()
        runtime = Path(os.environ["MW3_STOCK_SHARE_RUNTIME"])
        before, stock_before = tree_digest(source), tree_digest(stock)
        archive = pack_builder.build_pack(source, self.output, native_runtime=runtime, stock_root=stock)
        extracted = unpack(archive, self.root / "unpacked")
        self.assertEqual(check_pack.check_pack(extracted, native_runtime=runtime, stock_root=stock), [])
        with zipfile.ZipFile(archive) as packed:
            self.assertEqual(set(packed.namelist()), {"pack.json", "mod/mod.txt", "mod/zbd/mech-stock-shares.json"})
        self.assertEqual(tree_digest(source), before)
        self.assertEqual(tree_digest(stock), stock_before)
        registry = source / "mod/zbd/mech-stock-shares.json"
        good = registry.read_text(encoding="utf-8")
        cases = ["{}", good.replace("mech_thor", "missing"), good.replace('"version": 1', '"version": 2'),
                 good.replace('"slot": "model"', '"slot": "bad"'), good.replace('"mech": "alpha"', '"mech": "thor"')]
        for index, bad in enumerate(cases):
            with self.subTest(registry=bad):
                registry.write_text(bad, encoding="utf-8")
                destination = self.root / f"refused-{index}"
                with self.assertRaises(pack_builder.PackBuildError) as refused:
                    pack_builder.build_pack(source, destination, native_runtime=runtime, stock_root=stock)
                self.assertEqual([p.code for p in refused.exception.problems], ["stock-share-invalid"])
                self.assertEqual(list(destination.glob("*.mw3pack")), [])
        self.assertEqual(tree_digest(stock), stock_before)

    def _gameplay_source(
        self,
        name: str,
        mod_rows: str,
        extra_files: dict[str, str] | None = None,
        *,
        provides: dict | None = None,
    ) -> Path:
        manifest: dict = {
            "schema_version": 3,
            "game_id": "mw3",
            "id": name,
            "name": f"Pack {name}",
            "version": "1.0.0",
            "gameplay": {"root": "mod"},
        }
        if provides is not None:
            manifest["provides"] = provides
        files = {"mod/mod.txt": f"name=Pack {name}\n{mod_rows}"}
        if extra_files:
            files.update(extra_files)
        return write_source(self.root / name, manifest, files)

    def _built_manifest(self, source: Path, out_name: str) -> tuple[dict, str, str]:
        stdout_buf = io.StringIO()
        stderr_buf = io.StringIO()
        with redirect_stdout(stdout_buf), redirect_stderr(stderr_buf):
            archive = pack_builder.build_pack(source, self.output / out_name)
        extracted = unpack(archive, self.root / f"unpacked-{out_name}")
        self.assertEqual(check_pack.check_pack(extracted), [])
        manifest = json.loads((extracted / "pack.json").read_text(encoding="utf-8"))
        return manifest, stdout_buf.getvalue(), stderr_buf.getvalue()

    def test_discover_missions_world_fallback_and_filename_rules(self) -> None:
        source = self._gameplay_source(
            "world-fallback",
            "world=coast\nworld=ridge\nworld=noscript\nworld=dirscript\n",
            {
                "mod/coast.gs": "x",
                "mod/zbd/coast/gamez.zbd": "x",
                "mod/zbd/coast/readerm1.zbd": "x",
                "mod/zbd/coast/readerm4.zbd": "x",
                "mod/zbd/coast/ReaderM12.ZBD": "x",
                # Ignored by standalone world discovery: bad numbers, non-zbd, mp, dir.
                "mod/zbd/coast/readerm0.zbd": "x",
                "mod/zbd/coast/readerm02.zbd": "x",
                "mod/zbd/coast/readerm100.zbd": "x",
                "mod/zbd/coast/readerm5.zip": "x",
                "mod/zbd/coast/readermp1.zbd": "x",
                "mod/zbd/coast/readerm7.zbd/inside.dat": "x",
                "mod/ridge.gs": "x",
                "mod/zbd/ridge/gamez.zbd": "x",
                "mod/zbd/ridge/readerm4.zbd": "x",
                "mod/zbd/noscript/gamez.zbd": "x",
                "mod/zbd/noscript/readerm1.zbd": "x",
                "mod/dirscript.gs/inside.dat": "x",
                "mod/zbd/dirscript/gamez.zbd": "x",
                "mod/zbd/dirscript/readerm1.zbd": "x",
                # Stray world files without a world= row do not count.
                "mod/stray.gs": "x",
                "mod/zbd/stray/gamez.zbd": "x",
                "mod/zbd/stray/readerm1.zbd": "x",
            },
        )
        self.assertEqual(
            pack_builder.discover_missions(source, "mod"),
            [("coast", 1), ("coast", 4), ("coast", 12), ("ridge", 4)],
        )
        manifest, stdout_text, stderr_text = self._built_manifest(source, "world-fallback")
        self.assertEqual(stdout_text, "")
        self.assertEqual(stderr_text, "")
        self.assertEqual(
            manifest["provides"],
            {"missions": ["coast/1", "coast/4", "coast/12", "ridge/4"]},
        )

    def test_discover_missions_c1_and_c4b_map_layouts(self) -> None:
        c1_source = self._gameplay_source(
            "c1-map",
            "world=c1-map\nia_world=c1-map Coastal Map\n",
            {
                "mod/c1-map.gs": "x",
                "mod/zbd/c1-map/gamez.zbd": "x",
                "mod/zbd/c1-map/readerm1.zbd": "x",
                "mod/zbd/c1-map/readeria1.zbd": "x",
            },
        )
        self.assertEqual(pack_builder.discover_missions(c1_source, "mod"), [("c1-map", 1)])
        c1_manifest, _, _ = self._built_manifest(c1_source, "c1-map")
        self.assertEqual(
            c1_manifest["provides"],
            {"maps": ["Coastal Map"], "missions": ["c1-map/1"]},
        )

        c4b_source = self._gameplay_source(
            "c4b-map",
            "world=c4b-map\n",
            {
                "mod/c4b-map.gs": "x",
                "mod/zbd/c4b-map/gamez.zbd": "x",
                "mod/zbd/c4b-map/readerm4.zbd": "x",
            },
        )
        self.assertEqual(pack_builder.discover_missions(c4b_source, "mod"), [("c4b-map", 4)])
        c4b_manifest, _, _ = self._built_manifest(c4b_source, "c4b-map")
        self.assertEqual(c4b_manifest["provides"], {"missions": ["c4b-map/4"]})
        self.assertNotIn("maps", c4b_manifest["provides"])

    def test_discover_missions_incomplete_campaign_alone_and_beside_complete(self) -> None:
        world_files = {
            "mod/coast.gs": "x",
            "mod/zbd/coast/gamez.zbd": "x",
            "mod/zbd/coast/readerm1.zbd": "x",
            "mod/zbd/coast/readerm3.zbd": "x",
        }
        # Two-mission campaign missing mission 2's file: excluded whole -> fallback runs.
        alone = self._gameplay_source(
            "part-alone",
            "world=coast\ncampaign=part.txt\n",
            {
                **world_files,
                "mod/part.txt": "name=Part\nmission=coast 1\nmission=coast 2\n",
            },
        )
        self.assertEqual(
            pack_builder.discover_missions(alone, "mod"),
            [("coast", 1), ("coast", 3)],
        )

        # Beside a complete campaign in either order: complete wins and suppresses fallback.
        for label, order in (
            ("part-first", "campaign=part.txt\ncampaign=whole.txt\n"),
            ("whole-first", "campaign=whole.txt\ncampaign=part.txt\n"),
        ):
            with self.subTest(order=label):
                both = self._gameplay_source(
                    f"both-{label}",
                    f"world=coast\n{order}",
                    {
                        **world_files,
                        "mod/part.txt": "name=Part\nmission=coast 1\nmission=coast 2\n",
                        "mod/whole.txt": "name=Whole\nmission=coast 1\nmission=c1 2\n",
                    },
                )
                self.assertEqual(
                    pack_builder.discover_missions(both, "mod"),
                    [("coast", 1), ("c1", 2)],
                )

    def test_discover_missions_campaign_forms_numbers_interp_and_other_worlds(self) -> None:
        # Campaign accepts .zbd, .zbd.entries and .zip mission files.
        for suffix in (".zbd", ".zbd.entries", ".zip"):
            with self.subTest(suffix=suffix):
                src = self._gameplay_source(
                    f"form-{suffix.replace('.', '_')}",
                    "world=coast\ncampaign=story.txt\n",
                    {
                        "mod/coast.gs": "x",
                        "mod/zbd/coast/gamez.zbd": "x",
                        f"mod/zbd/coast/readerm6{suffix}": "x",
                        "mod/story.txt": "name=Story\nmission=coast 6\n",
                    },
                )
                self.assertEqual(pack_builder.discover_missions(src, "mod"), [("coast", 6)])

        # Campaign naming three other packs' worlds keeps all three.
        three_other = self._gameplay_source(
            "three-other",
            "campaign=story.txt\n",
            {
                "mod/story.txt": (
                    "name=Guest\n"
                    "mission=other_a 1\n"
                    "mission=other_b 2\n"
                    "mission=other_c 3\n"
                ),
            },
        )
        self.assertEqual(
            pack_builder.discover_missions(three_other, "mod"),
            [("other_a", 1), ("other_b", 2), ("other_c", 3)],
        )

        # Leading-zero number in a campaign parses to canonical int; non-numeric fails load.
        leading = self._gameplay_source(
            "leading-zero",
            "campaign=story.txt\n",
            {"mod/story.txt": "name=Story\nmission=c1 01\n"},
        )
        self.assertEqual(pack_builder.discover_missions(leading, "mod"), [("c1", 1)])

        non_numeric = self._gameplay_source(
            "non-numeric",
            "world=coast\ncampaign=bad.txt\n",
            {
                "mod/coast.gs": "x",
                "mod/zbd/coast/gamez.zbd": "x",
                "mod/zbd/coast/readerm1.zbd": "x",
                "mod/bad.txt": "name=Bad\nmission=coast x\n",
            },
        )
        self.assertEqual(pack_builder.discover_missions(non_numeric, "mod"), [("coast", 1)])

        # Unregistered own world folder fails the campaign and falls back to registered worlds.
        unregistered = self._gameplay_source(
            "unregistered-own",
            "world=ridge\ncampaign=story.txt\n",
            {
                "mod/coast.gs": "x",
                "mod/zbd/coast/gamez.zbd": "x",
                "mod/zbd/coast/readerm1.zbd": "x",
                "mod/ridge.gs": "x",
                "mod/zbd/ridge/gamez.zbd": "x",
                "mod/zbd/ridge/readerm4.zbd": "x",
                "mod/story.txt": "name=Story\nmission=coast 1\n",
            },
        )
        self.assertEqual(pack_builder.discover_missions(unregistered, "mod"), [("ridge", 4)])

        # Script only in pack interp.zbd cannot be confirmed: keeps mission and allows fallback.
        interp_only = self._gameplay_source(
            "interp-only",
            "world=coast\nworld=ridge\ncampaign=story.txt\n",
            {
                "mod/zbd/interp.zbd": "x",
                "mod/zbd/coast/gamez.zbd": "x",
                "mod/zbd/coast/readerm1.zbd": "x",
                "mod/ridge.gs": "x",
                "mod/zbd/ridge/gamez.zbd": "x",
                "mod/zbd/ridge/readerm4.zbd": "x",
                "mod/story.txt": "name=Story\nmission=coast 1\n",
            },
        )
        self.assertEqual(
            pack_builder.discover_missions(interp_only, "mod"),
            [("coast", 1), ("ridge", 4)],
        )

    def test_campaign_rows_split_only_where_the_runtime_splits_them(self) -> None:
        # The runtime reads one name= row here, so this campaign has no mission and doesn't load.
        for separator in ("\f", "\r", "\u2028", "\x85"):
            with self.subTest(separator=repr(separator)):
                campaign = self.root / "story.txt"
                campaign.write_bytes(f"name=Story{separator}mission=c1 1\n".encode("utf-8"))
                self.assertIsNone(pack_builder._parse_campaign_missions(campaign))
                self.assertEqual(
                    pack_builder._mod_file_rows(campaign),
                    [("name", f"Story{separator}mission=c1 1")],
                )
        # Windows line ends still work, and a Unicode space doesn't separate two words.
        campaign.write_bytes(b"name=Story\r\nmission=c1 1\r\n")
        self.assertEqual(pack_builder._parse_campaign_missions(campaign), [("c1", 1)])
        campaign.write_bytes("name=Story\nmission=c1\u00a01\n".encode("utf-8"))
        self.assertIsNone(pack_builder._parse_campaign_missions(campaign))

    def test_campaign_reference_is_normalized_like_the_runtime(self) -> None:
        story = {"mod/campaigns/story.txt": "name=Story\nmission=c1 1\n"}
        for number, reference in enumerate(
            ("./campaigns/story.txt", "campaigns//story.txt", ".\\campaigns\\.\\story.txt")
        ):
            with self.subTest(reference=reference):
                source = self._gameplay_source(
                    f"normalized-{number}", f"campaign={reference}\n", story
                )
                manifest, _, _ = self._built_manifest(source, f"normalized-{number}")
                self.assertEqual(
                    manifest["provides"], {"missions": ["c1/1"], "campaigns": ["Story"]}
                )
        for number, reference in enumerate(
            (
                "campaigns/../campaigns/story.txt",
                "campaigns/story.txt/.",
                "campaigns/story.txt/",
            )
        ):
            with self.subTest(reference=reference):
                source = self._gameplay_source(
                    f"refused-{number}", f"campaign={reference}\n", story
                )
                self.assertEqual(pack_builder.discover_missions(source, "mod"), [])

    def test_discover_missions_campaign_id_collision_ignores_case(self) -> None:
        base_files = {
            "mod/coast.gs": "x",
            "mod/zbd/coast/gamez.zbd": "x",
            "mod/zbd/coast/readerm1.zbd": "x",
            "mod/again/ONE.txt": "name=Second\nmission=c1 2\n",
        }
        # First loads and is incomplete: it still holds the id against again/ONE.txt.
        held = self._gameplay_source(
            "id-held",
            "world=coast\ncampaign=one.txt\ncampaign=again/ONE.txt\n",
            {
                **base_files,
                "mod/one.txt": "name=First\nmission=coast 1\nmission=coast 2\n",
            },
        )
        self.assertEqual(pack_builder.discover_missions(held, "mod"), [("coast", 1)])

        # First fails to load: second claims the id and suppresses fallback.
        not_loaded = self._gameplay_source(
            "id-not-loaded",
            "world=coast\ncampaign=one.txt\ncampaign=again/ONE.txt\n",
            {
                **base_files,
                "mod/one.txt": "mission=coast\n",
            },
        )
        self.assertEqual(pack_builder.discover_missions(not_loaded, "mod"), [("c1", 2)])

    def test_provides_ignores_caller_provides_and_omits_empty_missions(self) -> None:
        source = self._gameplay_source(
            "no-missions",
            "",
            provides={"missions": ["fake/1"], "maps": ["Fake"]},
        )
        manifest, _, _ = self._built_manifest(source, "no-missions")
        self.assertNotIn("provides", manifest)

    def test_unreportable_mission_names_are_omitted_with_counted_warning(self) -> None:
        fits_world = "x" * 78  # fits_world + "/1" is 80 chars, fits_world + "/12" is 81 chars.
        too_long_world = "y" * 79  # too_long_world + "/1" is 81 chars.

        cases = [
            ("unsafe-campaign", "arena+", True, [1, 12], [], 2),
            ("unsafe-fallback", "arena+", False, [1, 12], [], 2),
            ("length-campaign", fits_world, True, [1, 12], [f"{fits_world}/1"], 1),
            ("length-fallback", fits_world, False, [1, 12], [f"{fits_world}/1"], 1),
            ("over80-campaign", too_long_world, True, [1], [], 1),
            ("over80-fallback", too_long_world, False, [1], [], 1),
        ]
        for label, world, from_campaign, numbers, expected_listed, expected_omitted in cases:
            with self.subTest(case=label):
                files = {
                    f"mod/{world}.gs": "x",
                    f"mod/zbd/{world}/gamez.zbd": "x",
                }
                for number in numbers:
                    files[f"mod/zbd/{world}/readerm{number}.zbd"] = "x"
                mod_rows = f"world={world}\n"
                if from_campaign:
                    mod_rows += "world=fallback_world\ncampaign=story.txt\n"
                    files["mod/fallback_world.gs"] = "x"
                    files["mod/zbd/fallback_world/gamez.zbd"] = "x"
                    files["mod/zbd/fallback_world/readerm1.zbd"] = "x"
                    mission_lines = "".join(f"mission={world} {n}\n" for n in numbers)
                    files["mod/story.txt"] = f"name=Story\n{mission_lines}"

                source = self._gameplay_source(label, mod_rows, files)
                # discover_missions keeps every mission before display filtering, and
                # a complete campaign whose names are all omitted still suppresses fallback.
                self.assertEqual(
                    pack_builder.discover_missions(source, "mod"),
                    [(world, n) for n in numbers],
                )
                manifest, stdout_text, stderr_text = self._built_manifest(source, label)
                self.assertEqual(stdout_text, "")
                provides = manifest.get("provides", {})
                if expected_listed:
                    self.assertEqual(provides.get("missions"), expected_listed)
                else:
                    self.assertNotIn("missions", provides)
                warning_lines = [line for line in stderr_text.splitlines() if line.strip()]
                self.assertEqual(len(warning_lines), 1)
                self.assertIn(str(expected_omitted), warning_lines[0])
                self.assertNotIn(world, warning_lines[0])

    def test_discover_missions_refuses_linked_world_directories(self) -> None:
        outside = self.root / "outside-world"
        outside.mkdir()
        (outside / "gamez.zbd").write_text("x", encoding="utf-8")
        (outside / "readerm1.zbd").write_text("x", encoding="utf-8")
        source = self._gameplay_source(
            "linked-world",
            "world=coast\n",
            {"mod/coast.gs": "x"},
        )
        zbd_dir = source / "mod" / "zbd"
        zbd_dir.mkdir(parents=True)
        link = zbd_dir / "coast"
        try:
            os.symlink(outside, link, target_is_directory=True)
        except OSError as error:
            if os.name != "nt":
                self.skipTest(f"cannot create a directory link: {error}")
            result = subprocess.run(
                ["cmd", "/c", "mklink", "/J", str(link), str(outside)],
                capture_output=True,
                text=True,
            )
            if result.returncode:
                self.skipTest(f"cannot create a junction: {result.stderr}")
        self.addCleanup(lambda: os.rmdir(link) if os.name == "nt" else link.unlink())
        self.assertEqual(pack_builder.discover_missions(source, "mod"), [])


if __name__ == "__main__":
    unittest.main()
