"""Authored converter output exercises the missing HD-off export boundary."""

import copy
import struct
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
        result = base.build_base(controller, mesh, textures, target_triangles=1200)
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
            image = Image.new("RGB", (1, 2))
            image.putdata([(255, 128, 255), (128, 255, 255)])
            image.save(root / "normal.png")
            recipe = {"paint": {"file": "normal.png", "strength": 10.2}}
            encoded = normals.prepare(textures, recipe, root)
            self.assertEqual(encoded[:8], b"BWNRM2\0\0")
            self.assertEqual(encoded[68:], bytes([128, 254, 140, 255, 254, 128, 140, 255]))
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
        materials = base.palette_materials()
        result = base.build_base(controller, mesh, textures, materials=materials)
        self.assertEqual(controller, before)
        model = result["models"][0]
        # Donor (x,y,z) -> native (-y,z,-x), independent of bone local rest.
        for actual, expected in zip(model["vertices"], ([0, 0, 0], [0, 2, -1], [-1, 0, 0])):
            for value, target in zip(actual.values(), expected):
                self.assertAlmostEqual(value, target)
        self.assertEqual(
            model["polygons"][0]["vertex_colors"], [{"r": 255, "g": 255, "b": 255}] * 3
        )
        material = materials[model["polygons"][0]["materials"][0]["material_index"]]
        self.assertEqual(material["Colored"]["color"], {"r": 49, "g": 130, "b": 255})
        self.assertEqual(result["nodes"][0]["model_index"], 0)
        repeated = base.native_model(
            [(point, {"r": 0, "g": 0, "b": 0}) for point in ([0, 0, 0], [1, 0, 0], [0, 1, 0]) * 2]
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

    def test_uv_wrap_and_mixed_case_child_frame(self):
        project, scene = fixture()
        project["lods"][0]["parts"]["armor"]["visibility"] = {"hip": "Shell"}
        for vertex in scene["objects"][0]["vertices"]:
            vertex["uv"] = [-1e-20, -1e-20]
        mesh, textures, _ = core._lod(project, 0, scene, Path("."), None)
        # Exercise mixed-case owner as well as the authored visibility label.
        _, bones, references, _ = struct.unpack_from("<4I", mesh, 8)
        owner_offset = 64 + bones * 196 + references * 160
        mesh = mesh[:owner_offset] + b"HIP".ljust(32, b"\0") + mesh[owner_offset + 32 :]
        controller = {
            "nodes": [
                {
                    "name": "HIP",
                    "parent_indices": [],
                    "child_indices": [1],
                    "data": {"Object3d": {"transform": "Initial"}},
                },
                {
                    "name": "SHELL",
                    "parent_indices": [0],
                    "child_indices": [],
                    "data": {
                        "Object3d": {
                            "transform": {
                                "RotateTranslateScale": {
                                    "translate": {"x": 2, "y": 3, "z": 4},
                                    "rotate": {"x": 0, "y": 0, "z": 1.5707963267948966},
                                    "scale": {"x": 1, "y": 1, "z": 1},
                                }
                            }
                        }
                    },
                },
            ],
            "models": [],
        }
        result = base.build_base(controller, mesh, textures)
        # Native points (0,0,0), (0,2,-1), (-1,0,0), inverse Rz(90), T(2,3,4).
        expected = [(-3, 2, -4), (-1, 2, -5), (-3, 3, -4)]
        for actual, point in zip(result["models"][0]["vertices"], expected):
            for value, target in zip(actual.values(), point):
                self.assertAlmostEqual(value, target, places=5)
        for corner, expected in (("a", [-1, 0, -1]), ("b", [0, 2, 0])):
            for value, target in zip(result["nodes"][0]["node_bbox"][corner].values(), expected):
                self.assertAlmostEqual(value, target)

    def test_native_model_reuses_only_opaque_coloured_materials(self):
        import numpy as np

        # A chained table (the cockpit converter appends after this one) can hold Textured
        # and translucent entries; an opaque face never borrows either.
        textured = {"Textured": {"texture_name": "walker_s0", "ptr": 1}}
        translucent = {"Colored": {"color": {"r": 10, "g": 20, "b": 30}, "alpha": 96}}
        opaque = {"Colored": {"color": {"r": 40, "g": 50, "b": 60}, "alpha": 255}}
        materials = [textured, translucent, opaque]
        corners = [
            (np.array(p, dtype=float), {"r": 10, "g": 20, "b": 30})
            for p in ((0, 0, 0), (1, 0, 0), (0, 1, 0))
        ]
        corners += [
            (np.array(p, dtype=float), {"r": 40, "g": 50, "b": 60})
            for p in ((0, 0, 1), (1, 0, 1), (0, 1, 1))
        ]
        model = base.native_model(corners, materials)
        self.assertEqual(materials[:3], [textured, translucent, opaque])
        self.assertEqual(
            materials[3], {"Colored": {"color": {"r": 10, "g": 20, "b": 30}, "alpha": 255}}
        )
        indices = [polygon["materials"][0]["material_index"] for polygon in model["polygons"]]
        self.assertEqual(indices, [3, 2])

    def test_triangle_budget_is_deterministic_and_preserves_parts(self):
        import numpy as np
        from mech_base_simplify import allocate_triangles, simplify

        # Closed octahedron: all six tips contribute to the QEM, no input art.
        vertices = np.array([(1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)])
        faces = [
            (0, 2, 4),
            (2, 1, 4),
            (1, 3, 4),
            (3, 0, 4),
            (2, 0, 5),
            (1, 2, 5),
            (3, 1, 5),
            (0, 3, 5),
        ]
        corners = [(vertices[i], {"r": 20, "g": 100, "b": 220}) for f in faces for i in f]
        result = simplify(corners, 4)
        self.assertEqual(len(result), 12)
        self.assertEqual(
            [(tuple(p), c) for p, c in result], [(tuple(p), c) for p, c in simplify(corners, 4)]
        )
        self.assertTrue(all(c == {"r": 20, "g": 100, "b": 220} for _, c in result))
        with self.assertRaisesRegex(ValueError, "Cannot reach triangle budget"):
            simplify(corners, 5, minimum=5)
        closest = simplify(corners, 5, minimum=5, accept_closest=True)
        self.assertGreater(len(closest) // 3, 5)
        self.assertLess(len(closest), len(corners))
        self.assertEqual(allocate_triangles([100, 100], [1, 3], 40, 8), [14, 26])
        self.assertEqual(allocate_triangles([2, 100], [1, 3], 40, 8), [2, 38])
        with self.assertRaises(ValueError):
            allocate_triangles([100, 100], [1, 3], 15, 8)
        # An open planar panel must retain its four outline corners. Plain
        # plane-only QEM gives every planar collapse zero error and shreds it.
        grid = [(x, y, 0) for y in range(3) for x in range(3)]
        panel = []
        for y in range(2):
            for x in range(2):
                a = y * 3 + x
                for triangle in ((a, a + 1, a + 3), (a + 1, a + 4, a + 3)):
                    panel.extend((grid[i], {"r": 20, "g": 100, "b": 220}) for i in triangle)
        reduced = simplify(panel, 2)
        self.assertEqual(
            {tuple(p) for p, _ in reduced},
            {(0.0, 0.0, 0.0), (2.0, 0.0, 0.0), (0.0, 2.0, 0.0), (2.0, 2.0, 0.0)},
        )

        project, scene = fixture()
        scene["objects"][0]["vertices"] = [
            {
                "position": list(map(float, p)),
                "normal": [1, 0, 0],
                "uv": [0, 0],
                "weights": [["artist_hip", 1]],
            }
            for p, _ in corners
        ]
        second = copy.deepcopy(scene["objects"][0])
        second["name"] = "second"
        scene["objects"].append(second)
        project["lods"][0]["parts"]["second"] = {
            "groups": {"artist_hip": project["rig"]["bones"][1]["name"]},
            "visibility": {"torso": "torso"},
        }
        mesh, textures, _ = core._lod(project, 0, scene, Path("."), None)
        controller = {
            "nodes": [
                {
                    "name": "hip",
                    "parent_indices": [],
                    "child_indices": [1],
                    "data": {"Object3d": {"transform": "Initial"}},
                },
                {
                    "name": "torso",
                    "parent_indices": [0],
                    "child_indices": [],
                    "data": {"Object3d": {"transform": "Initial"}},
                },
            ],
            "models": [],
        }
        result = base.build_base(
            controller, mesh, textures, target_triangles=8, min_part_triangles=4
        )
        self.assertEqual([len(m["polygons"]) for m in result["models"]], [4, 4])
        self.assertEqual([n["model_index"] for n in result["nodes"]], [0, 1])
        with self.assertRaisesRegex(ValueError, "Authored base exceeds"):
            base.build_base(
                controller,
                mesh,
                textures,
                target_triangles=8,
                min_part_triangles=4,
                authored_base=True,
            )
        authored = base.build_base(
            controller, mesh, textures, target_triangles=16, authored_base=True
        )
        self.assertEqual([len(m["polygons"]) for m in authored["models"]], [8, 8])

    def test_builder_loads_from_the_fixed_layout_without_the_marker_studio(self):
        # P11: the packaged builder must import under python -I -B from the installed
        # bundle, so it resolves helpers from its own directory and the shared
        # mech_controller_io module, never from muzzle-marker-studio or the editor.
        source = Path(base.__file__).read_text(encoding="utf-8")
        self.assertNotIn("muzzle-marker-studio", source)
        self.assertNotIn("extract_assets_3d", source)
        self.assertIn("MOD_TOOLS_DIR = Path(__file__).resolve().parent", source)
        self.assertIn("from mech_controller_io import", source)
        import mech_controller_io as shared

        # The shared reader still exposes the names the firepoint studio re-exports.
        for name in ("read_json", "reference_frames", "controller_frame", "local_frame",
                     "parent_index", "normalize_node_name"):
            self.assertTrue(callable(getattr(shared, name)))

    def test_shared_rotate_translate_scale_matches_the_editor_matrix(self):
        # mech_controller_io mirrors editor.core.extract_assets_3d.make_transform_matrix
        # so the installed bundle needs no editor import; pin the two equal here in the
        # checkout, where both are importable.
        import math as _math
        from editor.core.extract_assets_3d import make_transform_matrix
        from mech_controller_io import rotate_translate_scale

        cases = [
            ({"x": 0, "y": 0, "z": 0}, {"x": 0, "y": 0, "z": 0}, {"x": 1, "y": 1, "z": 1}),
            ({"x": 1, "y": -2, "z": 3}, {"x": _math.pi / 2, "y": 0, "z": _math.pi / 2},
             {"x": 2, "y": 3, "z": 4}),
            ({"x": -0.5, "y": 2, "z": 0.25}, {"x": 0.3, "y": -1.2, "z": 2.9},
             {"x": 0.5, "y": 1.5, "z": 2.5}),
        ]
        for translate, rotate, scale in cases:
            with self.subTest(translate=translate, rotate=rotate, scale=scale):
                expected = make_transform_matrix(translate, rotate, scale)
                actual = rotate_translate_scale(translate, rotate, scale)
                for expected_row, actual_row in zip(expected, actual, strict=True):
                    for expected_value, actual_value in zip(expected_row, actual_row, strict=True):
                        self.assertAlmostEqual(expected_value, actual_value, places=12)

    def test_firepoint_reader_reexports_the_shared_helpers(self):
        # P11 factored the reader/frame helpers into mech_controller_io; the marker
        # studio module keeps every name for its callers and P17.
        studio_dir = Path(base.__file__).resolve().parent / "muzzle-marker-studio"
        studio = studio_dir / "build_firepoint_pack.py"
        sys.path.insert(0, str(studio.parent))
        import build_firepoint_pack as firepoint

        for name in ("read_json", "reference_frames", "controller_frame", "local_frame",
                     "parent_index", "normalize_node_name", "object_transform", "xyz"):
            self.assertTrue(callable(getattr(firepoint, name)), name)
        # A RotateTranslateScale transform without a preserved matrix still resolves
        # through the shared Euler path.
        import numpy as np
        node = {"data": {"Object3d": {"transform": {"RotateTranslateScale": {
            "translate": {"x": 1, "y": 2, "z": 3},
            "rotate": {"x": 0.0, "y": 0.0, "z": 1.5707963267948966},
            "scale": {"x": 1, "y": 1, "z": 1}, "original": None}}}}}
        frame = firepoint.local_frame(node)
        expected = np.array([[0, -1, 0, 1], [1, 0, 0, 2], [0, 0, 1, 3], [0, 0, 0, 1]], float)
        np.testing.assert_allclose(frame, expected, atol=1e-12)


if __name__ == "__main__":
    unittest.main()
