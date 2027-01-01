"""Asset-free tests for map_terrain_check: trying height changes on a base's prepared ground."""

from __future__ import annotations

import copy
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TESTS_DIR = Path(__file__).resolve().parent
MOD_TOOLS_DIR = TESTS_DIR.parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
for _import_dir in (str(MOD_TOOLS_DIR), str(REPO_ROOT / "tools" / "packs")):
    if _import_dir not in sys.path:
        sys.path.insert(0, _import_dir)

from editor.core import map_assets, map_cache, map_scenery, map_terrain_check  # noqa: E402


def a_node(model: int | None, x: float = 0.0) -> dict:
    return {
        "name": f"ground{x:g}",
        "model_index": model,
        "flags": {"terrain": True},
        "child_indices": [],
        "data": {
            "Object3d": {
                "transform": {
                    "RotateTranslateScale": {
                        "translate": {"x": x, "y": 0.0, "z": 0.0},
                        "rotate": {"x": 0.0, "y": 0.0, "z": 0.0},
                        "scale": {"x": 1.0, "y": 1.0, "z": 1.0},
                    }
                }
            }
        },
    }


def a_square(height: float = 0.0, size: float = 100.0) -> dict:
    corners = ((0.0, 0.0), (0.0, size), (size, size), (size, 0.0))
    return {
        "vertices": [{"x": x, "y": height, "z": z} for x, z in corners],
        "polygons": [{"vertex_indices": [0, 1, 2, 3], "materials": []}],
    }


def a_ground(nodes: list[dict], models: list[dict]) -> dict:
    area = {"left": -500.0, "right": 500.0, "top": -500.0, "bottom": 500.0}
    world = {"name": "world", "data": {"World": {"area": area}}}
    return {"nodes": [world, *nodes], "models": models, "materials": [], "textures": []}


class TerrainCheckTests(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)

    def check(self, ground: dict, heights: dict) -> tuple[dict, dict]:
        document = {
            "format": "MW3_MAP_PACK_V1",
            "base_operation": "c1",
            "terrain": {"height_modifications": heights},
        }
        (self.folder / "project.json").write_text(json.dumps(document), encoding="utf-8")
        with mock.patch.object(
            map_assets, "read_prepared_ground", return_value=copy.deepcopy(ground)
        ):
            reply = map_terrain_check.check_terrain(
                self.folder, self.folder, cache_dir=self.folder
            )
        return reply, json.loads(Path(reply["terrain"]).read_text(encoding="utf-8"))

    def test_reply_has_the_ground_the_builder_makes(self) -> None:
        ground = a_ground([a_node(0), a_node(1, 100.0)], [a_square(), a_square()])
        heights = {"100.0,0.0": 20.0}
        reply, terrain = self.check(ground, heights)
        map_scenery.apply_terrain_edits(ground["nodes"], ground["models"], heights)
        expected, _ = map_assets._extract_terrain_with_textures(
            ground["nodes"], ground["models"], [], []
        )
        self.assertEqual(terrain, expected)
        # Both squares have a corner there, and the bent squares become triangles.
        self.assertEqual(reply["changed_points"], 2)
        self.assertEqual((reply["refused"], reply["unmatched"]), ([], []))
        self.assertIn([100.0, 20.0, 0.0], terrain["vertices"])

    def test_refused_changes_are_named_and_the_others_still_show(self) -> None:
        # Two places show model 1, so the builder refuses to change only one of them.
        ground = a_ground(
            [a_node(0), a_node(1, 200.0), a_node(1, 400.0)], [a_square(), a_square()]
        )
        reply, terrain = self.check(ground, {"0.0,0.0": 15.0, "200.0,0.0": 30.0, "9.0,9.0": 1.0})
        self.assertEqual([item["keys"] for item in reply["refused"]], [["200.0,0.0"]])
        self.assertIn("shared", reply["refused"][0]["message"])
        self.assertEqual(reply["unmatched"], ["9.0,9.0"])
        self.assertIn([0.0, 15.0, 0.0], terrain["vertices"])
        self.assertNotIn(30.0, [vertex[1] for vertex in terrain["vertices"]])

    def test_many_refusals_end_with_a_note_instead_of_an_error(self) -> None:
        ground = a_ground(
            [a_node(0), a_node(1, 200.0), a_node(1, 400.0)], [a_square(), a_square()]
        )
        heights = {"0.0,0.0": 15.0, "200.0,0.0": 30.0, "200.0,100.0": 30.0}
        with mock.patch.object(map_terrain_check, "MAX_REFUSALS", 1):
            reply, terrain = self.check(ground, heights)
        self.assertEqual(len(reply["refused"]), 2)
        self.assertEqual(reply["refused"][-1]["keys"], [])
        self.assertEqual({vertex[1] for vertex in terrain["vertices"]}, {0.0})

    def test_points_above_each_other_are_locked(self) -> None:
        ground = a_ground([a_node(0), a_node(1)], [a_square(), a_square(height=8.0, size=50.0)])
        _, terrain = self.check(ground, {})
        locked = {tuple(terrain["vertices"][index]) for index in terrain["locked_vertices"]}
        self.assertEqual(locked, {(0.0, 0.0, 0.0), (0.0, 8.0, 0.0)})

    def test_exact_places_survive_the_rounding_of_positions(self) -> None:
        ground = a_ground([a_node(0, 0.0433)], [a_square()])
        _, terrain = self.check(ground, {})
        self.assertEqual(terrain["vertices"][0][0], 0.0)
        self.assertEqual(terrain["vertex_places"][0], [0.0433, 0.0])

    def test_unprepared_base_is_named(self) -> None:
        with self.assertRaisesRegex(map_cache.CacheError, "has not been prepared"):
            map_assets.read_prepared_ground("c1", self.folder)


if __name__ == "__main__":
    unittest.main()
