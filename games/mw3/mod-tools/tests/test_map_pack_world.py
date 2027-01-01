"""Call-time archive paths and transactional converter outputs, using authored ZIPs."""

import importlib
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
for _path in (str(MOD_TOOLS_DIR), str(TESTS_DIR), str(REPO_ROOT / "tools" / "packs")):
    if _path not in sys.path:
        sys.path.insert(0, _path)

import check_pack  # noqa: E402
from editor import config  # noqa: E402
from editor.core import (  # noqa: E402
    extract_assets_3d,
    formats,
    map_briefing,
    map_cache,
    map_pack,
    map_scenery,
    map_world,
)
from editor.core.map_pack import MapAsset, MapPackProject, TerrainConfig  # noqa: E402
from test_map_briefing import make_briefing_document  # noqa: E402
from test_map_pack_cache import LOCK_SCRIPT, authored_maps  # noqa: E402
from test_map_pack_records import (  # noqa: E402
    make_aiv_document,
    make_objectives_document,
    make_waynet_document,
    pairs,
    make_lighting_document,
)
from test_map_pack_scenery import (  # noqa: E402
    make_object_node,
    make_terrain_model,
    make_terrain_node,
    make_world_node,
)
from editor.core.environment import EnvironmentConfig, encode_mw34env1


class ConversionPaths(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.tools = self.root / "converters"
        self.tools.mkdir()
        for executable in ("unzbd.exe", "rezbd.exe"):
            (self.tools / executable).write_bytes(b"authored converter placeholder")
        self.source = self.root / "input.zbd"
        self.source.write_bytes(b"authored archive placeholder")

    def convert(self, command, **kwargs):
        self.assertEqual(Path(command[0]).parent, self.tools)
        destination = Path(command[-1])
        if command[2] == "interp":
            destination.write_text('[{"name":"c1.gs","lines":["Quit"]}]')
        elif Path(command[0]).name == "rezbd.exe":
            destination.write_bytes(b"packed")
        else:
            with zipfile.ZipFile(destination, "w") as archive:
                filename = "recon.png" if command[2] == "textures" else "nodes.json"
                archive.writestr(filename, b"authored data")
        return subprocess.CompletedProcess(command, 0, "", "")

    def test_imports_do_not_read_settings(self):
        with mock.patch.object(config, "load_settings", side_effect=PermissionError("settings")):
            importlib.reload(formats)
            importlib.reload(extract_assets_3d)

    def test_every_conversion_uses_explicit_tools(self):
        with mock.patch.object(formats.subprocess, "run", side_effect=self.convert):
            for kind in ("reader", "gamez", "anim"):
                folder = self.root / kind
                unpack = getattr(formats, f"unpack_{kind}_zbd")
                unpack(self.source, folder, mech3ax_dir=self.tools)
                self.assertEqual((folder / "nodes.json").read_bytes(), b"authored data")
                if kind == "anim":
                    continue  # A map's pack carries single definitions, never a packed bank.
                pack = getattr(formats, f"pack_{kind}_zbd")
                output = self.root / f"{kind}.zbd"
                pack(folder, output, mech3ax_dir=self.tools)
                self.assertEqual(output.read_bytes(), b"packed")
            image = self.root / "recon.png"
            self.assertTrue(formats.extract_single_texture(
                self.source, "recon", image, mech3ax_dir=self.tools
            ))
            self.assertEqual(image.read_bytes(), b"authored data")

    def test_default_tools_are_resolved_again_for_each_call(self):
        with mock.patch.object(formats, "tool_directory", return_value=self.tools) as lookup:
            self.assertTrue(formats.verify_tools_available())
            (self.tools / "unzbd.exe").unlink()
            self.assertFalse(formats.verify_tools_available())
            self.assertEqual(lookup.call_count, 2)

    def test_missing_converter_names_executable_and_folder(self):
        for executable, function in (
            ("unzbd.exe", formats.unpack_reader_zbd),
            ("rezbd.exe", formats.pack_gamez_zbd),
        ):
            with self.subTest(executable=executable):
                (self.tools / executable).unlink()
                with self.assertRaises(FileNotFoundError) as caught:
                    function(self.source, self.root / "out", mech3ax_dir=self.tools)
                self.assertIn(executable, str(caught.exception))
                self.assertIn(str(self.tools), str(caught.exception))

    def test_interp_is_json_and_uses_mw_interp(self):
        output = self.root / "interp.json"
        with mock.patch.object(formats.subprocess, "run", side_effect=self.convert) as run:
            result = formats.unpack_interp_zbd(self.source, output, mech3ax_dir=self.tools)
        self.assertEqual(result, output)
        self.assertEqual(run.call_args.args[0][1:3], ["mw", "interp"])
        self.assertNotEqual(run.call_args.args[0][-1], str(output))
        self.assertEqual(json.loads(output.read_text())[0]["name"], "c1.gs")

    def test_output_inside_the_source_folder_is_refused(self):
        folder = self.root / "gamez"
        folder.mkdir()
        (folder / "nodes.json").write_bytes(b"[]")
        with mock.patch.object(formats.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "inside its source folder"):
                formats.pack_gamez_zbd(folder, folder / "out.zbd", mech3ax_dir=self.tools)
        run.assert_not_called()
        self.assertEqual(list(folder.iterdir()), [folder / "nodes.json"])

    def test_packing_refuses_a_linked_folder(self):
        folder = self.root / "gamez"
        linked = folder / "linked"
        linked.mkdir(parents=True)
        (folder / "nodes.json").write_bytes(b"[]")
        # Creating a real link needs a privilege many Windows accounts don't have.
        with (
            mock.patch.object(formats, "_is_link", side_effect=lambda path: path == linked),
            mock.patch.object(formats.subprocess, "run") as run,
        ):
            with self.assertRaisesRegex(ValueError, "link"):
                formats.pack_gamez_zbd(folder, self.root / "out.zbd", mech3ax_dir=self.tools)
        run.assert_not_called()

    def test_packing_stops_at_a_folder_it_cannot_list(self):
        folder = self.root / "gamez"
        (folder / "locked").mkdir(parents=True)
        list_folder = os.scandir

        def refuse_locked(path):
            # Removing the temporary folder on Linux lists it by file descriptor, not by path.
            if not isinstance(path, int) and Path(path).name == "locked":
                raise PermissionError("authored")
            return list_folder(path)

        with (
            mock.patch.object(os, "scandir", side_effect=refuse_locked),
            mock.patch.object(formats.subprocess, "run") as run,
        ):
            with self.assertRaises(PermissionError):
                formats.pack_gamez_zbd(folder, self.root / "out.zbd", mech3ax_dir=self.tools)
        run.assert_not_called()

    def test_rooted_zip_members_are_refused(self):
        for filename in ("/nodes.json", "\\nodes.json"):

            def rooted(command, **kwargs):
                entry = zipfile.ZipInfo("nodes.json")
                # ZipInfo's constructor rewrites separators, so set the raw name afterwards.
                entry.filename = filename
                with zipfile.ZipFile(command[-1], "w") as archive:
                    archive.writestr(entry, b"[]")
                return subprocess.CompletedProcess(command, 0, "", "")

            with self.subTest(filename=filename):
                with mock.patch.object(formats.subprocess, "run", side_effect=rooted):
                    with self.assertRaisesRegex(ValueError, "Unsafe converter ZIP member"):
                        formats.unpack_gamez_zbd(
                            self.source, self.root / "rooted", mech3ax_dir=self.tools
                        )

    def test_linked_parent_of_a_relative_path_is_refused(self):
        linked_folder = Path.cwd().parent
        with mock.patch.object(
            formats, "_is_link", side_effect=lambda path: path == linked_folder
        ):
            with self.assertRaisesRegex(ValueError, "link"):
                formats._refuse_links(Path("out"))

    def test_failed_texture_extraction_keeps_the_existing_image(self):
        image = self.root / "recon.png"
        image.write_bytes(b"previous")

        def fail(command, **kwargs):
            Path(command[-1]).write_bytes(b"partial")
            return subprocess.CompletedProcess(command, 1, "", "authored failure")

        # A failed conversion, and a good archive that lacks the requested bitmap.
        for converter, bitmap in ((fail, "recon"), (self.convert, "absent")):
            with self.subTest(bitmap=bitmap):
                with mock.patch.object(formats.subprocess, "run", side_effect=converter):
                    self.assertFalse(formats.extract_single_texture(
                        self.source, bitmap, image, mech3ax_dir=self.tools
                    ))
                self.assertEqual(image.read_bytes(), b"previous")

    def test_failed_conversions_preserve_existing_outputs(self):
        def fail(command, **kwargs):
            Path(command[-1]).write_bytes(b"partial")
            return subprocess.CompletedProcess(command, 1, "", "authored failure")

        with mock.patch.object(formats.subprocess, "run", side_effect=fail):
            for kind in ("reader", "gamez"):
                unpack = getattr(formats, f"unpack_{kind}_zbd")
                pack = getattr(formats, f"pack_{kind}_zbd")
                folder = self.root / kind
                with self.assertRaises(RuntimeError):
                    unpack(self.source, folder, mech3ax_dir=self.tools)
                self.assertFalse(folder.exists())
                folder.mkdir()
                (folder / "own.txt").write_bytes(b"keep")
                with self.assertRaises(RuntimeError):
                    unpack(self.source, folder, mech3ax_dir=self.tools)
                self.assertEqual(list(folder.iterdir()), [folder / "own.txt"])
                output = self.root / f"{kind}.zbd"
                output.write_bytes(b"previous")
                with self.assertRaises(RuntimeError):
                    pack(folder, output, mech3ax_dir=self.tools)
                self.assertEqual(output.read_bytes(), b"previous")
            output = self.root / "interp.json"
            for existing in (False, True):
                if existing:
                    output.write_bytes(b"previous")
                with self.assertRaises(RuntimeError):
                    formats.unpack_interp_zbd(self.source, output, mech3ax_dir=self.tools)
                if existing:
                    self.assertEqual(output.read_bytes(), b"previous")
                else:
                    self.assertFalse(output.exists())

    def test_packing_refuses_a_link_to_a_file_outside_the_folder(self):
        folder = self.root / "gamez"
        folder.mkdir()
        outside = self.root / "outside.json"
        outside.write_text("private")
        try:
            (folder / "nodes.json").symlink_to(outside)
        except OSError as error:
            self.skipTest(f"Creating links is unavailable: {error}")
        with self.assertRaisesRegex(ValueError, "link"):
            formats.pack_gamez_zbd(folder, self.root / "gamez.zbd", mech3ax_dir=self.tools)
        self.assertFalse((self.root / "gamez.zbd").exists())

    def test_bad_zip_does_not_leave_partial_folder_or_overwrite_own_files(self):
        def broken_archive(command, **kwargs):
            with zipfile.ZipFile(command[-1], "w") as archive:
                archive.writestr("own.txt", "replacement")
                archive.writestr("../escape.txt", "escape")
            return subprocess.CompletedProcess(command, 0, "", "")

        folder = self.root / "extracted"
        folder.mkdir()
        (folder / "own.txt").write_text("original")
        with mock.patch.object(formats.subprocess, "run", side_effect=broken_archive):
            with self.assertRaises(ValueError):
                formats.unpack_gamez_zbd(self.source, folder, mech3ax_dir=self.tools)
        self.assertEqual((folder / "own.txt").read_text(), "original")
        self.assertFalse((self.root / "escape.txt").exists())


def _sample_interp_entries() -> list[dict]:
    entries = []
    for base in map_cache.BASE_WORLDS:
        entries.append(
            {
                "name": f"{base}.gs",
                "datetime": "2026-01-01T00:00:00Z",
                "lines": [
                    f"set DB {base}",
                    "source support\\compile.gw",
                    "LoadGameGen %DB%.flt %DB%",
                    "GameZReadZBDFile %GAMEZ%",
                    "source support\\%DB%.gw",
                    "Quit",
                ],
            }
        )
    return entries


def _sample_gamez_scene() -> tuple[list[dict], list[dict]]:
    world = make_world_node(
        left=-200.0, top=-100.0, right=100.0, bottom=100.0, rows=2, columns=3
    )
    terrain_model = make_terrain_model([(10.0, 0.0, 20.0), (-50.0, 2.0, -30.0)])
    # Ground surfaces for the start/nav lookup: a floor quad at y=0 over the
    # whole area and a hill quad at y=6 over (0..20, 10..30). Both wind so the
    # game's directed edge test takes them as ground (normal up).
    floor_model = make_terrain_model(
        [
            (-200.0, 0.0, -100.0),
            (-200.0, 0.0, 100.0),
            (100.0, 0.0, 100.0),
            (100.0, 0.0, -100.0),
        ]
    )
    floor_model["polygons"] = [{"vertex_indices": [0, 1, 2, 3], "flags": {}}]
    hill_model = make_terrain_model(
        [(0.0, 6.0, 10.0), (0.0, 6.0, 30.0), (20.0, 6.0, 30.0), (20.0, 6.0, 10.0)]
    )
    hill_model["polygons"] = [{"vertex_indices": [0, 1, 2, 3], "flags": {}}]
    nodes = [
        world,
        make_object_node("rbunk01", cell_x=0, cell_z=0),
        make_object_node("tur_srm01", cell_x=0, cell_z=0),
        make_object_node("comcntr", cell_x=1, cell_z=0),
        make_terrain_node("g0", 0, terrain_model, cell_x=2, cell_z=0, transform="Initial"),
        make_terrain_node("g_floor", 1, floor_model, cell_x=2, cell_z=1, transform="Initial"),
        make_terrain_node("g_hill", 2, hill_model, cell_x=0, cell_z=0, transform="Initial"),
        # A destructible object's parts are found by name inside a copy, so the bunker
        # template has a "healthy" part for its destruction animation to hide.
        make_object_node("healthy", parent_indices=[1]),
    ]
    nodes[1]["child_indices"] = [7]
    world["data"]["World"]["partitions"][0][0]["node_indices"] = [1, 2, 6]
    world["data"]["World"]["partitions"][0][1]["node_indices"] = [3]
    world["data"]["World"]["partitions"][0][2]["node_indices"] = [4]
    world["data"]["World"]["partitions"][1][2]["node_indices"] = [5]
    return nodes, [terrain_model, floor_model, hill_model]


def _folder_snapshot(folder: Path) -> dict[str, bytes]:
    if not folder.exists():
        return {}
    return {
        path.relative_to(folder).as_posix(): path.read_bytes()
        for path in sorted(folder.rglob("*"))
        if path.is_file()
    }


class MapWorldBuilderTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "install"
        self.tools = self.root / "tools"
        self.cache = self.root / "cache"
        self.output_dir = self.root / "output"
        self.output_dir.mkdir()
        self.tools.mkdir()
        for executable in ("unzbd.exe", "rezbd.exe"):
            (self.tools / executable).write_bytes(f"authored {executable}".encode("ascii"))

        for relative in ("reader.zbd", "interp.zbd", "rimage.zbd"):
            self._write_source(relative)
        for base, definition in map_cache.BASE_WORLDS.items():
            for relative in (
                "gamez.zbd",
                "anim.zbd",
                "reader.zbd",
                f"readerm{definition.mission_number}.zbd",
            ):
                self._write_source(f"{base}/{relative}")
            if definition.has_instant_action:
                self._write_source(f"{base}/readeria1.zbd")

        self.interp_entries = _sample_interp_entries()
        self.packed_gamez_payloads: list[tuple[list[dict], list[dict]]] = []
        self.packed_reader_payloads: dict[str, dict[str, object]] = {}

        for name in (
            "unpack_gamez_zbd",
            "unpack_anim_zbd",
            "unpack_reader_zbd",
            "unpack_interp_zbd",
            "extract_single_texture",
            "pack_gamez_zbd",
            "pack_reader_zbd",
        ):
            patcher = mock.patch.object(formats, name, side_effect=getattr(self, f"_stub_{name}"))
            patcher.start()
            self.addCleanup(patcher.stop)

    def _write_source(self, relative: str) -> Path:
        path = self.install / "zbd" / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(f"authored archive bytes for {relative}".encode("ascii"))
        return path

    def _stub_unpack_reader_zbd(self, source, folder, *, mech3ax_dir):
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "data.json").write_text("[]", encoding="utf-8")
        if source.resolve() == (self.install / "zbd/reader.zbd").resolve():
            (folder / "maps.zrd.json").write_text(json.dumps(authored_maps()), encoding="utf-8")
            return folder
        # As in the game: the world's reader holds the nets and objectives of every mission,
        # and a mission's own archive holds its starts.
        documents = {}
        if source.name == "reader.zbd":
            for name in ("waynet_1", "waynet_4", "waynet_ia1"):
                points = ("Able", "Baker", "Charlie")
                documents[f"{name}.zrd"] = make_waynet_document(name, points)
            documents["objectives.zrd"] = make_objectives_document()
            documents["world.zrd"] = make_lighting_document()
        elif source.name.startswith("reader"):
            documents["aiv.zrd"] = make_aiv_document()
            # Ours (#1020): authored valve records, separate from the world reader.
            documents["valves.zrd"] = [["boundary", ["value", [0]]]]
        for name, document in documents.items():
            (folder / f"{name}.json").write_text(json.dumps(document), encoding="utf-8")
        listed = [{"name": name, "flags": 7} for name in documents]
        (folder / "manifest.json").write_text(json.dumps(listed), encoding="utf-8")
        return folder

    def _stub_unpack_gamez_zbd(self, source, folder, *, mech3ax_dir):
        folder.mkdir(parents=True, exist_ok=True)
        nodes, models = _sample_gamez_scene()
        if getattr(self, "lighting_camera", False):
            nodes.append({"name": "camera1", "data": {"Camera": {"clip_far": 900.0}}})
        (folder / "nodes.json").write_text(json.dumps(nodes), encoding="utf-8")
        (folder / "models.json").write_text(json.dumps(models), encoding="utf-8")
        (folder / "materials.json").write_text("[]", encoding="utf-8")
        (folder / "metadata.json").write_text(json.dumps({
            "node_array_size": 20000, "node_last_free": len(nodes),
        }), encoding="utf-8")
        return folder

    # Ours (#1363): all data is authored; no original template or definition is in the test.
    def _stub_unpack_anim_zbd(self, source, folder, *, mech3ax_dir):
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "metadata.json").write_text(json.dumps({
            "anim_def_names": ["rbunk01-hit_bunker01-healthy"], "script_names": [],
        }), encoding="utf-8")
        (folder / "rbunk01-hit_bunker01-healthy.json").write_text(json.dumps({
            "name": "rbunk01", "anim_name": "hit_bunker01", "anim_root_name": "healthy",
            "activation": "WeaponHit", "ptrs": {"anim_ptr": 42}, "sequences": [],
        }), encoding="utf-8")
        return folder

    def _stub_unpack_interp_zbd(self, source, output, *, mech3ax_dir):
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps(self.interp_entries), encoding="utf-8")
        return output

    def _stub_extract_single_texture(self, source, bitmap, output, *, mech3ax_dir):
        output.write_bytes(b"authored recon png")
        return True

    def _stub_pack_gamez_zbd(self, source_dir, output_zbd, *, mech3ax_dir):
        self.assertEqual(Path(mech3ax_dir), self.tools)
        nodes = json.loads((Path(source_dir) / "nodes.json").read_text(encoding="utf-8"))
        models = json.loads((Path(source_dir) / "models.json").read_text(encoding="utf-8"))
        self.packed_gamez_payloads.append((nodes, models))
        payload = json.dumps({"nodes": nodes, "models": models}).encode("utf-8")
        Path(output_zbd).write_bytes(payload)
        return Path(output_zbd)

    def _stub_pack_reader_zbd(self, source_dir, output_zbd, *, mech3ax_dir):
        self.assertEqual(Path(mech3ax_dir), self.tools)
        payload = {}
        for path in sorted(Path(source_dir).rglob("*.zrd.json")):
            payload[path.name] = json.loads(path.read_text(encoding="utf-8"))
        # As the real packer does, leave out a record that the manifest doesn't list.
        manifest = json.loads((Path(source_dir) / "manifest.json").read_text(encoding="utf-8"))
        listed = {f"{entry['name']}.json" for entry in manifest}
        payload = {name: document for name, document in payload.items() if name in listed}
        self.packed_reader_payloads[Path(output_zbd).name] = payload
        Path(output_zbd).write_bytes(f"packed {Path(output_zbd).name}".encode("ascii"))
        return Path(output_zbd)

    def _prepare(self, base: str = "c1") -> dict[str, Path]:
        return map_cache.prepare_map_caches(
            base, game_root=self.install, mech3ax_dir=self.tools, cache_dir=self.cache
        )

    def _sample_project(self, *, pack_id: str = "iron-ridge", base: str = "c1") -> MapPackProject:
        assets = []
        if base == "c1":
            assets = [
                MapAsset("a1", "bunker", "North Bunker", 25.0, 4.0, -40.0, yaw_deg=90.0),
                MapAsset("t1", "trig_evac", "Evac", 9999.0, 0.0, 9999.0),
            ]
        return MapPackProject(
            pack_id=pack_id,
            pack_title="Iron Ridge Outpost",
            author="Core Critical test fixture",
            version="1.2.3",
            description="Authored test map.",
            base_operation=base,
            lighting=None,
            terrain=TerrainConfig(height_modifications={"10.0,20.0": 18.5}),
            drop_config={},
            assets=assets,
        )

    def test_c1_and_c4b_exact_layout_script_and_no_settings_read(self) -> None:
        self._prepare("c1")
        self._prepare("c4b")
        never_in_pack = (
            "map-banks.bin",
            ".cmd",
            "zbd/reader.zbd",
            "dfn_",
            "mission-lighting.bin",
            "environment.json",
            "briefing.txt",
            "drop_config.json",
            "objectives.json",
            "project.json",
            "anim.zbd",
            "texture",
            "rtexture",
        )
        drive_pattern = re.compile(r"[A-Za-z]:[\\/]|\\\\")

        with mock.patch.object(config, "load_settings", side_effect=PermissionError("no settings")):
            c1_out = self.output_dir / "custom-c1-name.mw3pack"
            built_c1 = map_pack.build_mw3pack(
                self._sample_project(pack_id="iron-ridge", base="c1"),
                c1_out,
                game_root=self.install,
                mech3ax_dir=self.tools,
                cache_dir=self.cache,
            )
            self.assertEqual(built_c1, c1_out.absolute())

            c4b_out = self.output_dir / "volcano-outpost.mw3pack"
            built_c4b = map_pack.build_mw3pack(
                self._sample_project(pack_id="volcano-outpost", base="c4b"),
                c4b_out,
                game_root=self.install,
                mech3ax_dir=self.tools,
                cache_dir=self.cache,
            )
            self.assertEqual(built_c4b, c4b_out.absolute())

        expected_c1 = {
            "pack.json",
            "mod/mod.txt",
            "mod/iron-ridge.gs",
            "mod/zbd/iron-ridge/gamez.zbd",
            "mod/zbd/iron-ridge/reader.zbd",
            "mod/zbd/iron-ridge/readerm1.zbd",
            "mod/zbd/iron-ridge/readeria1.zbd",
            "mod/zbd/iron-ridge/anim/rbunk02-hit_bunker02-healthy.json",
        }
        expected_c4b = {
            "pack.json",
            "mod/mod.txt",
            "mod/volcano-outpost.gs",
            "mod/zbd/volcano-outpost/gamez.zbd",
            "mod/zbd/volcano-outpost/reader.zbd",
            "mod/zbd/volcano-outpost/readerm4.zbd",
        }

        for archive_path, expected_names, pack_id, base in (
            (c1_out, expected_c1, "iron-ridge", "c1"),
            (c4b_out, expected_c4b, "volcano-outpost", "c4b"),
        ):
            with self.subTest(base=base):
                with zipfile.ZipFile(archive_path) as archive:
                    names = set(archive.namelist())
                    self.assertEqual(names, expected_names)
                    for name in names:
                        lower = name.lower()
                        for forbidden in never_in_pack:
                            self.assertNotIn(forbidden, lower)

                    manifest = json.loads(archive.read("pack.json").decode("utf-8"))
                    self.assertEqual(manifest["schema_version"], 3)
                    self.assertEqual(manifest["game_id"], "mw3")
                    self.assertEqual(manifest["id"], pack_id)
                    self.assertEqual(manifest["name"], "Iron Ridge Outpost")
                    self.assertEqual(manifest["version"], "1.2.3")
                    self.assertEqual(manifest["gameplay"], {"root": "mod"})

                    mod_txt = archive.read("mod/mod.txt").decode("utf-8")
                    # Ours (#1345): the base declaration follows its world for old readers.
                    self.assertIn(
                        f"world={pack_id}\nworld_base={pack_id} {base}\n", mod_txt
                    )
                    if base == "c1":
                        self.assertIn(f"ia_world={pack_id} Iron Ridge Outpost\n", mod_txt)
                        self.assertEqual(manifest["provides"]["maps"], ["Iron Ridge Outpost"])
                        self.assertEqual(manifest["provides"]["missions"], [f"{pack_id}/1"])
                    else:
                        self.assertNotIn("ia_world=", mod_txt)
                        self.assertNotIn("maps", manifest["provides"])
                        self.assertEqual(manifest["provides"]["missions"], [f"{pack_id}/4"])

                    script_bytes = archive.read(f"mod/{pack_id}.gs")
                    script_text = script_bytes.decode("ascii")
                    self.assertIn("\r\n", script_text)
                    self.assertNotIn("\n", script_text.replace("\r\n", ""))
                    script_lines = script_text.split("\r\n")[:-1]
                    self.assertIn(f"set DB {pack_id}", script_lines)
                    self.assertIn(f"source support\\{base}.gw", script_lines)
                    self.assertIn(f"set GAMEZ %RTIME%\\{pack_id}\\gamez.zbd", script_lines)
                    self.assertIn(f"AnimSetZBDFile %RTIME%\\{base}\\anim.zbd", script_lines)
                    self.assertIn("LoadGameGen %DB%.flt %DB%", script_lines)
                    self.assertEqual(script_lines[-1], "Quit")
                    quit_index = script_lines.index("Quit")
                    gamez_read_index = script_lines.index("GameZReadZBDFile %GAMEZ%")
                    self.assertGreater(quit_index, gamez_read_index)

                    # No drive or absolute path in any text file.
                    for text_name in ("pack.json", "mod/mod.txt", f"mod/{pack_id}.gs"):
                        content = archive.read(text_name).decode("utf-8")
                        self.assertIsNone(drive_pattern.search(content), text_name)

                    # Unmodified reader archives are byte copies of the install's archives.
                    mission_number = map_cache.BASE_WORLDS[base].mission_number
                    # Ours (#1020): the c1 fixture's trigger now edits both mission archives.
                    unchanged = ["reader.zbd"]
                    if base == "c4b":
                        unchanged.append(f"readerm{mission_number}.zbd")
                    for arc in unchanged:
                        self.assertEqual(
                            archive.read(f"mod/zbd/{pack_id}/{arc}"),
                            (self.install / f"zbd/{base}/{arc}").read_bytes(),
                        )
                    if base == "c1":
                        for arc in ("readerm1.zbd", "readeria1.zbd"):
                            self.assertEqual(
                                archive.read(f"mod/zbd/{pack_id}/{arc}"),
                                f"packed {arc}".encode("ascii"),
                            )
                            records = self.packed_reader_payloads[arc]
                            self.assertIn("reg_map_trigger_1.zrd.json", records)
                            self.assertEqual(
                                pairs(records["valves.zrd.json"][0])["map_trigger_1"],
                                ["value", [0]],
                            )

                # Extract and verify with check_pack.py directly.
                extracted = self.root / f"extracted-{base}"
                with zipfile.ZipFile(archive_path) as archive:
                    archive.extractall(extracted)
                self.assertEqual(check_pack.check_pack(extracted), [])

        # Ours (#1363): the appended copy moves; the base object remains at its original position.
        c1_nodes, c1_models = self.packed_gamez_payloads[0]
        copies = [node for node in c1_nodes if node.get("name") == "rbunk02"]
        self.assertEqual(len(copies), 1)
        self.assertEqual(
            copies[0]["data"]["Object3d"]["transform"]["RotateTranslateScale"]["translate"],
            {"x": 25.0, "y": 4.0, "z": -40.0},
        )
        self.assertEqual(copies[0]["area_partition"], {"x": 2, "z": 1})
        self.assertEqual(c1_nodes[1], _sample_gamez_scene()[0][1])
        self.assertEqual(c1_models[0]["vertices"][0]["y"], 18.5)

    # Ours (#1019): a present default profile is exported, not mistaken for inheritance.
    def test_lighting_presence_round_trips_without_changing_saved_angles(self) -> None:
        for document in ({}, {"lighting": None}, {"lighting": {}},
                         {"lighting": {"azimuth": -27.5}}):
            with self.subTest(document=document):
                project = MapPackProject.from_dict(document)
                saved = project.to_dict()
                restored = MapPackProject.from_dict(saved)
                if document.get("lighting") is None:
                    self.assertIsNone(project.lighting)
                    self.assertIsNone(saved["lighting"])
                    self.assertIsNone(restored.lighting)
                else:
                    self.assertIsNotNone(restored.lighting)
                    self.assertEqual(restored.lighting.azimuth,
                                     document["lighting"].get("azimuth", 235.0))

    def test_two_map_profiles_are_world_scoped_and_repack_original_lighting(self) -> None:
        self.lighting_camera = True
        self._prepare("c1")
        for pack_id, lighting in (("own-default", EnvironmentConfig()),
                                  ("own-night", EnvironmentConfig(azimuth=-27.5,
                                                                  rain_intensity=0.7))):
            project = self._sample_project(pack_id=pack_id)
            # No objects: a trigger would change the mission archives, and lighting must not.
            project.assets = []
            project.lighting = lighting
            output = self.output_dir / f"{pack_id}.mw3pack"
            map_world.build_mw3pack(project, output, game_root=self.install,
                                   mech3ax_dir=self.tools, cache_dir=self.cache)
            with zipfile.ZipFile(output) as archive:
                lighting_name = f"mod/zbd/{pack_id}/mission-lighting.bin"
                self.assertEqual(archive.read(lighting_name), encode_mw34env1("map", lighting))
                self.assertEqual([name for name in archive.namelist()
                                  if name.endswith("mission-lighting.bin")], [lighting_name])
                for filename in ("readerm1.zbd", "readeria1.zbd"):
                    self.assertEqual(archive.read(f"mod/zbd/{pack_id}/{filename}"),
                                     (self.install / "zbd/c1" / filename).read_bytes())
            world = self.packed_reader_payloads["reader.zbd"]["world.zrd.json"]
            for block_name in ("m1", "m4", "ia1"):
                block = pairs(pairs(world[0])[block_name])
                self.assertEqual(pairs(block["sun"])["orientation"],
                                 [-lighting.elevation, 90.0 - lighting.azimuth, 0.0])
                self.assertEqual(pairs(block["fog"])["hwrange"], [450.0, 900.0])

    def test_invalid_lighting_is_refused_before_cache_access_or_output_writes(self) -> None:
        project = self._sample_project()
        project.lighting = EnvironmentConfig(sun_strength=float("nan"))
        before = _folder_snapshot(self.output_dir)
        with mock.patch.object(map_cache, "check_map_caches_with_hashes") as caches:
            with self.assertRaisesRegex(map_world.MapExportError, "sun_strength"):
                map_world.build_mw3pack(project, self.output_dir / "bad.mw3pack",
                                       game_root=self.install, mech3ax_dir=self.tools,
                                       cache_dir=self.cache)
        caches.assert_not_called()
        self.assertEqual(_folder_snapshot(self.output_dir), before)

    def test_two_maps_on_one_base_share_no_conflicting_world_files(self) -> None:
        self._prepare("c1")
        cache_before = _folder_snapshot(self.cache)
        install_before = _folder_snapshot(self.install)
        out_a = self.output_dir / "map-a.mw3pack"
        out_b = self.output_dir / "map-b.mw3pack"
        map_pack.build_mw3pack(
            self._sample_project(pack_id="map-alpha", base="c1"),
            out_a,
            game_root=self.install,
            mech3ax_dir=self.tools,
            cache_dir=self.cache,
        )
        map_pack.build_mw3pack(
            self._sample_project(pack_id="map-beta", base="c1"),
            out_b,
            game_root=self.install,
            mech3ax_dir=self.tools,
            cache_dir=self.cache,
        )
        with zipfile.ZipFile(out_a) as zip_a, zipfile.ZipFile(out_b) as zip_b:
            world_a = {n for n in zip_a.namelist() if n not in ("pack.json", "mod/mod.txt")}
            world_b = {n for n in zip_b.namelist() if n not in ("pack.json", "mod/mod.txt")}
        self.assertEqual(world_a & world_b, set())
        # Each build edits its own copy: map B must not start from map A's terrain.
        self.assertEqual(_folder_snapshot(self.cache), cache_before)
        self.assertEqual(_folder_snapshot(self.install), install_before)

    def test_spawn_and_nav_rewrite_records_and_changed_archives_are_repacked(self) -> None:
        self._prepare("c1")
        project = self._sample_project()
        project.assets = [
            MapAsset("s1", "spawn", "Start", 10.0, 8.0, 20.0, yaw_deg=90.0, faction="player"),
            MapAsset("n1", "nav", "Alpha", 30.0, 1.0, -40.0),
            MapAsset("n2", "nav", "Beta", -60.0, 0.0, 50.0),
        ]
        out_path = self.output_dir / "start-nav.mw3pack"
        map_pack.build_mw3pack(
            project,
            out_path,
            game_root=self.install,
            mech3ax_dir=self.tools,
            cache_dir=self.cache,
        )
        # The three reader archives changed, so they are packed from the cache
        # instead of copied from the install.
        with zipfile.ZipFile(out_path) as archive:
            for arc in ("reader.zbd", "readerm1.zbd", "readeria1.zbd"):
                packed = archive.read(f"mod/zbd/iron-ridge/{arc}")
                self.assertTrue(packed.startswith(b"packed "), arc)
                self.assertNotEqual(packed, (self.install / f"zbd/c1/{arc}").read_bytes())
        payloads = self.packed_reader_payloads
        self.assertEqual(set(payloads), {"reader.zbd", "readerm1.zbd", "readeria1.zbd"})

        # The start stands on the hill, 6 m up, which is nearest to the project's 8 m.
        for arc in ("readerm1.zbd", "readeria1.zbd"):
            aiv = pairs(payloads[arc]["aiv.zrd.json"][0])
            for name in ("player", "stealth"):
                self.assertEqual(aiv[name][1:3], [[10.0, 6.0, 20.0], 90.0])
        reader = payloads["reader.zbd"]
        for name in ("waynet_1.zrd.json", "waynet_ia1.zrd.json"):
            net = pairs(reader[name][0])
            self.assertEqual(net["node_00"][1], [10.0, 6.0, 20.0])
            self.assertEqual(net["node_01"][1], [30.0, 0.0, -40.0])
            self.assertEqual(net["node_02"][4], ["Beta"])
            self.assertNotIn("node_03", net)
        # The other documents of a packed archive stay in it as they were.
        self.assertEqual(
            reader["waynet_4.zrd.json"],
            make_waynet_document("waynet_4", ("Able", "Baker", "Charlie")),
        )

    # Ours (#1020): cover actual builder wiring and optional mine-file creation together.
    def test_objectives_triggers_and_mines_pack_with_start_and_nav_edits(self) -> None:
        self._prepare("c1")
        project = self._sample_project()
        project.assets = [
            MapAsset("b1", "bunker", "Bunker", 25.0, 4.0, -40.0),
            MapAsset("s1", "spawn", "Start", 10.0, 8.0, 20.0, faction="player"),
            MapAsset("n1", "nav", "Ridge", 30.0, 0.0, -40.0),
            MapAsset("e1", "trig_evac", "Evac", 30.0, 0.0, -40.0,
                     trigger_message="Return to the dropship"),
            MapAsset("m1", "trig_minefield", "Minefield", 30.0, 9.0, -40.0,
                     trigger_radius=5.0),
        ]
        project.objectives = {
            "primary": [{"desc": "Destroy bunker", "target": "b1"},
                        {"desc": "Extract", "target": "e1"}],
            "secondary": [{"desc": "Reach ridge", "target": "n1"}],
        }
        cache_before = _folder_snapshot(self.cache)
        install_before = _folder_snapshot(self.install)
        map_pack.build_mw3pack(
            project, self.output_dir / "mission.mw3pack", game_root=self.install,
            mech3ax_dir=self.tools, cache_dir=self.cache,
        )
        reader = self.packed_reader_payloads["reader.zbd"]
        goals = pairs(pairs(reader["objectives.zrd.json"][0])["m1"])
        self.assertEqual(goals["primary"], ["node_change", [
            "desc", ["Destroy bunker"], "node", ["rbunk02", "healthy"], "state", ["inactive"],
        ]])
        self.assertEqual(goals["secondary"], ["reach_area", [
            "desc", ["Reach ridge"], "nav", ["Able"], "radius", [50.0],
        ]])
        self.assertEqual(goals["final"][0], "valve_change")
        mines = pairs(reader["landmines.zrd.json"][0])
        self.assertEqual(mines, {"weapon": ["LANDMINE"], "radius": [20.0],
                                 "m1": [[30.0, 0.0, -40.0]]})
        for archive in ("readerm1.zbd", "readeria1.zbd"):
            records = self.packed_reader_payloads[archive]
            self.assertIn("reg_map_trigger_1.zrd.json", records)
            player = pairs(records["aiv.zrd.json"][0])["player"]
            self.assertEqual(player[1], [10.0, 6.0, 20.0])
            self.assertEqual(len(pairs(player[4:])["vlist"]), 3)
            self.assertEqual(pairs(records["valves.zrd.json"][0])["map_trigger_1"], [
                "value", [0], "message", ["Return to the dropship", 1],
            ])
        self.assertEqual(_folder_snapshot(self.cache), cache_before)
        self.assertEqual(_folder_snapshot(self.install), install_before)

    def test_a_drop_loadout_is_a_listed_record_of_the_missions_own_archives(self) -> None:
        project = self._sample_project()
        project.assets = []
        project.drop_config = {"player_mech": "mech_madcat", "armor_tons": 9.5}
        record = ["version", [1], "mech", ["madcat"], "configuration", [["engine", ["rating", [300]]]]]
        listed = {"name": "aiv.zrd", "flags": 7, "info": {"Valid": {"comment": "c", "datetime": "d"}}}
        manifests = {}

        def unpack(source, folder, *, mech3ax_dir):
            self._stub_unpack_reader_zbd(source, folder, mech3ax_dir=mech3ax_dir)
            (folder / "manifest.json").write_text(json.dumps([listed]), encoding="utf-8")
            return folder

        def pack(source_dir, output_zbd, *, mech3ax_dir):
            manifest = json.loads((Path(source_dir) / "manifest.json").read_text(encoding="utf-8"))
            manifests[Path(output_zbd).name] = [entry["name"] for entry in manifest]
            return self._stub_pack_reader_zbd(source_dir, output_zbd, mech3ax_dir=mech3ax_dir)

        # The loadout's own rules have their tests; here only its way into the pack counts.
        with (
            mock.patch.object(formats, "unpack_reader_zbd", side_effect=unpack),
            mock.patch.object(formats, "pack_reader_zbd", side_effect=pack),
            mock.patch.object(map_world.map_loadout, "compile_loadout", return_value=record),
        ):
            self._prepare("c1")
            map_pack.build_mw3pack(
                project,
                self.output_dir / "loadout.mw3pack",
                game_root=self.install,
                mech3ax_dir=self.tools,
                cache_dir=self.cache,
            )
        # The world's own reader has no loadout, so no other mission can pick it up.
        self.assertEqual(
            manifests,
            {
                "readerm1.zbd": ["aiv.zrd", "player_loadout.zrd"],
                "readeria1.zbd": ["aiv.zrd", "player_loadout.zrd"],
            },
        )
        for archive in manifests:
            packed = self.packed_reader_payloads[archive]["player_loadout.zrd.json"]
            self.assertEqual(packed, [record])

    # Ours (#1020): the map's briefing text is a listed record of the world's own reader.
    def test_a_map_briefing_is_a_listed_record_of_the_worlds_own_reader(self) -> None:
        project = self._sample_project()
        project.assets = []
        project.objectives = {
            "primary": [],
            "secondary": [],
            "briefing_text": "Hold the ridge.\nWait for the evac.",
        }
        listed = {
            "name": "aiv.zrd", "flags": 7, "info": {"Valid": {"comment": "c", "datetime": "d"}},
        }
        manifests = {}

        def unpack(source, folder, *, mech3ax_dir):
            self._stub_unpack_reader_zbd(source, folder, mech3ax_dir=mech3ax_dir)
            (folder / "manifest.json").write_text(json.dumps([listed]), encoding="utf-8")
            if source.resolve() == (self.install / "zbd/reader.zbd").resolve():
                (folder / "briefing.zrd.json").write_text(
                    json.dumps(make_briefing_document()), encoding="utf-8"
                )
            return folder

        def pack(source_dir, output_zbd, *, mech3ax_dir):
            manifest = json.loads((Path(source_dir) / "manifest.json").read_text(encoding="utf-8"))
            manifests[Path(output_zbd).name] = [entry["name"] for entry in manifest]
            return self._stub_pack_reader_zbd(source_dir, output_zbd, mech3ax_dir=mech3ax_dir)

        # The briefing's own rules have their tests; here only its way into the pack counts.
        with (
            mock.patch.object(formats, "unpack_reader_zbd", side_effect=unpack),
            mock.patch.object(formats, "pack_reader_zbd", side_effect=pack),
        ):
            self._prepare("c1")
            map_pack.build_mw3pack(
                project,
                self.output_dir / "briefing.mw3pack",
                game_root=self.install,
                mech3ax_dir=self.tools,
                cache_dir=self.cache,
            )
        # Only the world's own reader carries the record, and the manifest lists it;
        # the mission archives stay untouched copies of the install's files.
        self.assertEqual(manifests, {"reader.zbd": ["aiv.zrd", "map_briefing.zrd"]})
        self.assertEqual(set(self.packed_reader_payloads), {"reader.zbd"})
        document = self.packed_reader_payloads["reader.zbd"]["map_briefing.zrd.json"]
        self.assertEqual(len(document), 1)  # one record in the document
        self.assertEqual(document[0][0], map_briefing.SECTION_NAME)
        section = pairs(document[0][1])
        self.assertEqual(section["MAP"], ["c1m1"])
        self.assertEqual(section["BACKGROUND_TEXT"], [
            ["Hold the ridge.", 40, 40, 2],
            ["Wait for the evac.", 40, 58, 2],
        ])
        self.assertEqual(section["FONTS"][-1], [2, "Arial", 16, [255, 255, 255], 1])
        self.assertNotIn("SOUND", section)

    def test_spawn_and_nav_work_on_c4b_mission_4_without_instant_action(self) -> None:
        self._prepare("c4b")
        project = self._sample_project(pack_id="volcano-outpost", base="c4b")
        project.assets = [
            MapAsset("s1", "spawn", "Start", 10.0, 8.0, 20.0, yaw_deg=45.0, faction="player"),
            MapAsset("n1", "nav", "Alpha", 30.0, 1.0, -40.0),
        ]
        out_path = self.output_dir / "c4b-start-nav.mw3pack"
        map_pack.build_mw3pack(
            project,
            out_path,
            game_root=self.install,
            mech3ax_dir=self.tools,
            cache_dir=self.cache,
        )
        with zipfile.ZipFile(out_path) as archive:
            names = set(archive.namelist())
            self.assertIn("mod/zbd/volcano-outpost/readerm4.zbd", names)
            self.assertNotIn("mod/zbd/volcano-outpost/readeria1.zbd", names)
            self.assertNotIn("ia_world=", archive.read("mod/mod.txt").decode("utf-8"))
        payloads = self.packed_reader_payloads
        self.assertEqual(set(payloads), {"reader.zbd", "readerm4.zbd"})
        aiv = pairs(payloads["readerm4.zbd"]["aiv.zrd.json"][0])
        self.assertEqual(aiv["player"][1], [10.0, 6.0, 20.0])
        self.assertEqual(aiv["player"][2], 45.0)
        net = pairs(payloads["reader.zbd"]["waynet_4.zrd.json"][0])
        self.assertEqual(net["node_00"][1], [10.0, 6.0, 20.0])
        self.assertEqual(net["node_01"][4], ["Alpha"])
        self.assertNotIn("node_02", net)

    def test_spawn_outside_the_ground_is_refused(self) -> None:
        self._prepare("c1")
        project = self._sample_project()
        project.assets = [
            MapAsset("s1", "spawn", "Far Start", 500.0, 0.0, 500.0, faction="player")
        ]
        before = _folder_snapshot(self.output_dir)
        with self.assertRaisesRegex(map_scenery.SceneryError, "outside the ground"):
            map_pack.build_mw3pack(
                project,
                self.output_dir / "far-start.mw3pack",
                game_root=self.install,
                mech3ax_dir=self.tools,
                cache_dir=self.cache,
            )
        self.assertEqual(_folder_snapshot(self.output_dir), before)
        self.assertEqual(self.packed_reader_payloads, {})

    def test_refusals_leave_output_folder_byte_identical(self) -> None:
        self._prepare("c1")
        sentinel = self.output_dir / "existing-keep.txt"
        sentinel.write_bytes(b"keep this file untouched")
        before = _folder_snapshot(self.output_dir)

        def make_bad(mutator):
            project = self._sample_project()
            mutator(project)
            return project

        many_unmatched = {f"{900 + i}.0,0.0": 5.0 for i in range(12)}
        many_malformed = {f"bad_{i}": 5.0 for i in range(12)}

        export_err = map_world.MapExportError
        scenery_err = map_scenery.SceneryError
        refusal_cases = [
            ("uppercase id", make_bad(lambda p: setattr(p, "pack_id", "BadId")), export_err, "pack_id:"),
            ("overlong id", make_bad(lambda p: setattr(p, "pack_id", "a" * 33)), export_err, "pack_id:"),
            ("stock id c1", make_bad(lambda p: setattr(p, "pack_id", "c1")), export_err, "stock world"),
            ("stock id dev2", make_bad(lambda p: setattr(p, "pack_id", "dev2")), export_err, "stock world"),
            ("device name con", make_bad(lambda p: setattr(p, "pack_id", "con")), export_err, "device name"),
            ("device name com1", make_bad(lambda p: setattr(p, "pack_id", "com1")), export_err, "device name"),
            ("empty title", make_bad(lambda p: setattr(p, "pack_title", "   ")), export_err, "title:"),
            ("long title", make_bad(lambda p: setattr(p, "pack_title", "A" * 81)), export_err, "title:"),
            ("colon in title", make_bad(lambda p: setattr(p, "pack_title", "A: B")), export_err, "title:"),
            ("slash in title", make_bad(lambda p: setattr(p, "pack_title", "A/B")), export_err, "title:"),
            ("backslash in title", make_bad(lambda p: setattr(p, "pack_title", "A\\B")), export_err, "title:"),
            (
                "newline injection title",
                make_bad(lambda p: setattr(p, "pack_title", "Map\nworld=evil")),
                export_err,
                "title:",
            ),
            (
                "u0085 injection title",
                make_bad(lambda p: setattr(p, "pack_title", "Map\u0085world=evil")),
                export_err,
                "title:",
            ),
            (
                "u2028 injection title",
                make_bad(lambda p: setattr(p, "pack_title", "Map\u2028world=evil")),
                export_err,
                "title:",
            ),
            (
                "u2029 injection title",
                make_bad(lambda p: setattr(p, "pack_title", "Map\u2029world=evil")),
                export_err,
                "title:",
            ),
            (
                "newline injection author",
                make_bad(lambda p: setattr(p, "author", "Me\nworld=evil")),
                export_err,
                "author:",
            ),
            (
                "u0085 injection author",
                make_bad(lambda p: setattr(p, "author", "Me\u0085world=evil")),
                export_err,
                "author:",
            ),
            (
                "u2028 injection author",
                make_bad(lambda p: setattr(p, "author", "Me\u2028world=evil")),
                export_err,
                "author:",
            ),
            (
                "drive path in author",
                make_bad(lambda p: setattr(p, "author", "C:\\Users\\me")),
                export_err,
                "author:",
            ),
            ("leading zero version", make_bad(lambda p: setattr(p, "version", "01.0.0")), export_err, "version:"),
            ("two part version", make_bad(lambda p: setattr(p, "version", "1.0")), export_err, "version:"),
            (
                "too many digits version",
                make_bad(lambda p: setattr(p, "version", "123456.0.0")),
                export_err,
                "version:",
            ),
            ("base t1", make_bad(lambda p: setattr(p, "base_operation", "t1")), export_err, "base:"),
            ("base flat", make_bad(lambda p: setattr(p, "base_operation", "flat")), export_err, "base:"),
            (
                "weapon on a part that takes none",
                make_bad(
                    lambda p: setattr(
                        p,
                        "drop_config",
                        {"player_mech": "mech_thor", "weapons": {"left_leg": "MGUN"}},
                    )
                ),
                export_err,
                "drop_config.weapons: 'left_leg'",
            ),
            (
                "non-object drop_config",
                make_bad(lambda p: setattr(p, "drop_config", ["bad"])),
                export_err,
                "drop_config:",
            ),
            (
                "enemy spawn",
                make_bad(
                    lambda p: p.assets.append(MapAsset("s1", "spawn", "Foe Start", 0.0, 0.0, 0.0))
                ),
                export_err,
                "faction",
            ),
            (
                "two player spawns",
                make_bad(
                    lambda p: p.assets.extend(
                        [
                            MapAsset("s1", "spawn", "First", 0.0, 0.0, 0.0, faction="player"),
                            MapAsset("s2", "spawn", "Second", 1.0, 0.0, 1.0, faction="player"),
                        ]
                    )
                ),
                export_err,
                "one start position",
            ),
            (
                "eleven nav points",
                make_bad(
                    lambda p: p.assets.extend(
                        MapAsset(f"n{i}", "nav", f"P{i}", 0.0, 0.0, 0.0) for i in range(11)
                    )
                ),
                export_err,
                "room for 10",
            ),
            (
                "empty nav name",
                make_bad(lambda p: p.assets.append(MapAsset("n1", "nav", "   ", 0.0, 0.0, 0.0))),
                export_err,
                "1-32",
            ),
            (
                "MSG_ nav name",
                make_bad(
                    lambda p: p.assets.append(MapAsset("n1", "nav", "MSG_Hello", 0.0, 0.0, 0.0))
                ),
                export_err,
                "MSG_",
            ),
            (
                "non-ascii nav name",
                make_bad(lambda p: p.assets.append(MapAsset("n1", "nav", "Nö", 0.0, 0.0, 0.0))),
                export_err,
                "plain letters",
            ),
            (
                "unknown asset type",
                make_bad(lambda p: p.assets.append(MapAsset("u1", "mech_madcat", "Bad", 0.0, 0.0, 0.0))),
                export_err,
                "unsupported object type",
            ),
            (
                "object missing on this base",
                make_bad(lambda p: setattr(p, "base_operation", "c2")),
                export_err,
                "unsupported object type",
            ),
            (
                "nan coordinate",
                make_bad(lambda p: setattr(p.assets[0], "x", float("nan"))),
                export_err,
                "finite",
            ),
            (
                "inf yaw",
                make_bad(lambda p: setattr(p.assets[0], "yaw_deg", float("inf"))),
                export_err,
                "finite",
            ),
            (
                "out of area object",
                make_bad(lambda p: setattr(p.assets[0], "x", 999.0)),
                scenery_err,
                "outside the world area",
            ),
            (
                "object count exceeds the map limit",
                make_bad(
                    lambda p: p.assets.extend(
                        MapAsset(f"b{index}", "bunker", f"Extra Bunker {index}", 0.0, 0.0, 0.0)
                        for index in range(200)
                    )
                ),
                scenery_err,
                "Extra Bunker",
            ),
            (
                "unmatched terrain >10",
                make_bad(lambda p: setattr(p.terrain, "height_modifications", many_unmatched)),
                export_err,
                "12 total",
            ),
            (
                "malformed terrain >10",
                make_bad(lambda p: setattr(p.terrain, "height_modifications", many_malformed)),
                export_err,
                "12 total",
            ),
        ]

        out_path = self.output_dir / "refused.mw3pack"
        for label, project, exc_type, fragment in refusal_cases:
            with self.subTest(case=label):
                with self.assertRaises(exc_type) as caught:
                    map_pack.build_mw3pack(
                        project,
                        out_path,
                        game_root=self.install,
                        mech3ax_dir=self.tools,
                        cache_dir=self.cache,
                    )
                self.assertIn(fragment, str(caught.exception))
                self.assertEqual(_folder_snapshot(self.output_dir), before)

        # Output inside install, cache inside install, wrong suffix, directory output,
        # existing output without replace, and missing cache.
        for label, target_path, target_cache, exc_type, fragment in (
            (
                "out inside install",
                self.install / "evil.mw3pack",
                self.cache,
                export_err,
                "outside the game install",
            ),
            (
                "cache inside install",
                out_path,
                self.install / "cache",
                export_err,
                "outside the game install",
            ),
            ("wrong suffix", self.output_dir / "bad.zip", self.cache, export_err, ".mw3pack"),
            (
                "missing cache",
                out_path,
                self.root / "empty-cache",
                map_cache.CacheError,
                "run map-prepare",
            ),
        ):
            with self.subTest(case=label):
                with self.assertRaises(exc_type) as caught:
                    map_pack.build_mw3pack(
                        self._sample_project(),
                        target_path,
                        game_root=self.install,
                        mech3ax_dir=self.tools,
                        cache_dir=target_cache,
                    )
                self.assertIn(fragment, str(caught.exception))
                self.assertEqual(_folder_snapshot(self.output_dir), before)

        dir_out = self.output_dir / "dir.mw3pack"
        dir_out.mkdir()
        with self.assertRaisesRegex(map_world.MapExportError, "directory"):
            map_pack.build_mw3pack(
                self._sample_project(),
                dir_out,
                game_root=self.install,
                mech3ax_dir=self.tools,
                cache_dir=self.cache,
            )
        dir_out.rmdir()
        self.assertEqual(_folder_snapshot(self.output_dir), before)

        existing = self.output_dir / "taken.mw3pack"
        existing.write_bytes(b"original pack bytes")
        snapshot_with_existing = _folder_snapshot(self.output_dir)
        with self.assertRaisesRegex(map_world.MapExportError, "already exists"):
            map_pack.build_mw3pack(
                self._sample_project(),
                existing,
                game_root=self.install,
                mech3ax_dir=self.tools,
                cache_dir=self.cache,
                replace=False,
            )
        self.assertEqual(_folder_snapshot(self.output_dir), snapshot_with_existing)

    def test_script_validation_refuses_missing_duplicate_and_early_quit(self) -> None:
        bad_scripts = [
            ("missing set DB", ["source support\\compile.gw", "source support\\%DB%.gw", "Quit"]),
            (
                "duplicate set DB",
                ["set DB c1", "set DB c1", "source support\\compile.gw", "source support\\%DB%.gw"],
            ),
            (
                "missing compile.gw",
                ["set DB c1", "source support\\%DB%.gw", "Quit"],
            ),
            (
                "missing %DB%.gw",
                ["set DB c1", "source support\\compile.gw", "Quit"],
            ),
            (
                "Quit before GameZReadZBDFile",
                [
                    "set DB c1",
                    "source support\\compile.gw",
                    "Quit",
                    "GameZReadZBDFile %GAMEZ%",
                    "source support\\%DB%.gw",
                ],
            ),
        ]
        for label, lines in bad_scripts:
            with self.subTest(case=label):
                with self.assertRaisesRegex(map_world.MapExportError, "^script: "):
                    map_world.generate_world_script([{"name": "c1.gs", "lines": lines}], "c1", "my-map")

    def test_replace_failure_at_every_stage_preserves_old_pack(self) -> None:
        self._prepare("c1")
        out_path = self.output_dir / "replaceable.mw3pack"
        out_path.write_bytes(b"previous working pack")

        # 1. GameZ packing failure
        with mock.patch.object(formats, "pack_gamez_zbd", side_effect=RuntimeError("pack boom")):
            with self.assertRaisesRegex(map_world.MapExportError, "gamez:"):
                map_pack.build_mw3pack(
                    self._sample_project(),
                    out_path,
                    game_root=self.install,
                    mech3ax_dir=self.tools,
                    cache_dir=self.cache,
                    replace=True,
                )
        self.assertEqual(out_path.read_bytes(), b"previous working pack")

        # 2. Install archive changed between step (3) and step (6)
        original_pack_gamez = self._stub_pack_gamez_zbd

        def mutate_install_mid_export(source_dir, output_zbd, *, mech3ax_dir):
            result = original_pack_gamez(source_dir, output_zbd, mech3ax_dir=mech3ax_dir)
            (self.install / "zbd/c1/reader.zbd").write_bytes(b"changed mid export")
            return result

        with mock.patch.object(formats, "pack_gamez_zbd", side_effect=mutate_install_mid_export):
            with self.assertRaisesRegex(map_world.MapExportError, "changed during export"):
                map_pack.build_mw3pack(
                    self._sample_project(),
                    out_path,
                    game_root=self.install,
                    mech3ax_dir=self.tools,
                    cache_dir=self.cache,
                    replace=True,
                )
        self.assertEqual(out_path.read_bytes(), b"previous working pack")
        # Restore install & cache for remaining checks.
        self._write_source("c1/reader.zbd")
        self._prepare("c1")

        # 3. pack_builder.build_pack failure
        with mock.patch.object(
            map_world.pack_builder, "build_pack", side_effect=map_world.pack_builder.UnsafeSourceError("bad")
        ):
            with self.assertRaisesRegex(map_world.MapExportError, "pack:"):
                map_pack.build_mw3pack(
                    self._sample_project(),
                    out_path,
                    game_root=self.install,
                    mech3ax_dir=self.tools,
                    cache_dir=self.cache,
                    replace=True,
                )
        self.assertEqual(out_path.read_bytes(), b"previous working pack")

        # 4. os.replace failure
        with mock.patch.object(map_world.os, "replace", side_effect=OSError("replace failed")):
            with self.assertRaisesRegex(map_world.MapExportError, "Could not publish"):
                map_pack.build_mw3pack(
                    self._sample_project(),
                    out_path,
                    game_root=self.install,
                    mech3ax_dir=self.tools,
                    cache_dir=self.cache,
                    replace=True,
                )
        self.assertEqual(out_path.read_bytes(), b"previous working pack")

        # Only the archive is written below the output. The deep folders of the pack would pass
        # Windows' limit of 260 characters there, when the project's own path is long.
        with mock.patch.object(
            map_world.pack_builder, "build_pack", side_effect=map_world.pack_builder.UnsafeSourceError("bad")
        ) as build_pack:
            with self.assertRaises(map_world.MapExportError):
                map_pack.build_mw3pack(
                    self._sample_project(),
                    out_path,
                    game_root=self.install,
                    mech3ax_dir=self.tools,
                    cache_dir=self.cache,
                    replace=True,
                )
        source, built = build_pack.call_args.args
        working = build_pack.call_args.kwargs["temporary_dir"]
        self.assertTrue(Path(built).is_relative_to(self.output_dir))
        for folder in (source, working):
            self.assertFalse(Path(folder).is_relative_to(self.output_dir))
            self.assertFalse(Path(folder).exists())

        # No temporary staging folders left beside out_path (only lock file + old pack).
        leftover_temps = [
            p for p in self.output_dir.iterdir() if p.name.startswith(map_world.TEMP_EXPORT_PREFIX)
        ]
        self.assertEqual(leftover_temps, [])

        # Finally, replace=True succeeds cleanly.
        map_pack.build_mw3pack(
            self._sample_project(),
            out_path,
            game_root=self.install,
            mech3ax_dir=self.tools,
            cache_dir=self.cache,
            replace=True,
        )
        self.assertTrue(zipfile.is_zipfile(out_path))

    def test_file_that_appears_during_export_is_not_overwritten(self) -> None:
        self._prepare("c1")
        out_path = self.output_dir / "late.mw3pack"

        # The early "already exists" check has passed by the time the GameZ file is packed, so
        # only the final publish step can protect a file another program saves here meanwhile.
        def save_other_file_mid_export(source_dir, output_zbd, *, mech3ax_dir):
            result = self._stub_pack_gamez_zbd(source_dir, output_zbd, mech3ax_dir=mech3ax_dir)
            out_path.write_bytes(b"saved by another program")
            return result

        with mock.patch.object(
            formats, "pack_gamez_zbd", side_effect=save_other_file_mid_export
        ):
            with self.assertRaisesRegex(map_world.MapExportError, "already exists"):
                map_pack.build_mw3pack(
                    self._sample_project(),
                    out_path,
                    game_root=self.install,
                    mech3ax_dir=self.tools,
                    cache_dir=self.cache,
                )
        self.assertEqual(out_path.read_bytes(), b"saved by another program")

    def test_same_cache_and_output_folder_and_busy_lock_refusal(self) -> None:
        self._prepare("c1")
        # Same folder for cache and output takes the one lock once and succeeds.
        shared_out = self.cache / "shared.mw3pack"
        map_pack.build_mw3pack(
            self._sample_project(pack_id="shared-folder-map"),
            shared_out,
            game_root=self.install,
            mech3ax_dir=self.tools,
            cache_dir=self.cache,
        )
        self.assertTrue(shared_out.is_file())

        # Hold the output folder lock from a child process; export must refuse with busy.
        holder = subprocess.Popen(
            [sys.executable, "-I", "-c", LOCK_SCRIPT, str(MOD_TOOLS_DIR), str(self.output_dir)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        try:
            self.assertEqual(holder.stdout.readline().strip(), "ready")
            holder.stdin.write("start\n")
            holder.stdin.flush()
            self.assertEqual(holder.stdout.readline().strip(), "held")
            with self.assertRaisesRegex(map_cache.CacheError, "^busy: "):
                map_pack.build_mw3pack(
                    self._sample_project(),
                    self.output_dir / "blocked.mw3pack",
                    game_root=self.install,
                    mech3ax_dir=self.tools,
                    cache_dir=self.cache,
                )
            self.assertFalse((self.output_dir / "blocked.mw3pack").exists())
        finally:
            if holder.poll() is None:
                holder.kill()
            holder.communicate(timeout=10)

    def test_committed_two_map_fixtures_load_and_differ(self) -> None:
        fixture_a = REPO_ROOT / "tests/fixtures/map-pack/c1-two-map-a/project.json"
        fixture_b = REPO_ROOT / "tests/fixtures/map-pack/c1-two-map-b/project.json"
        project_a = MapPackProject.from_dict(json.loads(fixture_a.read_text(encoding="utf-8")))
        project_b = MapPackProject.from_dict(json.loads(fixture_b.read_text(encoding="utf-8")))
        self.assertEqual(project_a.pack_id, "c1-two-map-a")
        self.assertEqual(project_b.pack_id, "c1-two-map-b")
        self.assertEqual(project_a.drop_config, {})
        self.assertEqual(project_b.drop_config, {})
        self.assertNotEqual(
            {(a.asset_type, a.x, a.z) for a in project_a.assets},
            {(a.asset_type, a.x, a.z) for a in project_b.assets},
        )
        self.assertNotEqual(
            project_a.terrain.height_modifications, project_b.terrain.height_modifications
        )


@unittest.skipUnless(
    os.environ.get("MW3_MAP_PACK_INSTALL") and os.environ.get("MW3_MAP_PACK_MECH3AX"),
    "Set MW3_MAP_PACK_INSTALL and MW3_MAP_PACK_MECH3AX for local stock verification.",
)
class StockMapWorldBuilderTests(unittest.TestCase):
    def _pick_editable_terrain_vertex(
        self, nodes: list[dict], models: list[dict]
    ) -> tuple[float, float, float]:
        model_users: dict[int, list[int]] = {}
        unsafe_points: list[tuple[float, float]] = []
        for index, node in enumerate(nodes):
            model_index = node.get("model_index", -1)
            if isinstance(model_index, int) and 0 <= model_index < len(models):
                model_users.setdefault(model_index, []).append(index)
        for index, node in enumerate(nodes):
            if not node.get("flags", {}).get("terrain"):
                continue
            model_index = node.get("model_index", -1)
            if not (isinstance(model_index, int) and 0 <= model_index < len(models)):
                continue
            transform = map_scenery._extract_node_transform(node)
            is_unsafe = (
                len(model_users.get(model_index, ())) != 1
                or transform is None
                or not transform.is_translation_only
            )
            if is_unsafe:
                for vertex in models[model_index].get("vertices", []):
                    vx, vy, vz = float(vertex["x"]), float(vertex["y"]), float(vertex["z"])
                    if transform is None:
                        unsafe_points.append((vx, vz))
                    elif transform.is_translation_only:
                        unsafe_points.append((vx + transform.tx, vz + transform.tz))
                    else:
                        unsafe_points.extend(
                            map_scenery._rotated_xz_candidates(vx, vy, vz, transform)
                        )

        for index, node in enumerate(nodes):
            if not node.get("flags", {}).get("terrain"):
                continue
            model_index = node.get("model_index", -1)
            if not (isinstance(model_index, int) and 0 <= model_index < len(models)):
                continue
            if len(model_users.get(model_index, ())) != 1:
                continue
            transform = map_scenery._extract_node_transform(node)
            if transform is None or not transform.is_translation_only:
                continue
            for vertex in models[model_index].get("vertices", []):
                wx = float(vertex["x"]) + transform.tx
                wy = float(vertex["y"]) + transform.ty
                wz = float(vertex["z"]) + transform.tz
                if all(abs(wx - ux) > 0.2 or abs(wz - uz) > 0.2 for ux, uz in unsafe_points):
                    return wx, wy, wz
        self.fail("Could not find an editable terrain vertex in base GameZ")

    def _bent_terrain_polygons(self, nodes: list[dict], models: list[dict]) -> list[str]:
        bent = []
        for node in nodes:
            model_index = node.get("model_index", -1)
            if not node.get("flags", {}).get("terrain") or not 0 <= model_index < len(models):
                continue
            vertices = models[model_index]["vertices"]
            for number, polygon in enumerate(models[model_index]["polygons"]):
                corners = [vertices[index] for index in polygon["vertex_indices"]]
                points = [(corner["x"], corner["y"], corner["z"]) for corner in corners]
                # The stored heights are 32-bit floats, so allow a little more than the builder.
                if map_scenery._polygon_is_bent(points, tolerance=0.005):
                    bent.append(f"{node['name']} polygon {number}")
        return bent

    def test_build_two_c1_fixtures_and_all_other_bases(self) -> None:
        install = Path(os.environ["MW3_MAP_PACK_INSTALL"])
        converters = Path(os.environ["MW3_MAP_PACK_MECH3AX"])
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            cache = root / "cache"
            out_dir = root / "out"
            out_dir.mkdir()

            map_cache.prepare_map_caches(
                "c1", game_root=install, mech3ax_dir=converters, cache_dir=cache
            )
            for name in ("c1-two-map-a", "c1-two-map-b"):
                with self.subTest(fixture=name):
                    fixture_path = REPO_ROOT / f"tests/fixtures/map-pack/{name}/project.json"
                    project = MapPackProject.from_dict(
                        json.loads(fixture_path.read_text(encoding="utf-8"))
                    )
                    archive_path = out_dir / f"{name}.mw3pack"
                    map_pack.build_mw3pack(
                        project,
                        archive_path,
                        game_root=install,
                        mech3ax_dir=converters,
                        cache_dir=cache,
                    )

                    extracted = root / f"extracted-{name}"
                    with zipfile.ZipFile(archive_path) as archive:
                        archive.extractall(extracted)
                    self.assertEqual(check_pack.check_pack(extracted), [])

                    unpacked_gamez = root / f"gamez-{name}"
                    formats.unpack_gamez_zbd(
                        extracted / f"mod/zbd/{name}/gamez.zbd",
                        unpacked_gamez,
                        mech3ax_dir=converters,
                    )
                    nodes = json.loads((unpacked_gamez / "nodes.json").read_text(encoding="utf-8"))
                    models = json.loads((unpacked_gamez / "models.json").read_text(encoding="utf-8"))
                    grid = map_scenery._WorldGrid(nodes, "verify")

                    # Ours (#1363): find only appended roots, leaving the original scenery intact.
                    original_generation = map_cache.current_generation(cache, "c1_gamez")
                    original_nodes = json.loads(
                        (original_generation / "nodes.json").read_text(encoding="utf-8")
                    )
                    used_indices: set[int] = set()
                    for asset in project.assets:
                        if asset.asset_type.startswith("trig_"):
                            continue
                        slot_index = next(
                            index for index in range(len(original_nodes), len(nodes))
                            if index not in used_indices
                            and nodes[index]["parent_indices"] == [0]
                            and re.fullmatch(
                                re.escape(map_scenery.OBJECT_TEMPLATES["c1"][asset.asset_type])
                                + r"[0-9]+", nodes[index]["name"]
                            )
                        )
                        used_indices.add(slot_index)
                        node = nodes[slot_index]
                        rts = node["data"]["Object3d"]["transform"]["RotateTranslateScale"]
                        self.assertAlmostEqual(rts["translate"]["x"], asset.x, places=2)
                        self.assertAlmostEqual(rts["translate"]["y"], asset.y, places=2)
                        self.assertAlmostEqual(rts["translate"]["z"], asset.z, places=2)
                        self.assertAlmostEqual(
                            rts["rotate"]["y"], math.radians(asset.yaw_deg), places=3
                        )
                        expected_row, expected_col = grid.cell_for_position(
                            asset.x, asset.z, asset.name
                        )
                        self.assertEqual(
                            node["area_partition"], {"x": expected_col, "z": expected_row}
                        )
                        memberships = [
                            (r, c)
                            for r, row in enumerate(grid.partitions)
                            for c, cell in enumerate(row)
                            if slot_index in cell["node_indices"]
                        ]
                        self.assertEqual(memberships, [(expected_row, expected_col)])

                    # The first game run of these fixtures had holes in the ground: bent polygons,
                    # which the engine hides or draws whole.
                    self.assertEqual(self._bent_terrain_polygons(nodes, models), [])

                    for key, expected_y in project.terrain.height_modifications.items():
                        req_x, req_z = (float(part) for part in key.split(","))
                        matched = 0
                        for node in nodes:
                            if not node.get("flags", {}).get("terrain"):
                                continue
                            mi = node.get("model_index", -1)
                            if mi < 0:
                                continue
                            transform = map_scenery._extract_node_transform(node)
                            if transform is None or not transform.is_translation_only:
                                continue
                            for vertex in models[mi].get("vertices", []):
                                wx = float(vertex["x"]) + transform.tx
                                wz = float(vertex["z"]) + transform.tz
                                if abs(wx - req_x) <= 0.1 + 1e-6 and abs(wz - req_z) <= 0.1 + 1e-6:
                                    wy = float(vertex["y"]) + transform.ty
                                    self.assertAlmostEqual(wy, expected_y, places=2)
                                    matched += 1
                        self.assertGreater(matched, 0, key)

            for base in ("c2", "c3", "c4", "c4b"):
                with self.subTest(base=base):
                    prepared = map_cache.prepare_map_caches(
                        base, game_root=install, mech3ax_dir=converters, cache_dir=cache
                    )
                    gamez_dir = prepared[f"{base}_gamez"]
                    base_nodes = json.loads((gamez_dir / "nodes.json").read_text(encoding="utf-8"))
                    base_models = json.loads((gamez_dir / "models.json").read_text(encoding="utf-8"))
                    vx, vy, vz = self._pick_editable_terrain_vertex(base_nodes, base_models)
                    target_y = vy + 5.0

                    pack_id = f"optin-{base}-terrain"
                    project = MapPackProject(
                        pack_id=pack_id,
                        pack_title=f"Optin {base.upper()} Terrain",
                        author="Core Critical test fixture",
                        version="1.0.0",
                        description="Core Critical opt-in terrain verification.",
                        base_operation=base,
                        terrain=TerrainConfig(height_modifications={f"{vx:.2f},{vz:.2f}": target_y}),
                        drop_config={},
                        assets=[],
                    )
                    archive_path = out_dir / f"{pack_id}.mw3pack"
                    map_pack.build_mw3pack(
                        project,
                        archive_path,
                        game_root=install,
                        mech3ax_dir=converters,
                        cache_dir=cache,
                    )

                    extracted = root / f"extracted-{base}"
                    with zipfile.ZipFile(archive_path) as archive:
                        archive.extractall(extracted)
                    self.assertEqual(check_pack.check_pack(extracted), [])

                    manifest = json.loads((extracted / "pack.json").read_text(encoding="utf-8"))
                    expected_mission = f"{pack_id}/{map_cache.BASE_WORLDS[base].mission_number}"
                    self.assertEqual(manifest["provides"]["missions"], [expected_mission])
                    if base == "c4b":
                        self.assertNotIn("maps", manifest["provides"])
                    else:
                        self.assertIn("maps", manifest["provides"])

                    unpacked_gamez = root / f"gamez-{base}"
                    formats.unpack_gamez_zbd(
                        extracted / f"mod/zbd/{pack_id}/gamez.zbd",
                        unpacked_gamez,
                        mech3ax_dir=converters,
                    )
                    nodes = json.loads((unpacked_gamez / "nodes.json").read_text(encoding="utf-8"))
                    models = json.loads((unpacked_gamez / "models.json").read_text(encoding="utf-8"))
                    matched = 0
                    for node in nodes:
                        if not node.get("flags", {}).get("terrain"):
                            continue
                        mi = node.get("model_index", -1)
                        if mi < 0:
                            continue
                        transform = map_scenery._extract_node_transform(node)
                        if transform is None or not transform.is_translation_only:
                            continue
                        for vertex in models[mi].get("vertices", []):
                            wx = float(vertex["x"]) + transform.tx
                            wz = float(vertex["z"]) + transform.tz
                            if abs(wx - vx) <= 0.1 + 1e-6 and abs(wz - vz) <= 0.1 + 1e-6:
                                self.assertAlmostEqual(
                                    float(vertex["y"]) + transform.ty, target_y, places=2
                                )
                                matched += 1
                    self.assertGreater(matched, 0)


if __name__ == "__main__":
    unittest.main()
