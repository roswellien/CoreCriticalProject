"""Suggesting the MW3 mech that an import should move like, on authored mechs."""

import json
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))

from authored_donor_fit import authored_surface  # noqa: E402
from test_donor_fit import authored_project, save_json  # noqa: E402

import donor_suggest  # noqa: E402
from donor_fit import FitError  # noqa: E402

BOX = np.array([[[0, -2, 0], [0, 2, 0], [0, 0, 4]], [[-2, 0, 0], [2, 0, 0], [0, 0, 4]]], float)


def joints(**changes):
    """Return joints of a 4 unit tall mech; each change moves one joint of both sides."""
    places = {"Thigh": (0, 0.5, 2), "Calf": (-0.4, 0.5, 1), "Foot0": (0, 0.5, 0.2)}
    places["Upperarm"] = (0, 1, 3)
    places.update(changes)
    return {
        f"{name}_{side}": np.array([x, y * sign, z], float)
        for name, (x, y, z) in places.items()
        for side, sign in (("Left", 1), ("Right", -1))
    }


class ProportionTests(unittest.TestCase):
    def mech(self, reverse_knees=True, **changes):
        proportions = donor_suggest.measure(joints(**changes), BOX)
        return {"reverse_knees": reverse_knees, "proportions": proportions}

    def test_size_does_not_matter(self):
        small = donor_suggest.measure(joints(), BOX)
        large = donor_suggest.measure({key: row * 7 for key, row in joints().items()}, BOX * 7)
        self.assertAlmostEqual(donor_suggest.difference(small, large), 0)

    def test_knees_come_before_proportions(self):
        mechs = {
            "twin": self.mech(reverse_knees=False),
            "other": self.mech(Thigh=(0, 1.5, 3)),
        }
        wanted = donor_suggest.measure(joints(), BOX)
        ranking = donor_suggest.rank(True, wanted, mechs)
        self.assertEqual([row["name"] for row in ranking], ["other"])

    def test_legs_count_more_than_the_body(self):
        mechs = {
            "other_legs": self.mech(Thigh=(0, 0.5, 2.5)),
            "other_body": self.mech(Upperarm=(0, 1, 3.5)),
            "near": self.mech(Upperarm=(0, 1, 3.1)),
        }
        wanted = donor_suggest.measure(joints(), BOX)
        ranking = donor_suggest.rank(True, wanted, mechs)
        names = [row["name"] for row in ranking]
        self.assertEqual(names, ["near", "other_body", "other_legs"])

    def test_a_mech_without_arms_can_still_be_compared(self):
        without_arms = {key: row for key, row in joints().items() if "arm" not in key}
        measured = donor_suggest.measure(without_arms, BOX)
        whole = donor_suggest.measure(joints(), BOX)
        self.assertAlmostEqual(donor_suggest.difference(measured, whole), 0)


class SuggestTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        authored_project(self.root, surface=authored_surface())
        self.install = self.root / "game"
        self.install.mkdir()
        self.reads = []

    def request(self, names, basis=None):
        path = self.root / "suggest.json"
        save_json(
            path,
            {
                "version": 1,
                "import": str(self.root / "donor/donor-import.json"),
                "source_basis": basis,
                "motion_donors": names,
                "measurements": str(self.root / "studio/mechs.json"),
            },
        )
        return path

    def read_authored(self, request, runtime, install):
        """Stand in for the game reader: every mech is the authored one."""
        asked = json.loads(request.read_text())
        name = asked["motion_donor"]
        self.reads.append(name)
        output = Path(asked["output"])
        shutil.copytree(self.root / "stock", output)
        summary = json.loads((output / "stock-summary.json").read_text())
        container = self.install / "reader.zbd"
        summary["containers"] = {"reader": save_json(container, json.loads(container.read_text()))}
        knees = "false" if name.startswith("straight") else "true"
        summary["definition"] = save_json(output / "definition.json", [["chicken", [knees]]])
        save_json(output / "stock-summary.json", summary)

    def suggest(self, names, basis=None):
        with mock.patch("donor_suggest.read_controller", side_effect=self.read_authored):
            return donor_suggest.run_donor_suggest(
                self.request(names, basis), self.root / "mw3.exe", self.install
            )

    def test_mechs_are_read_once_until_the_game_changes(self):
        save_json(self.install / "reader.zbd", "first game")
        result = self.suggest(["bastion", "straightone"])
        self.assertTrue(result["reverse_knees"])
        self.assertEqual([row["name"] for row in result["ranking"]], ["bastion"])
        self.assertEqual(self.reads, ["bastion", "straightone"])

        self.assertEqual(self.suggest(["bastion", "straightone"]), result)
        self.assertEqual(len(self.reads), 2)
        self.suggest(["bastion", "another"])
        self.assertEqual(self.reads[2:], ["another"])

        save_json(self.install / "reader.zbd", "patched game")
        self.suggest(["bastion"])
        self.assertEqual(self.reads[3:], ["bastion"])
        self.assertFalse(list(self.root.glob(".measure-*")))

    def test_damaged_measurements_are_taken_again(self):
        save_json(self.install / "reader.zbd", "game")
        expected = self.suggest(["bastion"])
        saved = self.root / "studio/mechs.json"
        good = json.loads(saved.read_text())
        wrong = json.loads(saved.read_text())
        wrong["mechs"]["bastion"]["proportions"]["thigh"] = "long"
        for content in ("", "{", json.dumps(dict(good, version=0)), json.dumps(wrong)):
            with self.subTest(content=content[:20]):
                self.reads.clear()
                saved.write_text(content)
                self.assertEqual(self.suggest(["bastion"]), expected)
                self.assertEqual(self.reads, ["bastion"])

    def test_refusals_say_why(self):
        save_json(self.install / "reader.zbd", "game")
        with self.assertRaisesRegex(FitError, "No installed MW3 mech has knees that bend back"):
            self.suggest(["straightone"])

        import_path = self.root / "donor/donor-import.json"
        imported = json.loads(import_path.read_text())
        # Only files with Y up may leave this open. The authored sides can't settle it then.
        unknown = dict(imported["basis"], forward="unverified", up="+Y")
        save_json(import_path, dict(imported, basis=unknown))
        self.reads.clear()
        with self.assertRaisesRegex(FitError, "Choose the direction it faces"):
            self.suggest(["bastion"])
        known = self.suggest(["bastion"], basis=imported["basis"])
        self.assertEqual(known["ranking"][0]["name"], "bastion")

        self.reads.clear()
        save_json(import_path, dict(imported, skeleton=None))
        with self.assertRaisesRegex(FitError, "no skeleton"):
            self.suggest(["bastion"])
        self.assertEqual(self.reads, [], "An unusable import must not wait for the game.")


if __name__ == "__main__":
    unittest.main()
