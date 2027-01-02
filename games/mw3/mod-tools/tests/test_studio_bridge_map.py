"""Asset-free tests for map-prepare and map-extract-assets in studio_bridge.py."""

from __future__ import annotations

import contextlib
import io
import json
import math
import os
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
BRIDGE_SCRIPT = MOD_TOOLS_DIR / "studio_bridge.py"

for _import_dir in (str(MOD_TOOLS_DIR), str(TESTS_DIR)):
    if _import_dir not in sys.path:
        sys.path.insert(0, _import_dir)

import studio_bridge  # noqa: E402
from editor.core import (  # noqa: E402
    extract_assets_3d,
    formats,
    map_assets,
    map_cache,
    map_loadout,
    map_scenery,
)
from test_map_loadout import MADCAT_BODY, WEAPONS_DOCUMENT, write_cache  # noqa: E402
from test_map_pack_cache import LOCK_SCRIPT, authored_maps  # noqa: E402


def _run_bridge_script(
    script: Path, *arguments: str, env: dict[str, str] | None = None, isolated: bool = True
) -> tuple[int, dict, str]:
    command = [sys.executable, "-B"]
    if isolated:
        command.append("-I")
    command.extend([str(script), *arguments])
    completed = subprocess.run(
        command,
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=60,
        check=False,
        env=env,
    )
    lines = [line for line in completed.stdout.splitlines() if line.strip()]
    if len(lines) != 1:
        raise AssertionError(
            f"Expected one JSON line on stdout, got {len(lines)}: "
            f"stdout={completed.stdout!r}, stderr={completed.stderr!r}"
        )
    payload = json.loads(lines[0])
    if not isinstance(payload, dict):
        raise AssertionError(f"Expected JSON object on stdout, got {type(payload).__name__}")
    return completed.returncode, payload, completed.stderr


class StudioBridgeMapCliTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "install"
        self.tools = self.root / "tools"
        self.cache = self.root / "cache"
        self.install.mkdir()
        self.tools.mkdir()
        (self.tools / "unzbd.exe").write_bytes(b"authored converter placeholder")

    def _base_args(
        self,
        command: str,
        *,
        base: str = "c1",
        game_root: Path | None = None,
        mech3ax_dir: Path | None = None,
        cache_dir: Path | None = None,
    ) -> list[str]:
        return [
            command,
            "--base",
            base,
            "--game-root",
            str(self.install if game_root is None else game_root),
            "--mech3ax-dir",
            str(self.tools if mech3ax_dir is None else mech3ax_dir),
            "--cache-dir",
            str(self.cache if cache_dir is None else cache_dir),
        ]

    def test_cli_failure_cases_emit_one_json_object_and_exit_one(self) -> None:
        # Prepare a partial install (zbd exists, but base archives are missing).
        (self.install / "zbd" / "c1").mkdir(parents=True)
        missing_install = self.root / "absent-install"
        empty_tools = self.root / "empty-tools"
        empty_tools.mkdir()

        for command in ("map-prepare", "map-extract-assets"):
            # Missing required arguments.
            for omit in ("--base", "--game-root", "--mech3ax-dir", "--cache-dir"):
                args = self._base_args(command)
                idx = args.index(omit)
                trimmed = args[:idx] + args[idx + 2 :]
                with self.subTest(command=command, omitted=omit):
                    code, payload, stderr = _run_bridge_script(BRIDGE_SCRIPT, *trimmed)
                    self.assertEqual(code, 1)
                    self.assertNotIn("Traceback", stderr)
                    self.assertEqual(set(payload), {"ok", "context", "message"})
                    self.assertFalse(payload["ok"])
                    self.assertEqual(payload["context"], "arguments")

            cases = [
                ("unknown base", self._base_args(command, base="c99"), "base"),
                ("t1 refused", self._base_args(command, base="t1"), "base"),
                ("missing install", self._base_args(command, game_root=missing_install), "install"),
                ("missing base archive", self._base_args(command), "install"),
                ("missing mech3ax", self._base_args(command, mech3ax_dir=empty_tools), "converter"),
                (
                    "cache inside install",
                    self._base_args(command, cache_dir=self.install / "cache"),
                    "cache",
                ),
            ]
            for label, args, expected_context in cases:
                with self.subTest(command=command, case=label):
                    code, payload, stderr = _run_bridge_script(BRIDGE_SCRIPT, *args)
                    self.assertEqual(code, 1)
                    self.assertNotIn("Traceback", stderr)
                    self.assertEqual(set(payload), {"ok", "context", "message"})
                    self.assertFalse(payload["ok"])
                    self.assertEqual(payload["context"], expected_context)

    def test_busy_cache_returns_busy_error_object(self) -> None:
        self.cache.mkdir(parents=True, exist_ok=True)
        holder = subprocess.Popen(
            [sys.executable, "-I", "-c", LOCK_SCRIPT, str(MOD_TOOLS_DIR), str(self.cache)],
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

            for command in ("map-prepare", "map-extract-assets"):
                with self.subTest(command=command):
                    code, payload, stderr = _run_bridge_script(
                        BRIDGE_SCRIPT, *self._base_args(command)
                    )
                    self.assertEqual(code, 1)
                    self.assertNotIn("Traceback", stderr)
                    self.assertEqual(set(payload), {"ok", "context", "message"})
                    self.assertFalse(payload["ok"])
                    self.assertEqual(payload["context"], "busy")
        finally:
            if holder.poll() is None:
                holder.kill()
            holder.communicate(timeout=10)

    def test_missing_sibling_module_gives_bridge_failure_object(self) -> None:
        alone_dir = self.root / "bridge-alone"
        alone_dir.mkdir()
        bridge_copy = alone_dir / "studio_bridge.py"
        bridge_copy.write_text(BRIDGE_SCRIPT.read_text(encoding="utf-8"), encoding="utf-8")
        search_env = dict(os.environ, PYTHONPATH=str(MOD_TOOLS_DIR))

        for command in ("map-prepare", "map-extract-assets"):
            args = self._base_args(command)
            for mode, isolated, env in (
                ("isolated", True, None),
                ("pythonpath", False, search_env),
            ):
                with self.subTest(command=command, mode=mode):
                    code, payload, stderr = _run_bridge_script(
                        bridge_copy, *args, env=env, isolated=isolated
                    )
                    self.assertEqual(code, 1)
                    self.assertNotIn("Traceback", stderr)
                    self.assertEqual(set(payload), {"ok", "context", "message"})
                    self.assertFalse(payload["ok"])
                    self.assertEqual(payload["context"], "bridge")
                    self.assertIn("studio_bridge_map", payload["message"])


class StudioBridgeMapInProcessTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.install = self.root / "install"
        self.tools = self.root / "tools"
        self.cache = self.root / "cache"
        self.tools.mkdir()
        (self.tools / "unzbd.exe").write_bytes(b"authored converter")
        for relative in ("reader.zbd", "interp.zbd", "rimage.zbd"):
            self._source(relative)
        for base, definition in map_cache.BASE_WORLDS.items():
            for relative in (
                "gamez.zbd",
                "anim.zbd",
                "reader.zbd",
                f"readerm{definition.mission_number}.zbd",
                "rtexture.zbd",
            ):
                self._source(f"{base}/{relative}")
            if definition.has_instant_action:
                self._source(f"{base}/readeria1.zbd")

    def _source(self, relative: str) -> Path:
        path = self.install / "zbd" / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(f"authored {relative}".encode("ascii"))
        return path

    def _run_main(self, arguments: list[str]) -> tuple[int, dict]:
        stdout = io.StringIO()
        stderr = io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            code = studio_bridge.main(arguments)
        self.assertEqual(stderr.getvalue(), "")
        payload = json.loads(stdout.getvalue())
        self.assertIsInstance(payload, dict)
        return code, payload

    def _sample_gamez(self) -> tuple[list[dict], list[dict], list[dict], list[dict]]:
        # Model 0: terrain with a 5-gon (using texture 0) and a triangle (using missing texture 1).
        terrain_model = {
            "vertices": [
                {"x": 0.0, "y": 1.0, "z": 0.0},
                {"x": 10.0, "y": 1.0, "z": 0.0},
                {"x": 10.0, "y": 1.0, "z": 10.0},
                {"x": 5.0, "y": 2.0, "z": 15.0},
                {"x": 0.0, "y": 1.0, "z": 10.0},
            ],
            "polygons": [
                {
                    "vertex_indices": [0, 1, 2, 3, 4],
                    "flags": {"tri_strip": False},
                    "materials": [
                        {
                            "material_index": 0,
                            "uv_coords": [{"u": 0.5 * corner, "v": 1.0} for corner in range(5)],
                        }
                    ],
                },
                {
                    "vertex_indices": [0, 2, 4],
                    "flags": {"tri_strip": False},
                    "materials": [{"material_index": 1}],
                },
            ],
        }
        # Model 1: object mesh with a 5-gon to verify split_ngons=True is active.
        object_model = {
            "vertices": [
                {"x": 0.0, "y": 0.0, "z": 0.0},
                {"x": 2.0, "y": 0.0, "z": 0.0},
                {"x": 3.0, "y": 2.0, "z": 0.0},
                {"x": 1.0, "y": 4.0, "z": 0.0},
                {"x": 0.0, "y": 2.0, "z": 0.0},
            ],
            "polygons": [
                {"vertex_indices": [0, 1, 2, 3, 4], "flags": {"tri_strip": False}},
            ],
        }
        nodes = [
            {
                "name": "World",
                "flags": {"active": True},
                "model_index": -1,
                "child_indices": [1, 2],
                "data": {
                    "World": {"area": {"left": -100, "right": 200, "top": 300, "bottom": -400}}
                },
            },
            {
                "name": "g0",
                "flags": {"active": True, "terrain": True},
                "model_index": 0,
                "child_indices": [],
                "data": {"Object3d": {"transform": "Initial"}},
            },
            {
                "name": "rbunk01",
                "zone_id": 1,
                "parent_indices": [0],
                "flags": {"active": True, "terrain": False},
                "model_index": 1,
                "child_indices": [],
                "data": {
                    "Object3d": {
                        "transform": {
                            "RotateTranslateScale": {
                                "translate": {"x": 10.0, "y": 5.0, "z": 20.0},
                                "rotate": {"x": 0.0, "y": 0.0, "z": 0.0},
                                "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
                            }
                        }
                    }
                },
            },
        ]
        materials = [
            {"Textured": {"texture_index": 0}},
            {"Textured": {"texture_index": 1}},
        ]
        textures = [
            {"name": "txground01.bmp"},
            {"name": "txabsent02.bmp"},
        ]
        return nodes, [terrain_model, object_model], materials, textures

    def test_map_prepare_and_extract_assets_capture_noise_and_invalidate(self) -> None:
        nodes, models, materials, textures = self._sample_gamez()
        texture_calls = 0

        def noisy_unpack_reader(source, folder, *, mech3ax_dir):
            print("noisy reader converter stdout")
            print("noisy reader converter stderr", file=sys.stderr)
            folder.mkdir(parents=True, exist_ok=True)
            (folder / "data.json").write_text("[]", encoding="utf-8")
            if source.resolve() == (self.install / "zbd/reader.zbd").resolve():
                (folder / "maps.zrd.json").write_text(json.dumps(authored_maps()), encoding="utf-8")
            return folder

        def noisy_unpack_gamez(source, folder, *, mech3ax_dir):
            print("noisy gamez converter stdout")
            folder.mkdir(parents=True, exist_ok=True)
            (folder / "nodes.json").write_text(json.dumps(nodes), encoding="utf-8")
            (folder / "models.json").write_text(json.dumps(models), encoding="utf-8")
            (folder / "materials.json").write_text(json.dumps(materials), encoding="utf-8")
            (folder / "textures.json").write_text(json.dumps(textures), encoding="utf-8")
            return folder

        def noisy_unpack_interp(source, output, *, mech3ax_dir):
            print("noisy interp stdout")
            output.parent.mkdir(parents=True, exist_ok=True)
            output.write_text('[{"name":"c1.gs","lines":["Quit"]}]', encoding="utf-8")
            return output

        # Ours (#1363): the preview reads template eligibility from prepared animation data.
        def noisy_unpack_anim(source, folder, *, mech3ax_dir):
            print("noisy anim converter stdout")
            folder.mkdir(parents=True, exist_ok=True)
            (folder / "metadata.json").write_text(
                '{"anim_def_names": [], "script_names": []}', encoding="utf-8"
            )
            return folder

        def noisy_single_texture(source, bitmap, output, *, mech3ax_dir):
            print("noisy recon stdout")
            output.write_bytes(b"authored recon")
            return True

        def noisy_texture_converter(command, **kwargs):
            nonlocal texture_calls
            texture_calls += 1
            print("noisy textures converter stdout")
            print("noisy textures converter stderr", file=sys.stderr)
            with zipfile.ZipFile(Path(command[-1]), "w") as archive:
                archive.writestr("txground01.png", b"PNG-GROUND")
            return subprocess.CompletedProcess(command, 0, "converter stdout noise", "converter err")

        templates = {"c1": {"bunker": "rbunk"}}
        with (
            mock.patch.object(formats, "unpack_reader_zbd", side_effect=noisy_unpack_reader),
            mock.patch.object(formats, "unpack_gamez_zbd", side_effect=noisy_unpack_gamez),
            mock.patch.object(formats, "unpack_anim_zbd", side_effect=noisy_unpack_anim),
            mock.patch.object(formats, "unpack_interp_zbd", side_effect=noisy_unpack_interp),
            mock.patch.object(formats, "extract_single_texture", side_effect=noisy_single_texture),
            mock.patch.object(formats.subprocess, "run", side_effect=noisy_texture_converter),
            mock.patch.object(map_scenery, "OBJECT_TEMPLATES", templates),
        ):
            # 1. map-prepare for c1 and c4b
            for base in ("c1", "c4b"):
                code, payload = self._run_main(
                    [
                        "map-prepare",
                        "--base",
                        base,
                        "--game-root",
                        str(self.install),
                        "--mech3ax-dir",
                        str(self.tools),
                        "--cache-dir",
                        str(self.cache),
                    ]
                )
                self.assertEqual(code, 0, payload)
                self.assertEqual(set(payload), {"ok", "base", "caches"})
                self.assertTrue(payload["ok"])
                self.assertEqual(payload["base"], base)
                for folder in payload["caches"].values():
                    self.assertTrue(Path(folder).is_absolute())
                    self.assertTrue(Path(folder).is_dir())

            # 2. map-extract-assets for c1
            code, payload = self._run_main(
                [
                    "map-extract-assets",
                    "--base",
                    "c1",
                    "--game-root",
                    str(self.install),
                    "--mech3ax-dir",
                    str(self.tools),
                    "--cache-dir",
                    str(self.cache),
                ]
            )
            self.assertEqual(code, 0, payload)
            self.assertEqual(
                set(payload),
                {
                    "ok",
                    "base",
                    "folder",
                    "terrain",
                    "objects",
                    "scenery",
                    "textures",
                    "missing_textures",
                },
            )
            self.assertTrue(payload["ok"])
            self.assertEqual(payload["base"], "c1")
            for key in ("folder", "terrain", "objects", "scenery", "textures"):
                self.assertTrue(Path(payload[key]).is_absolute())
            self.assertEqual(payload["missing_textures"], ["txabsent02"])

            terrain_doc = json.loads(Path(payload["terrain"]).read_text(encoding="utf-8"))
            self.assertEqual(len(terrain_doc["faces"]), 4)
            self.assertEqual(
                terrain_doc["face_textures"],
                ["txground01", "txground01", "txground01", "txabsent02"],
            )
            # Each triangle keeps the texture coordinates of the corners it was cut from.
            self.assertEqual(
                terrain_doc["face_uvs"],
                [
                    [[0.0, 1.0], [0.5, 1.0], [1.0, 1.0]],
                    [[0.0, 1.0], [1.0, 1.0], [1.5, 1.0]],
                    [[0.0, 1.0], [1.5, 1.0], [2.0, 1.0]],
                    None,
                ],
            )
            self.assertEqual(
                terrain_doc["area"],
                {"min_x": -100, "max_x": 200, "min_z": -400, "max_z": 300},
            )
            self.assertEqual(terrain_doc["locked_vertices"], [])
            scenery_doc = json.loads(Path(payload["scenery"]).read_text(encoding="utf-8"))
            self.assertEqual(set(scenery_doc), {"vertices", "faces", "parts"})
            # The bunker under the world root is drawn; the terrain node is not.
            self.assertEqual([part["name"] for part in scenery_doc["parts"]], ["rbunk01"])
            self.assertEqual(scenery_doc["parts"][0]["face_count"], 3)
            self.assertEqual(scenery_doc["parts"][0]["uncertain"], False)
            self.assertEqual(scenery_doc["parts"][0]["floor"], False)
            self.assertEqual(len(scenery_doc["faces"]), 3)
            self.assertEqual(len(scenery_doc["vertices"]), 5)
            objects_doc = json.loads(Path(payload["objects"]).read_text(encoding="utf-8"))
            self.assertEqual(list(objects_doc), ["bunker"])
            # 5-gon in bunker model must be split into 3 triangles.
            self.assertEqual(len(objects_doc["bunker"]["faces"]), 3)
            self.assertEqual(
                (Path(payload["textures"]) / "txground01.png").read_bytes(), b"PNG-GROUND"
            )
            self.assertFalse((Path(payload["textures"]) / "txabsent02.png").exists())

            # Warm run reuses the exact generation without running texture extraction again.
            calls_before = texture_calls
            code2, payload2 = self._run_main(
                [
                    "map-extract-assets",
                    "--base",
                    "c1",
                    "--game-root",
                    str(self.install),
                    "--mech3ax-dir",
                    str(self.tools),
                    "--cache-dir",
                    str(self.cache),
                ]
            )
            self.assertEqual(code2, 0)
            self.assertEqual(payload2, payload)
            self.assertEqual(texture_calls, calls_before)

            assets_arguments = {
                "game_root": self.install,
                "mech3ax_dir": self.tools,
                "cache_dir": self.cache,
            }
            # Linked content in a cached folder is refused, not read.
            # Creating a real link needs a privilege many Windows accounts don't have.
            is_link = map_cache._is_link
            gamez_folder = map_cache.current_generation(self.cache, "c1_gamez")
            for linked in (Path(payload["terrain"]), gamez_folder / "nodes.json"):
                with self.subTest(linked=linked.name):
                    with mock.patch.object(
                        map_cache,
                        "_is_link",
                        side_effect=lambda path: path == linked or is_link(path),
                    ):
                        with self.assertRaisesRegex(map_cache.CacheError, "linked"):
                            map_assets.extract_map_assets("c1", **assets_arguments)

            # A generation that lost a file keeps its other files if the repair fails.
            Path(payload["terrain"]).unlink()
            Path(payload["scenery"]).unlink()
            failures = (
                mock.patch.object(
                    formats, "extract_textures_subset", side_effect=RuntimeError("authored")
                ),
                mock.patch.object(
                    map_cache, "publish_generation", side_effect=map_cache.CacheError("authored")
                ),
            )
            for failure in failures:
                with failure, self.assertRaises(map_cache.CacheError):
                    map_assets.extract_map_assets("c1", **assets_arguments)
                assets_folder = Path(payload["folder"])
                self.assertTrue((assets_folder / "objects.json").is_file())
                self.assertEqual(list(assets_folder.parent.iterdir()), [assets_folder])
                self.assertEqual(
                    map_cache.current_generation(self.cache, "c1_assets"), assets_folder
                )

            # The next run extracts it again instead of handing it out as it is.
            code_repaired, repaired = self._run_main(
                [
                    "map-extract-assets",
                    "--base",
                    "c1",
                    "--game-root",
                    str(self.install),
                    "--mech3ax-dir",
                    str(self.tools),
                    "--cache-dir",
                    str(self.cache),
                ]
            )
            self.assertEqual(code_repaired, 0, repaired)
            self.assertEqual(repaired, payload)
            self.assertEqual(
                json.loads(Path(repaired["terrain"]).read_text(encoding="utf-8")), terrain_doc
            )

            # A generation that lost only scenery.json is not complete either: the
            # next run extracts it again instead of handing the folder out as it is.
            Path(repaired["scenery"]).unlink()
            calls_before_scenery = texture_calls
            code_scenery, payload_scenery = self._run_main(
                [
                    "map-extract-assets",
                    "--base",
                    "c1",
                    "--game-root",
                    str(self.install),
                    "--mech3ax-dir",
                    str(self.tools),
                    "--cache-dir",
                    str(self.cache),
                ]
            )
            self.assertEqual(code_scenery, 0, payload_scenery)
            self.assertEqual(payload_scenery, repaired)
            self.assertGreater(texture_calls, calls_before_scenery)
            self.assertEqual(
                json.loads(Path(repaired["scenery"]).read_text(encoding="utf-8")), scenery_doc
            )

            # Changing a texture archive invalidates the generation.
            (self.install / "zbd/c1/rtexture.zbd").write_bytes(b"updated texture archive")
            code3, payload3 = self._run_main(
                [
                    "map-extract-assets",
                    "--base",
                    "c1",
                    "--game-root",
                    str(self.install),
                    "--mech3ax-dir",
                    str(self.tools),
                    "--cache-dir",
                    str(self.cache),
                ]
            )
            self.assertEqual(code3, 0)
            self.assertNotEqual(payload3["folder"], payload["folder"])

            # 3. map-extract-assets for c4b has empty objects and valid terrain/textures.
            code_c4b, payload_c4b = self._run_main(
                [
                    "map-extract-assets",
                    "--base",
                    "c4b",
                    "--game-root",
                    str(self.install),
                    "--mech3ax-dir",
                    str(self.tools),
                    "--cache-dir",
                    str(self.cache),
                ]
            )
            self.assertEqual(code_c4b, 0, payload_c4b)
            self.assertEqual(payload_c4b["base"], "c4b")
            self.assertEqual(
                json.loads(Path(payload_c4b["objects"]).read_text(encoding="utf-8")), {}
            )

    def test_terrain_preview_applies_rotation_and_scale(self) -> None:
        model = {
            "vertices": [
                {"x": 1.0, "y": 0.0, "z": 0.0},
                {"x": 0.0, "y": 1.0, "z": 0.0},
                {"x": 0.0, "y": 0.0, "z": 1.0},
            ],
            "polygons": [{"vertex_indices": [0, 1, 2]}],
        }
        transform = {
            "translate": {"x": 10.0, "y": 20.0, "z": 30.0},
            "rotate": {"x": 0.0, "y": math.pi / 2, "z": 0.0},
            "scale": {"x": 2.0, "y": 3.0, "z": 1.0},
        }
        node = {
            "flags": {"terrain": True},
            "model_index": 0,
            "data": {"Object3d": {"transform": {"RotateTranslateScale": transform}}},
        }
        world = {"data": {"World": {"area": {"left": 0, "right": 1, "top": 0, "bottom": 1}}}}
        document, _ = map_assets._extract_terrain_with_textures([world, node], [model], [], [])
        self.assertEqual(
            document["vertices"], [[10.0, 20.0, 28.0], [10.0, 23.0, 30.0], [11.0, 20.0, 30.0]]
        )

    def test_locked_points_are_those_the_builder_refuses_to_change(self) -> None:
        def scene(rotation: float = 0.0, scale: float = 1.0, uses: int = 1) -> tuple[list, list]:
            model = {
                "vertices": [
                    {"x": 0.0, "y": 0.0, "z": 0.0},
                    {"x": 30.0, "y": 0.0, "z": 0.0},
                    {"x": 0.0, "y": 0.0, "z": 30.0},
                ],
                "polygons": [{"vertex_indices": [0, 1, 2]}],
            }
            nodes: list = [
                {"data": {"World": {"area": {"left": 0, "right": 1, "top": 0, "bottom": 1}}}}
            ]
            for use in range(uses):
                transform = {
                    "translate": {"x": 100.0 * use, "y": 0.0, "z": 0.0},
                    "rotate": {"x": 0.0, "y": rotation, "z": 0.0},
                    "scale": {"x": scale, "y": 1.0, "z": 1.0},
                }
                nodes.append(
                    {
                        "flags": {"terrain": True},
                        "model_index": 0,
                        "data": {"Object3d": {"transform": {"RotateTranslateScale": transform}}},
                    }
                )
            return nodes, [model]

        cases = {
            "plain": ({}, []),
            "turned": ({"rotation": math.pi / 2}, [0, 1, 2]),
            "scaled": ({"scale": 2.0}, [0, 1, 2]),
            "shared": ({"uses": 2}, [0, 1, 2, 3, 4, 5]),
        }
        for name, (options, locked) in cases.items():
            with self.subTest(name):
                nodes, models = scene(**options)
                document, _ = map_assets._extract_terrain_with_textures(nodes, models, [], [])
                self.assertEqual(document["locked_vertices"], locked)
                # The builder itself must agree about the first point.
                x, _y, z = document["vertices"][0]
                edit = {f"{x},{z}": 5.0}
                if locked:
                    with self.assertRaises(map_scenery.SceneryError):
                        map_scenery.apply_terrain_edits(nodes, models, edit)

    def test_map_check_loadout_uses_the_prepared_generation(self) -> None:
        generation = self.root / "global_reader_generation"
        generation.mkdir()
        write_cache(generation)
        drop_file = self.root / "drop_config.json"
        drop_file.write_text(json.dumps({"player_mech": "mech_madcat"}), encoding="utf-8")
        with mock.patch.object(map_cache, "current_generation", return_value=generation):
            code, payload = self._run_main(
                ["map-check-loadout", "--drop-config", str(drop_file),
                 "--cache-dir", str(self.cache)]
            )
        self.assertEqual(code, 0, payload)
        self.assertEqual(set(payload), {"ok", "problems", "tons", "max_tons"})
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["problems"], [])
        self.assertEqual(payload["max_tons"], 75)  # kMaxMass for the Mad Cat
        expected = map_loadout.body_mass("madcat", MADCAT_BODY, WEAPONS_DOCUMENT)
        self.assertAlmostEqual(payload["tons"], expected)

        # A loadout the builder refuses still reports its real mass.
        heavy = {"player_mech": "mech_madcat", "weapons": {
            "right_arm": ["ERPPC"] * 3, "left_torso": ["ERPPC"] * 3,
            "right_torso": ["ERPPC"] * 3, "center_torso": ["ERPPC"]}}
        drop_file.write_text(json.dumps(heavy), encoding="utf-8")
        with mock.patch.object(map_cache, "current_generation", return_value=generation):
            code, payload = self._run_main(
                ["map-check-loadout", "--drop-config", str(drop_file),
                 "--cache-dir", str(self.cache)]
            )
        self.assertEqual(code, 0, payload)
        self.assertTrue(payload["ok"])
        self.assertTrue(any("heavier" in problem for problem in payload["problems"]))
        self.assertIsNotNone(payload["tons"])
        self.assertGreater(payload["tons"], payload["max_tons"])

    def test_map_check_loadout_failures_are_one_json_object(self) -> None:
        drop_file = self.root / "drop_config.json"
        drop_file.write_text("{}", encoding="utf-8")
        # Without a prepared cache the message is the one map-loadout-options gives.
        with mock.patch.object(map_cache, "current_generation", return_value=None):
            code, payload = self._run_main(
                ["map-check-loadout", "--drop-config", str(drop_file),
                 "--cache-dir", str(self.cache)]
            )
        self.assertEqual(code, 1)
        self.assertEqual(set(payload), {"ok", "context", "message"})
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["context"], "cache")
        self.assertIn("run map-prepare first", payload["message"])

        # A missing argument is an arguments error.
        code, payload = self._run_main(["map-check-loadout", "--cache-dir", str(self.cache)])
        self.assertEqual(code, 1)
        self.assertEqual(payload["context"], "arguments")

        # A file that can't be read or parsed names the drop-config file.
        with mock.patch.object(map_cache, "current_generation", return_value=self.root):
            code, payload = self._run_main(
                ["map-check-loadout", "--drop-config", str(self.root / "absent.json"),
                 "--cache-dir", str(self.cache)]
            )
            self.assertEqual(code, 1)
            self.assertEqual(payload["context"], "drop-config")
            bad = self.root / "bad.json"
            bad.write_text("{not json", encoding="utf-8")
            code, payload = self._run_main(
                ["map-check-loadout", "--drop-config", str(bad), "--cache-dir", str(self.cache)]
            )
            self.assertEqual(code, 1)
            self.assertEqual(payload["context"], "drop-config")

    def test_extract_gamez_node_split_ngons_default_off_and_opt_in(self) -> None:
        nodes = [
            {
                "name": "building",
                "model_index": 0,
                "child_indices": [],
                "data": {"Object3d": {"transform": "Initial"}},
            }
        ]
        models = [
            {
                "vertices": [{"x": float(i), "y": 0.0, "z": 0.0} for i in range(5)],
                "polygons": [
                    {"vertex_indices": [0, 1, 2, 3, 4], "flags": {"tri_strip": False}},
                    {"vertex_indices": [0, 1, 2, 3], "flags": {"tri_strip": True}},
                ],
            }
        ]
        legacy = extract_assets_3d.extract_gamez_node(nodes, models, 0)
        # Default keeps old behavior: 5-gon ignored, 4-gon split as ordinary quad [0,1,2],[0,2,3].
        self.assertEqual(legacy["faces"], [[0, 1, 2], [0, 2, 3]])

        split = extract_assets_3d.extract_gamez_node(nodes, models, 0, split_ngons=True)
        # Opt-in splits 5-gon fan + 4-corner tri_strip ([0,1,2], [1,3,2]).
        self.assertEqual(
            split["faces"],
            [[0, 1, 2], [0, 2, 3], [0, 3, 4], [0, 1, 2], [1, 3, 2]],
        )

    def test_placed_object_shape_ignores_the_slots_own_heading_and_keeps_its_height(self) -> None:
        transform = {
            "translate": {"x": 50.0, "y": 7.0, "z": 60.0},
            "rotate": {"x": 0.0, "y": math.pi / 2, "z": 0.0},
            "scale": {"x": 2.0, "y": 1.0, "z": 1.0},
        }
        node = {
            "name": "factory",
            "model_index": 0,
            "child_indices": [],
            "data": {"Object3d": {"transform": {"RotateTranslateScale": transform}}},
        }
        model = {
            "vertices": [
                {"x": 1.0, "y": -3.0, "z": 0.0},
                {"x": 0.0, "y": 5.0, "z": 0.0},
                {"x": 0.0, "y": 5.0, "z": 1.0},
            ],
            "polygons": [{"vertex_indices": [0, 1, 2]}],
        }
        placed = extract_assets_3d.extract_gamez_node([node], [model], 0, as_placed=True)
        self.assertEqual(placed["vertices"], [[2.0, -3.0, 0.0], [0.0, 5.0, 0.0], [0.0, 5.0, 1.0]])
        legacy = extract_assets_3d.extract_gamez_node([node], [model], 0)
        self.assertEqual(min(vertex[1] for vertex in legacy["vertices"]), 0.0)


if __name__ == "__main__":
    unittest.main()
