"""P13 regressions: bind normal-maps.json to exact converted materials and bake BWNRM2.

Authored fixtures only: the P11 run/conversion helpers plus a PIL-authored OpenGL
normal PNG. Checks the exact recipe contract, the 10.20 strength, null (glass/missing)
bindings, the vertical flip with no green-channel inversion, and stale-input refusal.
"""

import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parents[2]
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT / "tools/packs"))

from donor_bases import BasesError
from donor_surfaces import prepare_surfaces, read_bwnrm2, _verify_bwnrm2
from normal_materials import NO_NORMAL
from prepare_mech_normals import prepare
from test_donor_bases import make_run


def write_normal_png(path, pixels):
    """pixels: list of rows of (r, g, b), top row first, as an OpenGL normal PNG."""
    from PIL import Image

    height = len(pixels)
    width = len(pixels[0])
    image = Image.new("RGB", (width, height))
    image.putdata([pixel for row in pixels for pixel in row])
    path.parent.mkdir(parents=True, exist_ok=True)
    image.save(path)
    return path


def expected_bake(pixels, strength=10.20):
    """Independent recomputation of the documented bake: scale tangent slopes, normalize,
    encode, append alpha 255, flip vertically for native UVs. No green inversion."""
    values = np.asarray(pixels, dtype=np.float32) / 127.5 - 1
    values[:, :, :2] *= strength
    values /= np.maximum(np.linalg.norm(values, axis=2, keepdims=True), 1e-12)
    encoded = np.rint((values + 1) * 127.5).clip(0, 255).astype(np.uint8)
    rgba = np.concatenate([encoded, np.full((*encoded.shape[:2], 1), 255, np.uint8)], axis=2)
    return np.flipud(rgba).tobytes()


def make_recipe(root, recipe):
    recipe_path = root / "normal-maps.json"
    recipe_path.write_text(json.dumps(recipe), encoding="utf-8")
    return recipe_path


def surfaces_request(root, conversion, recipe_path, name="surfaces-001"):
    return {
        "version": 1,
        "conversion": str(conversion),
        "recipe": str(recipe_path),
        "output": str(root / "build" / name),
    }


class DonorSurfacesTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.run, self.conversion = make_run(self.root)
        # Two rows so the vertical flip is observable: top row red-ish, bottom green-ish.
        self.pixels = [[(255, 0, 0)], [(0, 255, 0)]]
        self.map_path = write_normal_png(self.root / "maps" / "normal.png", self.pixels)
        recipe = {"material_0": {"file": "maps/normal.png", "strength": 10.2}}
        self.recipe_path = make_recipe(self.root, recipe)

    def test_bake_writes_verified_bwnrm2_per_lod(self):
        result = prepare_surfaces(surfaces_request(self.root, self.conversion, self.recipe_path))
        self.assertTrue(result["ok"])
        output = Path(result["output"])
        report = json.loads((output / "surfaces-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["strength"], 10.20)
        self.assertEqual(sorted(report["roles"]), ["authored-lod0.bwnrm2", "authored-lod1.bwnrm2"])
        expected = expected_bake(self.pixels)
        for lod in (0, 1):
            name = f"authored-lod{lod}.bwnrm2"
            data = (output / name).read_bytes()
            self.assertEqual(data[:8], b"BWNRM2\0\0")
            self.assertEqual(report["roles"][name]["sha256"], hashlib.sha256(data).hexdigest())
            bindings, images = read_bwnrm2(data)
            self.assertEqual(bindings, [0])
            self.assertEqual([image[0] for image in images], ["material_0"])
            # The written pixels are the independently recomputed bake: flipped rows and
            # no green-channel inversion (OpenGL handedness kept, converted once).
            self.assertEqual(images[0][4], expected)
            self.assertEqual(images[0][1:3], (1, 2))
            self.assertEqual(report["verification"][name]["batches"], 1)
            self.assertEqual(report["verification"][name]["disabled_bindings"], 0)
        # The bake matches prepare_mech_normals.prepare exactly (same bytes).
        textures = (self.conversion / "authored-lod0.bwtex").read_bytes()
        recipe = json.loads(self.recipe_path.read_text(encoding="utf-8"))
        self.assertEqual((output / "authored-lod0.bwnrm2").read_bytes(),
                         prepare(textures, recipe, self.recipe_path.parent))

    def test_glass_and_missing_maps_stay_null(self):
        recipe_path = make_recipe(self.root, {"material_0": None})
        request = surfaces_request(self.root, self.conversion, recipe_path, "surfaces-null")
        result = prepare_surfaces(request)
        output = Path(result["output"])
        data = (output / "authored-lod0.bwnrm2").read_bytes()
        bindings, images = read_bwnrm2(data)
        self.assertEqual(bindings, [NO_NORMAL])
        self.assertEqual(images, [])
        report = json.loads((output / "surfaces-report.json").read_text(encoding="utf-8"))
        self.assertEqual(report["verification"]["authored-lod0.bwnrm2"]["disabled_bindings"], 1)

    def test_recipe_must_name_exactly_the_converted_materials(self):
        for recipe in ({"material_1": None}, {}, {"material_0": None, "extra": None}):
            with self.subTest(recipe=recipe):
                recipe_path = make_recipe(self.root, recipe)
                with self.assertRaises((BasesError, ValueError)):
                    prepare_surfaces(surfaces_request(self.root, self.conversion, recipe_path,
                                                     f"surfaces-{len(recipe)}"))

    def test_strength_must_be_the_10_20_bake(self):
        for strength in (10.0, 12.0, 0):
            with self.subTest(strength=strength):
                recipe_path = make_recipe(self.root, {"material_0": {"file": "maps/normal.png",
                                                                   "strength": strength}})
                with self.assertRaisesRegex(BasesError, "10.2"):
                    prepare_surfaces(surfaces_request(self.root, self.conversion, recipe_path,
                                                     f"surfaces-strength-{strength}"))

    def test_map_paths_stay_inside_the_recipe_and_are_pngs(self):
        # The recipe sits in its own subfolder, with real valid PNGs at the escape
        # locations, so only the path/suffix checks can refuse them.
        folder = self.root / "recipe-dir"
        write_normal_png(self.root / "normal.png", self.pixels)  # the ../normal.png target
        write_normal_png(folder / "maps" / "normal.jpg", self.pixels)  # real file, wrong suffix
        cases = (
            ("../normal.png", "inside the recipe's folder"),
            ("maps/normal.jpg", "inside the recipe's folder"),
            ("maps/missing.png", "Missing or oversized"),
            ("/etc/passwd", "inside the recipe's folder"),
        )
        for index, (relative, pattern) in enumerate(cases):
            with self.subTest(relative=relative):
                recipe = {"material_0": {"file": relative, "strength": 10.2}}
                recipe_path = make_recipe(folder, recipe)
                with self.assertRaisesRegex(BasesError, pattern):
                    prepare_surfaces(surfaces_request(self.root, self.conversion, recipe_path,
                                                     f"surfaces-path-{index}"))

    def test_stale_conversion_texture_is_refused(self):
        bwtex = self.conversion / "authored-lod1.bwtex"
        data = bytearray(bwtex.read_bytes())
        data[-1] ^= 0xFF
        bwtex.write_bytes(bytes(data))
        with self.assertRaisesRegex(BasesError, "stale digest"):
            prepare_surfaces(surfaces_request(self.root, self.conversion, self.recipe_path))
        self.assertFalse((self.root / "build" / "surfaces-001").exists())

    def test_existing_output_is_refused(self):
        request = surfaces_request(self.root, self.conversion, self.recipe_path)
        Path(request["output"]).mkdir(parents=True)
        with self.assertRaisesRegex(BasesError, "already exists"):
            prepare_surfaces(request)

    def test_verify_bwnrm2_catches_a_swapped_binding(self):
        recipe = {"material_0": {"file": "maps/normal.png", "strength": 10.2}}
        textures = (self.conversion / "authored-lod0.bwtex").read_bytes()
        baked = prepare(textures, recipe, self.recipe_path.parent)
        bindings, images = read_bwnrm2(baked)
        # A null recipe entry must not silently bind an image.
        with self.assertRaises(BasesError):
            _verify_bwnrm2(baked, ["material_0"], {"material_0": None})
        self.assertEqual(bindings[0], 0)


if __name__ == "__main__":
    unittest.main()
