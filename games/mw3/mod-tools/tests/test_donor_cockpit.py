"""P13 regressions: own converted donor cockpit, or the exclusive stock cockpit.hud share.

Authored fixtures only: the P11 run/bases plus the cockpit-eye.json interior scene and
the converter's own synthetic project. The own path runs the real cockpit conversion
after both native bases; the stock path checks the share and the decoded eye/cage.
"""

import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parents[2]
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT / "tools/packs"))

from donor_bases import BasesError, build_native_bases
from donor_cockpit import prepare_cockpit
from test_donor_bases import make_run, make_request
from test_mech_cockpit import cockpit_section
from test_mech_model_converter import fixture

EYE_FIXTURE = ROOT / "tests/fixtures/donor-fit/cockpit-eye.json"


def write_json(path, document):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(document, allow_nan=False, separators=(",", ":")), encoding="utf-8")


def authored_definition(path):
    """A decoded typed-definition fragment carrying the stock eye and cage."""
    write_json(path, [
        ["chicken", ["true"]],
        ["camera", [["attach", [["desired_pos", ["0.0", "1.75", "0.0"]]]]]],
        ["hud", [["cage", ["walker_cage"]]]],
    ])
    return path


class DonorCockpitTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def own_run(self):
        project, _scene = fixture()  # model "walker", a full valid converter project
        run, conversion = make_run(self.root, candidate=project, with_cockpit=True)
        bases_request = make_request(self.root, run, conversion)
        bases_request["output"] = str(self.root / "build" / "bases-001")
        bases = build_native_bases(bases_request)
        self.assertTrue(bases["ok"])
        section_path = self.root / "cockpit-section.json"
        write_json(section_path, cockpit_section())
        request = {
            "version": 1,
            "run": str(run),
            "bases": bases["output"],
            "conversion": str(conversion),
            "section": str(section_path),
            "output": str(self.root / "build" / "cockpit-001"),
        }
        return request, bases

    def test_own_interior_converts_after_both_bases_with_appended_materials(self):
        request, bases = self.own_run()
        result = prepare_cockpit(request)
        self.assertEqual(result["mode"], "own")
        output = Path(result["output"])
        report = json.loads((output / "cockpit-prepare-report.json").read_text(encoding="utf-8"))
        self.assertIsNone(report["share"])
        # The converter's own sidecars are present but marked build-only.
        self.assertTrue((output / "cockpit-report.json").is_file())
        self.assertTrue((output / "cockpit-visual.json").is_file())
        # Payload candidates and build-only sidecars are distinguished by role.
        self.assertFalse(report["files"]["cockpit-visual.json"]["payload"])
        self.assertFalse(report["files"]["cockpit-report.json"]["payload"])
        self.assertTrue(report["files"]["mech_walker_hud.flt.json"]["payload"])
        self.assertTrue(report["files"]["materials.json"]["payload"])
        self.assertTrue(report["files"]["walker-cockpit.bwmesh"]["payload"])
        self.assertTrue(report["files"]["walker-cockpit.bwtex"]["payload"])
        self.assertTrue(report["files"]["walker-cockpit-marks.json"]["payload"])
        for name, record in report["files"].items():
            digest = hashlib.sha256((output / name).read_bytes()).hexdigest()
            self.assertEqual(record["sha256"], digest, name)
        # The native HUD tree exists and carries geometry.
        hud = json.loads((output / "mech_walker_hud.flt.json").read_text(encoding="utf-8"))
        self.assertTrue(hud["models"])
        self.assertTrue(any(m["polygons"] for m in hud["models"]))
        # Exterior (base) materials are preserved; the cockpit appended after them.
        bases_materials = json.loads((Path(bases["materials"])).read_text(encoding="utf-8"))
        appended = json.loads((output / "materials.json").read_text(encoding="utf-8"))
        self.assertEqual(appended[: len(bases_materials)], bases_materials)
        self.assertGreater(len(appended), len(bases_materials))
        # Eye lines for the final definition, and the eye inside the cockpit box.
        self.assertEqual(report["eye"]["definition_line"],
                         '"camera" ("attach" ("desired_pos" (0.0 0.0 -0.5)))')
        self.assertEqual(report["eye"]["cage_line"], '"hud" ("cage" ("walker_cage"))')
        self.assertIs(report["eye"]["box"]["eye_inside"], True)
        # Glass is marked in the HD cockpit marks.
        marks = json.loads((output / "walker-cockpit-marks.json").read_text(encoding="utf-8"))
        self.assertEqual(marks["glass"], ["walker_cpit_glass"])

    def test_own_interior_refuses_stock_mode_and_missing_section(self):
        request, _bases = self.own_run()
        section = cockpit_section()
        section["base"] = {"mode": "stock", "stock_eye": [0, 1.75, 0]}
        write_json(self.root / "stock-section.json", section)
        request["section"] = str(self.root / "stock-section.json")
        request["output"] = str(self.root / "build" / "cockpit-stock-mode")
        with self.assertRaisesRegex(BasesError, "never combined"):
            prepare_cockpit(request)
        request["section"] = str(self.root / "missing-section.json")
        request["output"] = str(self.root / "build" / "cockpit-no-section")
        with self.assertRaises((BasesError, OSError)):
            prepare_cockpit(request)

    def test_stale_bases_materials_are_refused(self):
        request, bases = self.own_run()
        materials = Path(bases["materials"])
        document = json.loads(materials.read_text(encoding="utf-8"))
        document[0]["Colored"]["color"]["r"] = 1
        materials.write_text(json.dumps(document), encoding="utf-8")
        with self.assertRaisesRegex(BasesError, "stale digest"):
            prepare_cockpit(request)

    def test_without_interior_returns_exclusive_stock_share_and_decoded_eye(self):
        project, _scene = fixture()
        run, conversion = make_run(self.root, candidate=project)  # no cockpit.json
        bases_request = make_request(self.root, run, conversion)
        bases = build_native_bases(bases_request)
        definition = authored_definition(self.root / "mw3" / "definition.json")
        request = {
            "version": 1,
            "run": str(run),
            "bases": bases["output"],
            "conversion": str(conversion),
            "definition": str(definition),
            "output": str(self.root / "build" / "cockpit-stock"),
        }
        result = prepare_cockpit(request)
        self.assertEqual(result["mode"], "stock")
        self.assertEqual(result["share"]["resource"], "cockpit.hud")
        self.assertEqual(result["share"]["source"], "stock")
        self.assertEqual(result["files"], {})
        self.assertEqual(result["eye"]["definition_line"],
                         '"camera" ("attach" ("desired_pos" (0.0 1.75 0.0)))')
        self.assertEqual(result["eye"]["cage_line"], '"hud" ("cage" ("walker_cage"))')
        # The share gets no HD binding: only the build-only report exists.
        output = Path(result["output"])
        self.assertEqual(sorted(p.name for p in output.iterdir()), ["cockpit-report.json"])

    def test_stock_share_needs_the_decoded_eye_and_cage(self):
        project, _scene = fixture()
        run, conversion = make_run(self.root, candidate=project)
        bases_request = make_request(self.root, run, conversion)
        bases = build_native_bases(bases_request)
        bad = self.root / "mw3" / "bad-definition.json"
        write_json(bad, [["chicken", ["true"]]])
        request = {
            "version": 1,
            "run": str(run),
            "bases": bases["output"],
            "conversion": str(conversion),
            "definition": str(bad),
            "output": str(self.root / "build" / "cockpit-stock-bad"),
        }
        with self.assertRaisesRegex(BasesError, "desired_pos"):
            prepare_cockpit(request)
        self.assertFalse((self.root / "build" / "cockpit-stock-bad").exists())

    def test_cockpit_eye_fixture_places_the_eye_inside_looking_forward(self):
        scene = json.loads(EYE_FIXTURE.read_text(encoding="utf-8"))
        eye = scene["markers"]["cockpit_eye"]
        positions = [corner["position"] for obj in scene["objects"] for corner in obj["vertices"]]
        low = [min(p[a] for p in positions) for a in range(3)]
        high = [max(p[a] for p in positions) for a in range(3)]
        # Inside the interior's box, and the glass pane sits forward (+X) of the eye.
        for axis in range(3):
            self.assertGreaterEqual(eye[axis], low[axis] - 0.25)
            self.assertLessEqual(eye[axis], high[axis] + 0.25)
        glass = next(obj for obj in scene["objects"] if obj["material"] == "Canopy")
        self.assertTrue(all(corner["position"][0] > eye[0] for corner in glass["vertices"]))


if __name__ == "__main__":
    unittest.main()
