"""Immutable map caches and real process locks, with small authored converter results."""

import hashlib
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor.core import formats, map_cache
from editor.core.exporter import compute_sha256
from editor.core.map_catalog import parse_maps_catalog


def authored_maps():
    entries = []
    for base, definition in map_cache.BASE_WORLDS.items():
        # Written out for c4b, so a wrong name in the table can't agree with itself.
        mission = "c4m4" if base == "c4b" else f"{base}m1"
        entries.append([
            "name", [mission], "bitmap", [f"{base}_recon"],
            "mpp", [-3.5], "offset", [10.0, 0.0, -20.0],
        ])
    return [["maps", entries]]


class MapCaches(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "install"
        self.tools = self.root / "tools"
        self.cache = self.root / "cache"
        self.tools.mkdir()
        (self.tools / "unzbd.exe").write_bytes(b"authored converter")
        for relative in ("reader.zbd", "interp.zbd", "rimage.zbd"):
            self.source(relative)
        for base, definition in map_cache.BASE_WORLDS.items():
            for relative in ("gamez.zbd", "anim.zbd", "reader.zbd",
                             f"readerm{definition.mission_number}.zbd"):
                self.source(f"{base}/{relative}")
            if definition.has_instant_action:
                self.source(f"{base}/readeria1.zbd")
        self.conversions = []
        for name in ("unpack_gamez_zbd", "unpack_anim_zbd", "unpack_reader_zbd", "unpack_interp_zbd",
                     "extract_single_texture"):
            patch = mock.patch.object(formats, name, side_effect=getattr(self, name))
            patch.start()
            self.addCleanup(patch.stop)

    def source(self, relative):
        path = self.install / "ZBD" / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(f"authored {relative}".encode())
        return path

    def unpack_reader_zbd(self, source, folder, *, mech3ax_dir):
        self.assertEqual(mech3ax_dir, self.tools)
        self.conversions.append(source)
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "data.json").write_text("[]")
        if source == self.install / "ZBD/reader.zbd":
            (folder / "maps.zrd.json").write_text(json.dumps(authored_maps()))
        return folder

    def unpack_gamez_zbd(self, source, folder, *, mech3ax_dir):
        self.conversions.append(source)
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "nodes.json").write_text("[]")
        return folder

    # Ours (#1363): cache conversion keeps animation data outside the install too.
    def unpack_anim_zbd(self, source, folder, *, mech3ax_dir):
        self.assertEqual(mech3ax_dir, self.tools)
        self.conversions.append(source)
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "metadata.json").write_text('{"anim_def_names": [], "script_names": []}')
        return folder

    def unpack_interp_zbd(self, source, output, *, mech3ax_dir):
        self.conversions.append(source)
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text('[{"name":"c1.gs","lines":["Quit"]}]')
        return output

    def extract_single_texture(self, source, bitmap, output, *, mech3ax_dir):
        self.conversions.append(source)
        output.write_bytes(b"authored image placeholder")
        return True

    def prepare(self, base="c1"):
        return map_cache.prepare_map_caches(
            base, game_root=self.install, mech3ax_dir=self.tools, cache_dir=self.cache
        )

    def check(self, base="c1"):
        return map_cache.check_map_caches(
            base, game_root=self.install, mech3ax_dir=self.tools, cache_dir=self.cache
        )

    def test_cold_start_all_bases_and_unchanged_reuse(self):
        for base, definition in map_cache.BASE_WORLDS.items():
            with self.subTest(base=base):
                prepared = self.prepare(base)
                expected = {
                    f"{base}_gamez", f"{base}_anim", f"{base}_reader", "global_reader", "interp",
                    f"{base}_readerm{definition.mission_number}", f"{base}_recon",
                }
                if definition.has_instant_action:
                    expected.add(f"{base}_readeria1")
                self.assertEqual(set(prepared), expected)
                self.assertEqual(prepared, self.check(base))
                calls = len(self.conversions)
                self.assertEqual(self.prepare(base), prepared)
                self.assertEqual(len(self.conversions), calls)
                for name, generation in prepared.items():
                    pointer = json.loads((self.cache / f"{name}.json").read_text())
                    self.assertEqual(pointer, {"schema_version": 1, "identity": generation.name})
                    self.assertEqual(generation.parent, self.cache / name)
                calibration = json.loads((prepared[f"{base}_recon"] / "calibration.json")
                                         .read_text())
                self.assertEqual(calibration, {
                    "name": "c4m4" if base == "c4b" else f"{base}m1",
                    "bitmap": f"{base}_recon", "mpp": -3.5, "offset": [10.0, 0.0, -20.0],
                })
                self.assertTrue((prepared[f"{base}_recon"] / "recon.png").is_file())

    def test_source_converter_and_extractor_changes_invalidate(self):
        previous = self.prepare()
        changes = [self.install / "ZBD/c1/gamez.zbd", self.tools / "unzbd.exe"]
        for path in changes:
            path.write_bytes(path.read_bytes() + b" changed")
            with self.assertRaisesRegex(map_cache.CacheError, "map-prepare needed: .*c1_gamez"):
                self.check()
            refreshed = self.prepare()
            self.assertNotEqual(previous["c1_gamez"], refreshed["c1_gamez"])
            previous = refreshed
        with mock.patch.object(map_cache, "EXTRACTOR_VERSION", "authored-next-version"):
            with self.assertRaisesRegex(map_cache.CacheError, "map-prepare needed:"):
                self.check()
            self.assertNotEqual(previous["c1_gamez"], self.prepare()["c1_gamez"])

    def test_each_source_is_hashed_at_most_twice(self):
        with mock.patch.object(map_cache, "compute_sha256", wraps=compute_sha256) as hash_file:
            self.prepare()
        counts = {}
        for call in hash_file.call_args_list:
            path = call.args[0]
            counts[path] = counts.get(path, 0) + 1
        self.assertTrue(counts)
        self.assertTrue(all(count <= 2 for count in counts.values()), counts)

    # Ours (#1363): an old anim generation must never supply copies for a changed base.
    def test_animation_source_changes_invalidate_its_generation(self):
        previous = self.prepare()
        self.source("c1/anim.zbd").write_bytes(b"changed authored animation bank")
        with self.assertRaisesRegex(map_cache.CacheError, "map-prepare needed: .*c1_anim"):
            self.check()
        refreshed = self.prepare()
        self.assertNotEqual(refreshed["c1_anim"], previous["c1_anim"])
        self.assertEqual(refreshed["c1_gamez"], previous["c1_gamez"])

    def test_changed_during_conversion_keeps_all_old_pointers(self):
        previous = self.prepare()
        source = self.install / "ZBD/c1/gamez.zbd"
        source.write_bytes(b"first revision")

        def changing(source_path, folder, *, mech3ax_dir):
            result = self.unpack_gamez_zbd(source_path, folder, mech3ax_dir=mech3ax_dir)
            source.write_bytes(b"second revision")
            return result

        with mock.patch.object(formats, "unpack_gamez_zbd", side_effect=changing):
            with self.assertRaisesRegex(map_cache.CacheError, "changed"):
                self.prepare()
        for name, generation in previous.items():
            self.assertEqual(map_cache.current_generation(self.cache, name), generation)
            self.assertTrue(generation.is_dir())

    def test_publication_failures_keep_old_generation_and_cleanup_cannot_fail_commit(self):
        first = "1" * 64
        second = "2" * 64

        def fill(folder):
            (folder / "own.txt").write_text("complete")

        old = map_cache.publish_generation(self.cache, "authored", first, fill)
        for operation in ("extract", "rename", "pointer"):
            with self.subTest(operation=operation):
                failing_fill = fill
                target = "_write_pointer"
                if operation == "extract":
                    failing_fill = mock.Mock(side_effect=RuntimeError("extract failed"))
                    patch = mock.patch.object(map_cache, "_write_pointer", wraps=map_cache._write_pointer)
                elif operation == "rename":
                    patch = mock.patch.object(map_cache.os, "rename", side_effect=OSError("rename"))
                else:
                    patch = mock.patch.object(map_cache, target, side_effect=OSError("pointer"))
                with patch:
                    with self.assertRaises(map_cache.CacheError):
                        map_cache.publish_generation(self.cache, "authored", second, failing_fill)
                self.assertEqual(map_cache.current_generation(self.cache, "authored"), old)
                self.assertEqual((old / "own.txt").read_text(), "complete")
        # The pointer failure left a complete renamed generation; it must be reused untouched.
        never_fill = mock.Mock(side_effect=AssertionError("existing generation was written"))
        with mock.patch.object(map_cache, "_cleanup_generations", side_effect=OSError("cleanup")):
            new = map_cache.publish_generation(self.cache, "authored", second, never_fill)
        self.assertEqual(map_cache.current_generation(self.cache, "authored"), new)
        never_fill.assert_not_called()

    def test_damaged_or_escaping_pointers_are_missing(self):
        # Every folder a bad pointer names exists, so only the pointer checks can refuse it.
        good_identity = "a" * 64
        (self.cache / "authored" / good_identity).mkdir(parents=True)
        (self.cache / "outside").mkdir()
        pointer = self.cache / "authored.json"
        pointer.write_text(json.dumps({"schema_version": 1, "identity": good_identity}))
        self.assertIsNotNone(map_cache.current_generation(self.cache, "authored"))
        bad_values = [
            "not json", "[]", '{"schema_version":true,"identity":"' + "a" * 64 + '"}',
            json.dumps({"schema_version": 1, "identity": "../outside"}),
            json.dumps({"schema_version": 1, "identity": "a" * 64, "extra": 0}),
        ]
        for value in bad_values:
            pointer.write_text(value)
            with self.subTest(pointer=value):
                self.assertIsNone(map_cache.current_generation(self.cache, "authored"))

    def test_damaged_pointer_of_a_prepared_cache_asks_for_map_prepare(self):
        self.prepare()
        (self.cache / "c1_gamez.json").write_text("not json")
        with self.assertRaisesRegex(map_cache.CacheError, "map-prepare needed: .*c1_gamez"):
            self.check()

    def test_missing_converter_folder_never_falls_back_to_settings(self):
        self.tools = None
        with mock.patch.object(formats, "tool_directory") as settings_lookup:
            for operation in (self.prepare, self.check):
                with self.assertRaisesRegex(map_cache.CacheError, "^converter: "):
                    operation()
        settings_lookup.assert_not_called()

    def test_check_refuses_linked_cache_content(self):
        prepared = self.prepare()
        linked_file = prepared["c1_gamez"] / "nodes.json"
        is_link = map_cache._is_link

        # Creating a real link needs a privilege many Windows accounts don't have.
        with mock.patch.object(
            map_cache, "_is_link", side_effect=lambda path: path == linked_file or is_link(path)
        ):
            with self.assertRaisesRegex(map_cache.CacheError, "linked cache content"):
                self.check()

    def test_cleanup_only_removes_owned_direct_children(self):
        prepared = self.prepare()
        parent = prepared["c1_gamez"].parent
        unrelated = parent / "notes"
        unrelated.mkdir()
        (unrelated / "keep.txt").write_text("keep")
        stale = parent / ("a" * 64)
        stale.mkdir()
        (stale / "old.txt").write_text("old")
        staging = parent / (map_cache.STAGING_PREFIX + "abandoned")
        staging.mkdir()
        self.prepare()
        self.assertFalse(stale.exists())
        self.assertFalse(staging.exists())
        self.assertEqual((unrelated / "keep.txt").read_text(), "keep")
        self.assertTrue((self.cache / ".map-tools.lock").is_file())

    def test_missing_recon_entry_or_image_is_an_error(self):
        original = self.unpack_reader_zbd

        def missing_entry(source, folder, *, mech3ax_dir):
            result = original(source, folder, mech3ax_dir=mech3ax_dir)
            if (folder / "maps.zrd.json").exists():
                (folder / "maps.zrd.json").write_text('[["maps", []]]')
            return result

        with mock.patch.object(formats, "unpack_reader_zbd", side_effect=missing_entry):
            with self.assertRaisesRegex(map_cache.CacheError, "c1m1"):
                self.prepare()
        with mock.patch.object(formats, "extract_single_texture", return_value=False):
            with self.assertRaisesRegex(map_cache.CacheError, "c1_recon"):
                self.prepare()

    def test_case_insensitive_lookup_and_missing_input_errors(self):
        self.assertEqual(map_cache.find_install_file(self.install, "zbd/C1/GAMEZ.ZBD"),
                         self.install / "ZBD/c1/gamez.zbd")
        for relative in ("../outside", "/absolute", "ZBD/c1"):
            with self.assertRaises(map_cache.CacheError):
                map_cache.find_install_file(self.install, relative)
        with self.assertRaisesRegex(map_cache.CacheError, "base"):
            self.prepare("t1")
        (self.install / "ZBD/c1/readerm1.zbd").unlink()
        with self.assertRaisesRegex(map_cache.CacheError, "readerm1.zbd"):
            self.prepare()

    def test_cache_inside_install_is_refused_before_writing(self):
        self.cache = self.install / "cache"
        with self.assertRaisesRegex(map_cache.CacheError, "install"):
            self.prepare()
        self.assertFalse(self.cache.exists())

    def test_links_are_refused_and_cleanup_does_not_follow_them(self):
        self.cache.mkdir()
        outside = self.root / "outside"
        outside.mkdir()
        (outside / "keep.txt").write_text("keep")
        link = self.cache / "linked"
        try:
            link.symlink_to(outside, target_is_directory=True)
        except OSError as error:
            self.skipTest(f"Creating links is unavailable: {error}")
        with self.assertRaises(map_cache.CacheError):
            with map_cache.folder_lock(link, "authored"):
                self.fail("link lock accepted")
        prepared = self.prepare()
        (prepared["c1_gamez"].parent / ("b" * 64)).symlink_to(outside, target_is_directory=True)
        self.prepare()
        self.assertEqual((outside / "keep.txt").read_text(), "keep")
        lock = outside / ".map-tools.lock"
        lock.symlink_to(outside / "keep.txt")
        with self.assertRaises(map_cache.CacheError):
            with map_cache.folder_lock(outside, "authored"):
                self.fail("linked lock file accepted")

    def test_catalog_parser_preserves_editor_defaults_and_case(self):
        catalog = parse_maps_catalog([["maps", [["name", ["C1M1"]]]]])
        self.assertEqual(catalog["c1m1"], {
            "name": "C1M1", "bitmap": "C1M1", "mpp": 3.5, "offset": [0.0, 0.0, 0.0],
        })


LOCK_SCRIPT = r"""
import importlib.util
import pathlib
import sys
sys.path.insert(0, sys.argv[1])
module_path = pathlib.Path(sys.argv[1]) / 'editor/core/map_cache.py'
spec = importlib.util.spec_from_file_location('editor.core.map_cache', module_path)
module = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = module
spec.loader.exec_module(module)
print('ready', flush=True)
sys.stdin.readline()
try:
    with module.folder_lock(pathlib.Path(sys.argv[2]), 'child'):
        print('held', flush=True)
        sys.stdin.readline()
except module.CacheError as error:
    print(str(error).split(': ', 1)[0], flush=True)
"""


class ProcessLocks(unittest.TestCase):
    def child(self, folder):
        process = subprocess.Popen(
            [sys.executable, "-I", "-c", LOCK_SCRIPT,
             str(Path(__file__).resolve().parents[1]), str(folder)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, bufsize=1,
        )

        def cleanup():
            if process.poll() is None:
                process.kill()
            process.communicate(timeout=10)

        self.addCleanup(cleanup)
        self.assertEqual(process.stdout.readline().strip(), "ready")
        return process

    def release_start(self, process):
        process.stdin.write("start\n")
        process.stdin.flush()

    def test_lock_survives_normal_release_and_crash_and_serializes_recovery(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary) / "cache"
            with map_cache.folder_lock(folder, "parent"):
                pass
            self.assertTrue((folder / ".map-tools.lock").exists())
            holder = self.child(folder)
            self.release_start(holder)
            self.assertEqual(holder.stdout.readline().strip(), "held")
            with self.assertRaisesRegex(map_cache.CacheError, "^busy: "):
                with map_cache.folder_lock(folder, "parent"):
                    self.fail("overlapping lock acquired")
            # Start both rivals first, so they race for the lock the killed process still held.
            first = self.child(folder)
            second = self.child(folder)
            holder.kill()
            holder.wait(timeout=10)
            self.assertTrue((folder / ".map-tools.lock").exists())
            self.release_start(first)
            self.release_start(second)
            states = [first.stdout.readline().strip(), second.stdout.readline().strip()]
            self.assertCountEqual(states, ["held", "busy"])
            winner = first if states[0] == "held" else second
            winner.stdin.write("release\n")
            winner.stdin.flush()
            first.wait(timeout=10)
            second.wait(timeout=10)
            self.assertTrue((folder / ".map-tools.lock").exists())


@unittest.skipUnless(
    os.environ.get("MW3_MAP_PACK_INSTALL") and os.environ.get("MW3_MAP_PACK_MECH3AX"),
    "Set MW3_MAP_PACK_INSTALL and MW3_MAP_PACK_MECH3AX for local stock verification.",
)
class StockMapCaches(unittest.TestCase):
    def test_all_bases_interp_json_and_install_unchanged(self):
        install = Path(os.environ["MW3_MAP_PACK_INSTALL"])
        converters = Path(os.environ["MW3_MAP_PACK_MECH3AX"])
        zbd = map_cache.find_install_file(install, "zbd/reader.zbd").parent

        def listing():
            return sorted((path.relative_to(zbd).as_posix(), path.stat().st_size,
                           path.stat().st_mtime_ns) for path in zbd.rglob("*") if path.is_file())

        before = listing()
        sources = {}
        for base in map_cache.BASE_WORLDS:
            for description in map_cache.required_sources(base, install, converters).values():
                for relative, path in description.sources:
                    sources[path] = compute_sha256(path)
        try:
            with tempfile.TemporaryDirectory() as temporary:
                for base in map_cache.BASE_WORLDS:
                    prepared = map_cache.prepare_map_caches(
                        base, game_root=install, mech3ax_dir=converters, cache_dir=Path(temporary)
                    )
                    document = json.loads((prepared["interp"] / "interp.json").read_text())
                    self.assertIsInstance(document, list)
                    self.assertTrue(any(row["name"].lower() == f"{base}.gs" for row in document))
        finally:
            self.assertEqual(before, listing())
            self.assertEqual(sources, {path: compute_sha256(path) for path in sources})


if __name__ == "__main__":
    unittest.main()
