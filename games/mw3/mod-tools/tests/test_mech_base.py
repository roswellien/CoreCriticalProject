"""Authored converter output exercises the missing HD-off export boundary."""

import copy
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import build_mech_base as base
import prepare_mech_normals as normals
from mech_model_converter import core
from test_mech_model_converter import fixture


class MechBaseTests(unittest.TestCase):
    def test_native_shadow_vertex_workspace_limit(self):
        project, scene = fixture()
        triangle = scene["objects"][0]["vertices"]
        scene["objects"][0]["vertices"] = []
        for index in range(400):
            for corner in triangle:
                vertex = copy.deepcopy(corner)
                vertex["position"][1] += index * 0.001
                scene["objects"][0]["vertices"].append(vertex)
        mesh, textures, _ = core._lod(project, 0, scene, Path("."), None)
        controller = {
            "nodes": [
                {
                    "name": "hip",
                    "parent_indices": [],
                    "child_indices": [],
                    "model_index": -1,
                    "index": 0,
                    "data": {"Object3d": {"transform": "Initial"}},
                }
            ],
            "models": [],
        }
        result = base.build_base(controller, mesh, textures)
        self.assertGreater(len(result["models"]), 1)
        self.assertTrue(all(len(m["vertices"]) <= 1024 for m in result["models"]))
        self.assertEqual(sum(len(m["polygons"]) for m in result["models"]), 400)
        self.assertEqual(result["nodes"][1]["parent_indices"], [0])
        self.assertEqual(result["nodes"][1]["data"]["Object3d"]["transform"], "Initial")

    def test_normal_bake_and_explicit_disabled_material(self):
        from PIL import Image

        project, scene = fixture()
        _, textures, _ = core._lod(project, 0, scene, Path("."), None)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            Image.new("RGB", (1, 1), (255, 128, 255)).save(root / "normal.png")
            recipe = {"paint": {"file": "normal.png", "strength": 10.2}}
            encoded = normals.prepare(textures, recipe, root)
            self.assertEqual(encoded[:8], b"BWNRM2\0\0")
            self.assertEqual(encoded[68:], bytes([254, 128, 140, 255]))
            self.assertEqual(normals.prepare(textures, {"paint": None}, root)[16:], b"\xff" * 4)
            for recipe in (
                {},
                {"wrong": None},
                {"paint": {"file": "normal.png", "strength": float("nan")}},
            ):
                with self.subTest(recipe=recipe), self.assertRaises(ValueError):
                    normals.prepare(textures, recipe, root)

    def test_rest_frame_geometry_and_colour(self):
        project, scene = fixture()
        mesh, textures, _ = core._lod(project, 0, scene, Path("."), None)
        controller = {
            "nodes": [
                {
                    "name": "hip",
                    "parent_indices": [],
                    "child_indices": [],
                    "model_index": 0,
                    "index": 1,
                    "data": {"Object3d": {"transform": "Initial"}},
                }
            ],
            "models": [],
        }
        before = copy.deepcopy(controller)
        result = base.build_base(controller, mesh, textures)
        self.assertEqual(controller, before)
        model = result["models"][0]
        # Donor (x,y,z) -> native (-y,z,-x), independent of bone local rest.
        for actual, expected in zip(model["vertices"], ([0, 0, 0], [0, 2, -1], [-1, 0, 0])):
            for value, target in zip(actual.values(), expected):
                self.assertAlmostEqual(value, target)
        self.assertEqual(
            model["polygons"][0]["vertex_colors"], [{"r": 255, "g": 255, "b": 255}] * 3
        )
        material = base.palette_materials()[model["polygons"][0]["materials"][0]["material_index"]]
        self.assertEqual(material["Colored"]["color"], {"r": 51, "g": 153, "b": 255})
        self.assertEqual(result["nodes"][0]["model_index"], 0)
        repeated = base.native_model(
            [(np, {"r": 0, "g": 0, "b": 0}) for np in ([0, 0, 0], [1, 0, 0], [0, 1, 0]) * 2]
        )
        self.assertEqual(len(repeated["vertices"]), 3)
        self.assertEqual(repeated["polygons"][1]["vertex_indices"], [0, 1, 2])
        for actual, expected in zip(model["bbox_mid"].values(), [-0.5, 1.0, -0.5]):
            self.assertAlmostEqual(actual, expected)
        for broken in (mesh[:-1], mesh + b"x", b"bad"):
            with self.subTest(length=len(broken)), self.assertRaises(ValueError):
                base.build_base(controller, broken, textures)
        for broken in (textures[:-1], textures + b"x", b"bad"):
            with self.subTest(texture_length=len(broken)), self.assertRaises(ValueError):
                base.build_base(controller, mesh, broken)
        controller["nodes"].append(copy.deepcopy(controller["nodes"][0]))
        with self.assertRaisesRegex(ValueError, "unique"):
            base.build_base(controller, mesh, textures)


if __name__ == "__main__":
    unittest.main()
