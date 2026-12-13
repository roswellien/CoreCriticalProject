"""MIT, synthetic fixtures only: the mech model project's cockpit section and its converter.

No Blender, game installation or donor media. Optional environment-gated tests:
MW3_CONVERTER_READER (mw3prepared_checks), MW3_CONVERTER_BLENDER (Blender 4.2-5.x) and
MW3_COCKPIT_STOCK (a folder with your own decoded mech_orion_hud.flt.json and
mech_orion.flt.json; nothing from it is written anywhere but a temporary folder).
"""

import copy
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from mech_model_converter import ConversionError, convert, core
from mech_model_converter.data import CockpitError
from test_mech_model_converter import fixture

REPO = Path(__file__).resolve().parents[4]


def cockpit_section():
    """A valid generate-mode cockpit section for the converter test project (model walker)."""
    return {
        "source": "cockpit.json",
        "materials": {
            "Frame": {"color": [0.3, 0.3, 0.35], "output_name": "walker_cpit_frame"},
            "Canopy": {"color": [0.6, 0.7, 0.7], "output_name": "walker_cpit_glass"},
            "Screen": {"color": [0.1, 0.4, 0.2], "output_name": "walker_cpit_screen0"},
        },
        "glass": ["Canopy"],
        "screens": [{"slot": 0, "material": "Screen"}],
        "base": {"mode": "generate"},
    }


class CockpitSectionTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.project, self.scene = fixture()
        self.project["cockpit"] = cockpit_section()

    def refused(self, mutate, code, context=None):
        project = copy.deepcopy(self.project)
        mutate(project["cockpit"])
        with self.assertRaises(CockpitError) as raised:
            core._project(project)
        self.assertEqual(raised.exception.code, code, str(raised.exception))
        if context is not None:
            self.assertTrue(str(raised.exception).startswith(context + ": "), raised.exception)

    def test_valid_sections_are_accepted(self):
        core._project(self.project)
        for base in (
            {"mode": "generate", "target_triangles": 12},
            {"mode": "authored", "collection": "Low"},
            {"mode": "authored", "source": "low.json", "target_triangles": 1000},
            {"mode": "stock", "stock_eye": [0, 1.75, 0], "scale": 2},
        ):
            with self.subTest(base=base):
                project = copy.deepcopy(self.project)
                project["cockpit"]["base"] = base
                if base["mode"] == "authored" and "source" not in base:
                    project["cockpit"]["source"] = "cockpit.blend"
                core._project(project)

    def test_section_shape_refusals(self):
        invalid = "cockpit-section-invalid"
        cases = [
            (lambda c: c.pop("glass"), invalid, "cockpit"),
            (lambda c: c.update(extra=1), invalid, "cockpit"),
            (lambda c: c.update(collection="Cockpit"), invalid, "cockpit"),
            (lambda c: c.update(objects=["a", "a"]), invalid, "cockpit"),
            (lambda c: c.update(source="cockpit.fbx"), "cockpit-source-invalid", "cockpit"),
            (lambda c: c.update(materials={}), invalid, "cockpit.materials"),
            (lambda c: c["materials"]["Frame"].update(image="x.png"), invalid, "Frame"),
            (lambda c: c["materials"]["Frame"].update(color=[2, 0, 0]), invalid, "Frame"),
            (lambda c: c.update(glass=[]), invalid, "cockpit.glass"),
            (lambda c: c["screens"][0].update(slot=16), invalid, "cockpit.screens[0].slot"),
            (lambda c: c["screens"][0].update(slot=True), invalid, "cockpit.screens[0].slot"),
            (
                lambda c: c["screens"].append({"slot": 0, "material": "Frame"}),
                invalid,
                "cockpit.screens",
            ),
            (
                lambda c: c.update(damage=[{"material": "Frame", "piece": "crack04"}]),
                invalid,
                "cockpit.damage[0]",
            ),
            (lambda c: c.update(base={"mode": "copy"}), invalid, "cockpit.base"),
            (
                lambda c: c.update(base={"mode": "generate", "target_triangles": 11}),
                invalid,
                "cockpit.base.target_triangles",
            ),
            (
                lambda c: c.update(base={"mode": "generate", "stock_eye": [0, 1, 0]}),
                invalid,
                "cockpit.base",
            ),
            (lambda c: c.update(base={"mode": "stock"}), invalid, "cockpit.base"),
            (
                lambda c: c.update(base={"mode": "stock", "stock_eye": [0, float("inf"), 0]}),
                invalid,
                "cockpit.base.stock_eye",
            ),
            (
                lambda c: c.update(base={"mode": "stock", "stock_eye": [0, 1, 0], "scale": 0}),
                invalid,
                "cockpit.base.scale",
            ),
            (
                lambda c: c.update(cage="x", base={"mode": "stock", "stock_eye": [0, 1, 0]}),
                invalid,
                "cockpit.cage",
            ),
            # An authored base in the cockpit's own file must select its meshes.
            (lambda c: c.update(base={"mode": "authored"}), invalid, "cockpit.base"),
        ]
        for mutate, code, context in cases:
            with self.subTest(code=code, context=context):
                self.refused(mutate, code, context)

    def test_output_names_and_cage(self):
        naming = "cockpit-name-invalid"
        frame = "cockpit material Frame"
        # BWTEX1 image names hold 31 bytes; marks would allow 64.
        long_name = "walker_" + "x" * 25
        self.refused(lambda c: c["materials"]["Frame"].update(output_name=long_name), naming, frame)
        self.refused(lambda c: c["materials"]["Frame"].update(output_name="frame"), naming, frame)
        self.refused(lambda c: c["materials"]["Frame"].update(output_name="walker_a@b"), naming)
        self.refused(
            lambda c: c["materials"]["Frame"].update(output_name="walker_cpit_glass"), naming
        )
        # A source name without output_name is its own output name.
        self.refused(lambda c: c["materials"]["Frame"].pop("output_name"), naming, frame)
        self.refused(lambda c: c.update(cage="Grill"), naming, "cockpit.cage")
        self.refused(lambda c: c.update(cage="bad/name"), naming, "cockpit.cage")
        self.assertEqual(core.cockpit_cage(self.project), "walker_cage")

    def test_one_role_per_material(self):
        conflict = "cockpit-role-conflict"
        self.refused(lambda c: c["glass"].append("Screen"), conflict, "cockpit material Screen")
        self.refused(lambda c: c["glass"].append("Missing"), conflict, "cockpit material Missing")
        self.refused(
            lambda c: c.update(damage=[{"material": "Canopy", "piece": "crack01"}]),
            conflict,
            "cockpit material Canopy",
        )

    def test_lod_outputs_do_not_change_with_a_cockpit_section(self):
        project, scene = fixture()
        (self.root / "scene.json").write_text(json.dumps(scene))
        (self.root / "plain.json").write_text(json.dumps(project))
        project["cockpit"] = cockpit_section()
        (self.root / "with.json").write_text(json.dumps(project))
        convert(self.root / "plain.json", self.root / "plain")
        convert(self.root / "with.json", self.root / "with")
        for name in ("walker-lod0.bwmesh", "walker-lod0.bwtex", "walker-lod1.bwmesh"):
            self.assertEqual(
                (self.root / "plain" / name).read_bytes(), (self.root / "with" / name).read_bytes()
            )
        # convert() still validates the section.
        project["cockpit"]["glass"] = []
        (self.root / "bad.json").write_text(json.dumps(project))
        with self.assertRaisesRegex(ConversionError, "cockpit-section-invalid"):
            convert(self.root / "bad.json", self.root / "bad")

    def test_schema_describes_the_section(self):
        schema = json.loads(
            (REPO / "docs/packs/schemas/mech-model-project-v1.schema.json").read_text("utf-8")
        )
        self.assertEqual(schema["properties"]["cockpit"], {"$ref": "#/$defs/cockpit"})
        self.assertEqual(
            schema["$defs"]["cockpit"]["required"], ["source", "materials", "glass", "base"]
        )


if __name__ == "__main__":
    unittest.main()
