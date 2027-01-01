"""Body heights, on authored mechs with and without thin parts on top."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))

from authored_donor_fit import BOXES, box_side  # noqa: E402
from test_donor_fit import (  # noqa: E402
    NATIVE_TO_DONOR,
    authored_project,
    controller_standing,
    convert,
    run_donor_fit,
    save_json,
)

from donor_body_height import body_height, controller_triangles, scene_triangles  # noqa: E402
from donor_fit import FitError  # noqa: E402

# The authored mech stands from 0 to 4, with its torso on top.
MECH_HEIGHT = 4
ANTENNAS = (((0.1, 0.4, 5.0), (0.02, 0.02, 1.0)), ((0.1, -0.4, 4.6), (0.02, 0.02, 0.6)))
# A fin is long but has almost no width.
FIN = (((0.1, 0, 4.5), (0.4, 0.01, 0.5)),)
ROOF_WEAPON = (((0.2, 0.2, 4.4), (0.5, 0.3, 0.4)),)
LONG_ANTENNA = (((0.1, 0, 9.0), (0.02, 0.02, 5.0)),)


def surface(extra=()):
    """Return the authored mech with these boxes added to its torso."""
    boxes = [(bone, *box) for bone, box in BOXES.items()]
    boxes += [("Torso_Pitch", *box) for box in extra]
    corners = []
    for bone, centre, half in boxes:
        for axis in range(3):
            for direction in (1, -1):
                side = box_side(centre, half, axis, direction, bone)
                corners += [side[index] for index in (0, 1, 2, 0, 2, 3)]
    return corners


def triangles(extra=()):
    return np.array([corner["position"] for corner in surface(extra)]).reshape(-1, 3, 3)


def add_antenna(folder, share):
    """Put a thin upright face on top of the authored MW3 mech, this much taller than it."""
    path = folder / "stock/controller-0.json"
    controller = json.loads(path.read_text())
    stand = json.loads((folder / "stock/stand.json").read_text())
    _, worlds = controller_standing(controller, stand)
    points = controller_triangles(controller, worlds, NATIVE_TO_DONOR).reshape(-1, 3)
    top = points[points[:, 2].argmax()]
    height = np.ptp(points[:, 2])
    node = next(
        index for index, row in enumerate(controller["nodes"]) if row["model_index"] is not None
    )
    model = controller["models"][controller["nodes"][node]["model_index"]]
    to_native = np.linalg.inv(NATIVE_TO_DONOR @ worlds[node])
    first = len(model["vertices"])
    for place in (top, top + [0, 0.01, 0], top + [0, 0, height * share]):
        native = (to_native @ np.append(place, 1))[:3]
        model["vertices"].append(dict(zip("xyz", native.tolist())))
    added = json.loads(json.dumps(model["polygons"][0]))
    added["vertex_indices"] = [first, first + 1, first + 2]
    model["polygons"].append(added)
    record = save_json(path, controller)
    summary_path = folder / "stock/stock-summary.json"
    summary = json.loads(summary_path.read_text())
    summary["controllers"][0] = record
    save_json(summary_path, summary)
    return height


def fit(folder, extra=(), height=None, stock_antenna=0):
    """Fit the authored mech and return its report, candidate and close-up scene."""
    folder.mkdir()
    request, settings = authored_project(folder, surface=surface(extra))
    del settings["authored_lod1"]
    settings["target_height"] = height
    save_json(folder / "fit.json", settings)
    if stock_antenna:
        add_antenna(folder, stock_antenna)
    result = run_donor_fit(request)
    return (
        json.loads(Path(result["report"]).read_text()),
        Path(result["candidate"]),
        json.loads(Path(result["lods"][0]).read_text()),
    )


def torso_width(scene):
    places = [
        corner["position"][1]
        for obj in scene["objects"]
        for corner in obj["vertices"]
        if corner["weights"][0][0] == "Torso_Pitch"
    ]
    return max(places) - min(places)


class BodyHeightTests(unittest.TestCase):
    def test_a_plain_mech_has_no_thin_parts(self):
        self.assertAlmostEqual(body_height(triangles()), MECH_HEIGHT)

    def test_antennas_and_fins_do_not_count(self):
        for thin in (ANTENNAS, FIN, LONG_ANTENNA):
            with self.subTest(thin=thin):
                self.assertAlmostEqual(body_height(triangles(thin)), MECH_HEIGHT, places=3)

    def test_a_large_roof_weapon_counts_as_body(self):
        self.assertAlmostEqual(body_height(triangles(ROOF_WEAPON)), 4.8)
        # An antenna on that weapon still does not.
        both = ROOF_WEAPON + LONG_ANTENNA
        self.assertAlmostEqual(body_height(triangles(both)), 4.8, places=3)

    def test_size_and_place_do_not_matter(self):
        moved = triangles(ANTENNAS) * 250 + [1000, -500, 3000]
        self.assertAlmostEqual(body_height(moved) / 250, MECH_HEIGHT, places=3)


class BodyMatchTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def test_an_antenna_does_not_change_the_size_of_the_body(self):
        plain, _, plain_scene = fit(self.root / "plain")
        report, candidate, scene = fit(self.root / "antenna", ANTENNAS)
        self.assertAlmostEqual(torso_width(scene), torso_width(plain_scene), places=3)
        self.assertEqual(report["body_height"], report["donor_body_height"])
        self.assertEqual(plain["notes"], [])
        self.assertTrue(any("antennas stand" in note for note in report["notes"]))
        # The antenna reaches 6 of the 4 units that the body is tall.
        self.assertAlmostEqual(report["height"] / report["body_height"], 1.5, places=3)
        # The converter measures the whole model, so the project must keep the full heights.
        project = json.loads(candidate.read_text())
        points = scene_triangles(scene)[:, :, 2]
        self.assertAlmostEqual(project["target_height"], points.max() - points.min())
        converted = convert(candidate, self.root / "converted")
        self.assertEqual(converted["target_height"], report["height"])

    def test_a_roof_weapon_is_matched_as_body(self):
        report, _, scene = fit(self.root / "weapon", ROOF_WEAPON)
        self.assertAlmostEqual(report["height"], report["donor_body_height"])
        plain_width = torso_width(fit(self.root / "plain")[2])
        self.assertAlmostEqual(torso_width(scene) / plain_width, 4 / 4.8)

    def test_an_antenna_on_the_mw3_mech_does_not_count_either(self):
        plain, _, plain_scene = fit(self.root / "plain")
        report, candidate, scene = fit(self.root / "stock-antenna", stock_antenna=0.4)
        self.assertAlmostEqual(report["donor_body_height"], plain["donor_body_height"], places=3)
        self.assertAlmostEqual(torso_width(scene), torso_width(plain_scene), places=3)
        project = json.loads(candidate.read_text())
        self.assertAlmostEqual(
            project["donor_height"] / report["donor_body_height"], 1.4, places=3
        )

    def test_a_typed_height_is_the_height_of_the_body(self):
        wanted = fit(self.root / "plain")[0]["body_height"] * 1.25
        report, _, scene = fit(self.root / "typed", ANTENNAS, height=wanted)
        self.assertEqual(report["body_height"], wanted)
        points = scene_triangles(scene)[:, :, 2]
        self.assertAlmostEqual(float(points.max()), wanted * 1.5, places=2)

    def test_heights_the_game_cannot_use_are_refused_with_a_way_out(self):
        with self.assertRaisesRegex(FitError, "The body must be between"):
            fit(self.root / "tall", height=1000)
        with self.assertRaisesRegex(FitError, "such as antennas.*Type another height"):
            fit(self.root / "antenna", LONG_ANTENNA)


if __name__ == "__main__":
    unittest.main()
