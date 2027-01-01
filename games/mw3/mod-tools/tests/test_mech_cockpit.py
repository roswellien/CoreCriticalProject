"""MIT, synthetic fixtures only: the mech model project's cockpit section and its converter.

No Blender, game installation or donor media. Optional environment-gated tests:
MW3_CONVERTER_READER (mw3prepared_checks), MW3_CONVERTER_BLENDER (Blender 4.2-5.x) and
MW3_COCKPIT_STOCK (a folder with your own decoded mech_orion_hud.flt.json and
mech_orion.flt.json; nothing from it is written anywhere but a temporary folder).
"""

import copy
import hashlib
import json
import math
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from mech_model_converter import ConversionError, cockpit, cockpit_base, convert, core
from mech_model_converter.data import CockpitError, identity, multiply, point
from mech_model_converter.glb import Glb
from test_mech_model_converter import fixture, glb_bytes, glb_fixture

REPO = Path(__file__).resolve().parents[4]
# Generated Bastion motion clips, and how far their floats may differ between platforms.
# 1e-6 is far below anything visible in a pose and far above last-digit libm differences.
MOTION_FOLDER = Path("payload/mod/zbd/motion")
MOTION_FLOAT_TOLERANCE = 1e-6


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


def triangle(points, material, name="Cockpit", normal=None):
    """One normalized-scene object: a triangle with its face normal unless one is given."""
    if normal is None:
        a, b, c = points
        ab = [b[k] - a[k] for k in range(3)]
        ac = [c[k] - a[k] for k in range(3)]
        normal = [
            ab[1] * ac[2] - ab[2] * ac[1],
            ab[2] * ac[0] - ab[0] * ac[2],
            ab[0] * ac[1] - ab[1] * ac[0],
        ]
    uvs = ([0, 0], [1, 0], [0, 1])
    vertices = [
        {"position": list(p), "normal": list(normal), "uv": list(uv), "weights": []}
        for p, uv in zip(points, uvs)
    ]
    return {"name": name, "material": material, "vertices": vertices}


def cockpit_scene(eye=(0.0, 0.0, 0.0)):
    """Identity-torso scene: frame, canopy and screen triangles around the eye."""
    return {
        "version": 1,
        "objects": [
            triangle([(1, 0, 0), (0, 1, 0), (0, 0, 1)], "Frame"),
            triangle([(2, -1, -1), (2, 1, -1), (2, 0, 1)], "Canopy"),
            triangle([(1, -1, 0), (1, 0, 0), (1, -1, 1)], "Screen"),
        ],
        "markers": {"cockpit_eye": list(eye)},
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
            (
                lambda c: c["materials"]["Frame"].update(image="x.png"),
                invalid,
                "cockpit material Frame",
            ),
            (
                lambda c: c["materials"]["Frame"].update(color=[2, 0, 0]),
                invalid,
                "cockpit material Frame",
            ),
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


class CockpitHdTests(unittest.TestCase):
    def setUp(self):
        self.project, _ = fixture()
        self.project["cockpit"] = cockpit_section()
        core._project(self.project)

    def convert(self, scene=None, project=None):
        return cockpit.hd_cockpit(project or self.project, scene or cockpit_scene(), Path("."))

    def test_axis_map_matches_the_runtime(self):
        header = (
            REPO / "runtime/mw3-re/src/frontend/core_critical/renderer/donor_retarget.hpp"
        ).read_text("utf-8")
        match = re.search(r"inline Mat axis\(\) \{ return \{([^}]*)\}; \}", header)
        self.assertIsNotNone(match)
        values = [float(v) for v in match.group(1).split(",")]
        self.assertEqual(values, cockpit.NATIVE_TO_DONOR)
        self.assertEqual(multiply(cockpit.DONOR_TO_NATIVE, cockpit.NATIVE_TO_DONOR), identity())

    def test_world_rest_pose_to_torso_space(self):
        # Hand-computed: N maps source (4, 5, 6) to donor (-11, -6, 13) (axes -Z,-X,+Y,
        # units 2, offset 1,2,3). The torso rest is a 90 degree turn about donor +Z at
        # (1, 2, 3); undoing it gives (-8, 12, 10); native axes (-y, z, -x) = (-12, 10, 8).
        project = copy.deepcopy(self.project)
        project["normalization"] = {"axes": ["-Z", "-X", "+Y"], "units": 2, "offset": [1, 2, 3]}
        torso = next(r for r in project["rig"]["references"] if r["name"] == "torso")
        torso["rest"] = [0, -1, 0, 1, 1, 0, 0, 2, 0, 0, 1, 3, 0, 0, 0, 1]
        transform = cockpit.torso_transform(project)
        for actual, expected in zip(point(transform, [4, 5, 6]), [-12, 10, 8]):
            self.assertAlmostEqual(actual, expected, places=9)
        # Source +Y is donor +Z after N; the turn keeps it; native +Y.
        direction = cockpit._direction(transform, [0, 1, 0], "test")
        for actual, expected in zip(direction, [0, 1, 0]):
            self.assertAlmostEqual(actual, expected, places=9)
        scene = cockpit_scene(eye=(4, 5, 6))
        hd = self.convert(scene, project)
        for actual, expected in zip(hd.eye, [-12, 10, 8]):
            self.assertAlmostEqual(actual, expected, places=6)

    def test_mirrored_normalization_swaps_winding(self):
        plain = self.convert().triangles["Frame"]
        project = copy.deepcopy(self.project)
        project["normalization"]["axes"] = ["+X", "+Y", "-Z"]
        mirrored = self.convert(project=project).triangles["Frame"]
        # Identity torso: native = (-y, z, -x) of the donor point.
        self.assertEqual(
            [c[0] for c in plain], [[-0.0, 0.0, -1.0], [-1.0, 0.0, -0.0], [-0.0, 1.0, -0.0]]
        )
        self.assertEqual(
            [c[0] for c in mirrored], [[-0.0, 0.0, -1.0], [-0.0, -1.0, -0.0], [-1.0, -0.0, -0.0]]
        )

    def test_bwmesh2_textures_and_marks(self):
        hd = self.convert()
        batches, bindings, images = cockpit.check_hd(hd)
        self.assertEqual(
            [(owner, visibility, len(corners)) for owner, visibility, corners in batches],
            [
                ("cockpit", "walker_cpit_frame", 3),
                ("cockpit", "walker_cpit_glass", 3),
                ("cockpit", "walker_cpit_screen0", 3),
            ],
        )
        self.assertEqual(bindings, [0, 1, 2])
        self.assertEqual([image[0] for image in images], [b[1] for b in batches])
        self.assertEqual(
            hd.marks,
            {
                "version": 1,
                "glass": ["walker_cpit_glass"],
                "screens": [{"slot": 0, "material": "walker_cpit_screen0"}],
            },
        )
        self.assertEqual(hd.mesh[:8], b"BWMESH2\0")
        self.assertEqual(struct.unpack_from("<I", hd.mesh, 8), (3,))
        with patch.object(core, "MAX_CORNERS", 3):
            scene = cockpit_scene()
            scene["objects"].append(triangle([(1, 0, 1), (0, 1, 1), (0, 0, 2)], "Frame"))
            self.assertEqual(len(cockpit.read_mesh2(self.convert(scene).mesh)), 4)
        with patch.object(core, "MAX_BATCHES", 2), self.assertRaises(CockpitError) as raised:
            self.convert()
        self.assertEqual(raised.exception.code, "cockpit-limit")

    def test_scene_refusals(self):
        def refused(mutate, code):
            scene = cockpit_scene()
            mutate(scene)
            with self.assertRaises(CockpitError) as raised:
                self.convert(scene)
            self.assertEqual(raised.exception.code, code, str(raised.exception))

        refused(lambda s: s.pop("markers"), "cockpit-eye-missing")
        refused(lambda s: s["markers"].update(other=[0, 0, 0]), "cockpit-geometry-invalid")
        refused(lambda s: s["objects"].pop(), "cockpit-mark-unused")
        refused(lambda s: s["objects"][0].update(material="Steel"), "cockpit-material-unmapped")
        refused(
            lambda s: s["objects"][0]["vertices"][0].update(normal=[0, 0, 0]),
            "cockpit-geometry-invalid",
        )
        refused(lambda s: s["objects"][0]["vertices"].pop(), "cockpit-geometry-invalid")
        project = copy.deepcopy(self.project)
        project["cockpit"]["objects"] = ["Other"]
        with self.assertRaises(CockpitError) as raised:
            self.convert(project=project)
        self.assertEqual(raised.exception.code, "cockpit-source-invalid")

    def test_eye_text_and_definition_line(self):
        texts, values = cockpit.format_eye([-0.0, 0.019999999999999574, -1.2345678])
        self.assertEqual(texts, ["0.0", "0.02", "-1.234568"])
        self.assertEqual(values[1], struct.unpack("<f", struct.pack("<f", 0.02))[0])
        self.assertEqual(
            cockpit.definition_line(texts),
            '"camera" ("attach" ("desired_pos" (0.0 0.02 -1.234568)))',
        )
        self.assertEqual(cockpit.format_eye([1e-7, 2, 1e-6])[0], ["0.0", "2.0", "0.000001"])

    def test_stock_mode_fits_the_stock_eye(self):
        project = copy.deepcopy(self.project)
        project["cockpit"]["base"] = {"mode": "stock", "stock_eye": [0, 1.75, 0], "scale": 2}
        scene = cockpit_scene(eye=(1, 0, 0))
        hd = self.convert(scene, project)
        self.assertEqual(hd.eye, [0.0, 1.75, 0.0])
        # Source (1, 0, 0) is native (0, 0, -1); the frame corner (0, 1, 0) is native
        # (-1, 0, 0): one unit to the side of the eye, two after scaling.
        self.assertEqual(hd.offset, [0.0, 1.75, 1.0])
        frame = hd.triangles["Frame"]
        self.assertEqual(frame[0][0], [0.0, 1.75, 0.0])
        for actual, expected in zip(frame[1][0], [-2.0, 1.75, 2.0]):
            self.assertAlmostEqual(actual, expected)

    def test_glb_markers(self):
        document, binary = glb_fixture()
        document["nodes"].append({"name": "cockpit_eye", "translation": [1, 2, 3]})
        document["scenes"][0]["nodes"].append(2)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "eye.glb"
            path.write_bytes(glb_bytes(document, binary))
            self.assertEqual(Glb(path).markers("cockpit_eye"), [[1.0, 2.0, 3.0]])
            self.assertEqual(Glb(path).markers("missing"), [])
            document["nodes"].append({"name": "cockpit_eye"})
            document["scenes"][0]["nodes"].append(3)
            path.write_bytes(glb_bytes(document, binary))
            self.assertEqual(len(Glb(path).markers("cockpit_eye")), 2)

    @unittest.skipUnless(
        os.environ.get("MW3_CONVERTER_READER"), "set MW3_CONVERTER_READER for native round trip"
    )
    def test_native_reader_reads_the_cockpit(self):
        hd = self.convert()
        with tempfile.TemporaryDirectory() as folder:
            mesh, textures = Path(folder) / "c.bwmesh", Path(folder) / "c.bwtex"
            mesh.write_bytes(hd.mesh)
            textures.write_bytes(hd.textures)
            command = [os.environ["MW3_CONVERTER_READER"], "--check", str(mesh), str(textures)]
            result = subprocess.run(command, capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("BWMESH2: 3 batches; BWTEX1: 3 images", result.stdout)
            mesh.write_bytes(hd.mesh[:-1])
            broken = subprocess.run(command, capture_output=True, text=True, check=False)
            self.assertNotEqual(broken.returncode, 0)

    @unittest.skipUnless(
        os.environ.get("MW3_COCKPIT_STOCK"), "set MW3_COCKPIT_STOCK for the stock round trip"
    )
    def test_stock_cockpit_round_trip(self):
        """Place the Orion cockpit in donor world the way the runtime would and convert it back.

        Pins the axis signs against real data; reads your own decoded files only.
        """
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "muzzle-marker-studio"))
        from build_firepoint_pack import local_frame

        stock = Path(os.environ["MW3_COCKPIT_STOCK"])
        controller = json.loads((stock / "mech_orion.flt.json").read_text("utf-8"))
        hud = json.loads((stock / "mech_orion_hud.flt.json").read_text("utf-8"))
        nodes = controller["nodes"]
        names = [node["name"] for node in nodes]

        def world(index):
            pose = local_frame(nodes[index])
            while nodes[index]["parent_indices"]:
                index = nodes[index]["parent_indices"][0]
                pose = local_frame(nodes[index]) @ pose
            return [float(v) for v in pose.flatten()]

        torso_native = world(names.index("torso"))
        hip_native = world(names.index("hip"))
        axis = cockpit.NATIVE_TO_DONOR
        inverse_axis = cockpit.DONOR_TO_NATIVE
        torso_donor = multiply(multiply(axis, torso_native), inverse_axis)
        place = multiply(axis, torso_native)  # cockpit root space -> donor world
        objects, natives, window = [], [], []
        for node in hud["nodes"]:
            if node["model_index"] is None or node["model_index"] < 0:
                continue
            model = hud["models"][node["model_index"]]
            vertices = [[v["x"], v["y"], v["z"]] for v in model["vertices"]]
            for polygon in model["polygons"]:
                ring = [vertices[i] for i in polygon["vertex_indices"]]
                for k in range(1, len(ring) - 1):
                    native = [ring[0], ring[k], ring[k + 1]]
                    ab = [native[1][a] - native[0][a] for a in range(3)]
                    ac = [native[2][a] - native[0][a] for a in range(3)]
                    cross = [
                        ab[1] * ac[2] - ab[2] * ac[1],
                        ab[2] * ac[0] - ab[0] * ac[2],
                        ab[0] * ac[1] - ab[1] * ac[0],
                    ]
                    if math.sqrt(sum(c * c for c in cross)) < 1e-9:
                        continue
                    donor = [point(place, p) for p in native]
                    normal = point(place, cross, direction=True)
                    objects.append(triangle(donor, "Frame", normal=normal))
                    natives.append(native)
                    # The crack and ding marks sit on the front pane (the g<n> window
                    # node itself wraps round the sides and back of the canopy).
                    if node["name"].startswith(("crack", "ding")):
                        window.extend(native)
        project = copy.deepcopy(self.project)
        torso = next(r for r in project["rig"]["references"] if r["name"] == "torso")
        torso["rest"] = torso_donor
        project["cockpit"]["glass"] = ["Frame"]
        project["cockpit"].pop("screens")
        eye_native = [0.0, 1.75, 0.0]  # the stock Orion definition's eye
        scene = {
            "version": 1,
            "objects": objects,
            "markers": {"cockpit_eye": point(place, eye_native)},
        }
        hd = self.convert(scene, project)
        converted = hd.triangles["Frame"]
        self.assertEqual(len(converted), 3 * len(natives))
        for index, triangle_native in enumerate(natives):
            for corner in range(3):
                for axis_index in range(3):
                    self.assertAlmostEqual(
                        converted[3 * index + corner][0][axis_index],
                        triangle_native[corner][axis_index],
                        delta=1e-5,
                    )
        self.assertEqual(cockpit.format_eye(hd.eye)[0], ["0.0", "1.75", "0.0"])
        # Independent of the conversion: the front-pane marks lie forward (native -z) of
        # the eye, and in donor world forward (+x) of the torso origin and above the hip.
        self.assertTrue(window)
        self.assertLess(sum(p[2] for p in window) / len(window), eye_native[2])
        window_donor = [point(place, p) for p in window]
        self.assertGreater(min(p[0] for p in window_donor), torso_donor[3])
        hip_donor = point(axis, [hip_native[3], hip_native[7], hip_native[11]])
        self.assertGreater(min(p[2] for p in window_donor), hip_donor[2])


class CockpitSceneLoadTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.project, _ = fixture()
        self.project["cockpit"] = cockpit_section()
        self.project_path = self.root / "project.json"

    def load(self, source, selector="cockpit", blender=None, config=None):
        self.project_path.write_text(json.dumps(self.project))
        work = self.root / "work"
        work.mkdir(exist_ok=True)
        return cockpit.load_scene(
            self.project_path, source, config or {}, selector, blender, work, core.Budget()
        )

    def test_json_scene_and_base_markers(self):
        (self.root / "cockpit.json").write_text(json.dumps(cockpit_scene(eye=(1, 2, 3))))
        scene, glb = self.load("cockpit.json")
        self.assertIsNone(glb)
        self.assertEqual(scene["markers"], {"cockpit_eye": [1, 2, 3]})
        # An authored base's markers are ignored: the eye comes from the HD cockpit only.
        scene, _ = self.load("cockpit.json", selector="cockpit-base")
        self.assertNotIn("markers", scene)
        with self.assertRaises(CockpitError) as raised:
            self.load("missing.json")
        self.assertEqual(raised.exception.code, "cockpit-source-invalid")

    def test_glb_eye_marker(self):
        document, binary = glb_fixture()
        document["materials"][0]["name"] = "Frame"
        document["nodes"].append({"name": "cockpit_eye", "translation": [1, 2, 3]})
        document["scenes"][0]["nodes"].append(2)
        (self.root / "cockpit.glb").write_bytes(glb_bytes(document, binary))
        scene, glb = self.load("cockpit.glb")
        self.assertIsNotNone(glb)
        self.assertEqual(scene["markers"], {"cockpit_eye": [1.0, 2.0, 3.0]})
        document["nodes"].append({"name": "cockpit_eye"})
        document["scenes"][0]["nodes"].append(3)
        (self.root / "cockpit.glb").write_bytes(glb_bytes(document, binary))
        with self.assertRaises(CockpitError) as raised:
            self.load("cockpit.glb")
        self.assertEqual(raised.exception.code, "cockpit-eye-ambiguous")

    def test_blender_launch_is_offline_and_versioned(self):
        executable = self.root / "blender.exe"
        executable.touch()
        (self.root / "cockpit.blend").touch()
        launches = []

        def run(command, **kwargs):
            launches.append(command)
            if "--version" in command:
                return subprocess.CompletedProcess(command, 0, "Blender 5.2.2\n", "")
            scene_argument = str((self.root / "cockpit.blend").resolve())
            self.assertLess(command.index("--offline-mode"), command.index(scene_argument))
            self.assertLess(command.index("--disable-autoexec"), command.index(scene_argument))
            Path(command[-1]).write_text(json.dumps(cockpit_scene()))
            return subprocess.CompletedProcess(command, 0)

        with patch.object(core.subprocess, "run", run):
            self.load("cockpit.blend", blender=executable)
            self.load("cockpit.blend", selector="cockpit-base", blender=executable)
        # One version check per output, then one extraction per selection.
        self.assertEqual(len(launches), 3)
        self.assertEqual([launch[-2] for launch in launches[1:]], ["cockpit", "cockpit-base"])
        with self.assertRaises(CockpitError) as raised:
            self.load("cockpit.blend")
        self.assertEqual(raised.exception.code, "cockpit-source-invalid")
        with (
            patch.object(
                core.subprocess,
                "run",
                return_value=subprocess.CompletedProcess([], 0, "Blender 4.1.0", ""),
            ),
            tempfile.TemporaryDirectory() as fresh,
            self.assertRaisesRegex(ConversionError, "supported Blender"),
        ):
            core.blender_scene(
                executable, self.root / "cockpit.blend", self.project_path, "cockpit", fresh, "x"
            )

    @unittest.skipUnless(
        os.environ.get("MW3_CONVERTER_BLENDER"), "set MW3_CONVERTER_BLENDER for Blender extraction"
    )
    def test_blender_cockpit_and_eye_marker(self):
        blender = os.environ["MW3_CONVERTER_BLENDER"]
        script = self.root / "scene.py"
        script.write_text("""import bpy
from pathlib import Path
here = Path(__file__).parent
bpy.ops.wm.read_factory_settings(use_empty=True)
cockpit = bpy.data.collections.new('Cockpit'); bpy.context.scene.collection.children.link(cockpit)
mesh = bpy.data.meshes.new('Frame'); mesh.from_pydata([(1,0,0),(0,1,0),(0,0,1)], [], [(0,1,2)])
mesh.uv_layers.new(); mesh.materials.append(bpy.data.materials.new('Frame'))
frame = bpy.data.objects.new('Frame', mesh); cockpit.objects.link(frame)
other = bpy.data.objects.new('Exterior', mesh.copy()); bpy.context.collection.objects.link(other)
armature = bpy.data.armatures.new('Rig'); rig = bpy.data.objects.new('Rig', armature)
bpy.context.collection.objects.link(rig); bpy.context.view_layer.objects.active = rig
bpy.ops.object.mode_set(mode='EDIT'); bone = armature.edit_bones.new('torso')
bone.head = (0, 0, 2); bone.tail = (0, 0, 3); bpy.ops.object.mode_set(mode='OBJECT')
rig.pose.bones['torso'].location = (5, 0, 0)
eye = bpy.data.objects.new('cockpit_eye', None); bpy.context.collection.objects.link(eye)
eye.parent = rig; eye.parent_type = 'BONE'; eye.parent_bone = 'torso'
eye.location = (0.25, -1, 0.5)
bpy.ops.wm.save_as_mainfile(filepath=str(here / 'cockpit.blend'))
bpy.data.objects.remove(eye)
wrong = bpy.data.objects.new('cockpit_eye', mesh.copy()); bpy.context.collection.objects.link(wrong)
bpy.ops.wm.save_as_mainfile(filepath=str(here / 'wrong.blend'))
""")
        command = [blender, "--background", "--factory-startup", "--disable-autoexec"]
        command += ["--python-exit-code", "1", "--python", str(script)]
        result = subprocess.run(command, capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.project["cockpit"].update(source="cockpit.blend", collection="Cockpit")
        scene, _ = self.load("cockpit.blend", blender=blender, config=self.project["cockpit"])
        self.assertEqual([obj["name"] for obj in scene["objects"]], ["Frame"])
        eye = scene["markers"]["cockpit_eye"]
        # Read in the rest pose: the posed bone's 5-unit shift along X must not move it.
        self.assertEqual(len(eye), 3)
        self.assertTrue(all(math.isfinite(v) for v in eye))
        self.assertAlmostEqual(eye[0], 0.25, places=5)
        with self.assertRaises(CockpitError) as raised:
            self.load("wrong.blend", blender=blender)
        self.assertEqual(raised.exception.code, "cockpit-eye-ambiguous")


WHITE = [{"Colored": {"color": {"r": 255, "g": 255, "b": 255}, "alpha": 255}}]


class CockpitBaseTests(unittest.TestCase):
    def setUp(self):
        self.project, _ = fixture()
        self.project["cockpit"] = cockpit_section()
        core._project(self.project)

    def build(self, scene=None, project=None, materials=WHITE, overlays=None, base_scene=None):
        project = project or self.project
        core._project(project)
        hd = cockpit.hd_cockpit(project, scene or cockpit_scene(), Path("."))
        base = cockpit_base.native_base(
            project,
            hd,
            Path("."),
            materials=materials,
            overlays=overlays,
            base_scene=base_scene,
            budget=core.Budget(),
        )
        return hd, base

    def check(self, hd, base, project=None):
        project = project or self.project
        cockpit_base.check_base(
            base.tree,
            base.materials,
            base.images,
            hd.marks,
            project["model"],
            core.cockpit_cage(project),
            base.first_material,
        )

    def node(self, base, name):
        names = [node["name"] for node in base.tree["nodes"]]
        return base.tree["nodes"][names.index(name)]

    def test_tree_materials_and_images(self):
        hd, base = self.build()
        self.check(hd, base)
        names = [node["name"] for node in base.tree["nodes"]]
        self.assertEqual(names[:4], ["walker_cage", "grill", "dbase", "g1"])
        self.assertEqual(
            names[4:13],
            ["crack01", "crack02", "crack03", "hcrack01", "hcrack02", "hcrack03"]
            + ["ding01", "ding02", "ding03"],
        )
        self.assertEqual(names[13:], ["cpit_ania"])
        for node in base.tree["nodes"]:
            self.assertEqual(node["data"]["Object3d"]["transform"], "Initial")
            self.assertTrue(node["flags"]["active"])
        for piece in ("hcrack01", "hcrack02", "hcrack03"):
            self.assertEqual(self.node(base, piece)["model_index"], -1)
        self.assertEqual(self.node(base, "cpit_ania")["parent_indices"], [names.index("dbase")])
        # The input table keeps its indices; the base appends after it.
        self.assertEqual(base.materials[0], WHITE[0])
        self.assertEqual(base.first_material, 1)
        appended = [m["Textured"]["texture_name"] for m in base.materials if "Textured" in m]
        self.assertEqual(appended, ["walker_g0", "walker_ck", "walker_dg", "walker_s0"])
        # The glass is a Textured pane with its own see-through picture: a Colored
        # material's alpha is dropped on the geometry path.
        self.assertFalse(any(m.get("Colored", {}).get("alpha", 255) != 255 for m in base.materials))
        glass_alpha = base.images["walker_g0"][16 + 64 * 2 :]
        self.assertEqual(set(glass_alpha), {cockpit_base.GLASS_ALPHA})
        glass = base.tree["models"][self.node(base, "g1")["model_index"]]
        self.assertTrue(all(p["uvs_ptr"] == 1 for p in glass["polygons"]))
        # zimg flags: glass, crack and ding carry kAlpha so the 3D paths use their alpha.
        for name in ("walker_g0", "walker_ck", "walker_dg"):
            self.assertEqual(struct.unpack_from("<I", base.images[name])[0], 11)
        self.assertEqual(struct.unpack_from("<I", base.images["walker_s0"])[0], 1)
        # Box flags: bbox_model on nodes with a model, bbox_child on nodes with a boxed
        # child, bbox_node on either (a node without them is never drawn).
        flags = {node["name"]: node["flags"] for node in base.tree["nodes"]}
        self.assertEqual(
            flags["walker_cage"],
            {"active": True, "bbox_child": True, "bbox_node": True, "tree_valid": True},
        )
        self.assertEqual(
            flags["g1"],
            {
                "active": True,
                "bbox_child": True,
                "bbox_model": True,
                "bbox_node": True,
                "tree_valid": True,
            },
        )
        self.assertEqual(
            flags["crack01"],
            {"active": True, "bbox_model": True, "bbox_node": True, "tree_valid": True},
        )
        self.assertEqual(flags["hcrack01"], {"active": True, "tree_valid": True})
        self.assertEqual(
            base.overlays["images"],
            [
                {"name": name, "file": f"images/{name}.zimg"}
                for name in ("walker_g0", "walker_ck", "walker_dg", "walker_s0")
            ],
        )
        crack = base.tree["models"][self.node(base, "crack01")["model_index"]]
        polygon = crack["polygons"][0]
        self.assertEqual(len(polygon["materials"][0]["uv_coords"]), 4)
        self.assertEqual(polygon["uvs_ptr"], 1)

    def test_native_image_names_fit_twenty_bytes(self):
        project = copy.deepcopy(self.project)
        project["model"] = "abcdefghijklmno"
        for material in project["cockpit"]["materials"].values():
            material["output_name"] = material["output_name"].replace("walker", "abcdefghijklmno")
        hd, base = self.build(project=project)
        self.check(hd, base, project)
        self.assertEqual(max(len(name) for name in base.images), 18)

    def test_crack_quad_follows_the_hd_decal_layout(self):
        import numpy as np

        hd, base = self.build()
        # Independently evaluated decal_frame/decal_matrix (prepared_cockpits.cpp) for slot 0.
        glass = np.array([c[0] for c in hd.triangles["Canopy"]])
        a, b, c = glass
        centroid = (a + b + c) / 3
        normal = -centroid / np.linalg.norm(centroid)  # the eye is the origin
        right = np.cross([0, 1, 0], normal)
        right /= np.linalg.norm(right)
        up = np.cross(normal, right)
        offsets = glass - centroid
        extent = min(np.ptp(np.append(offsets @ right, 0)), np.ptp(np.append(offsets @ up, 0)))
        size = 0.4 * extent
        centre = centroid + normal * (0.02 * size + 0.002)
        centre += (right * -0.55 + up * 0.30) * 0.4 * extent
        crack = base.tree["models"][self.node(base, "crack01")["model_index"]]
        corners = np.array([[v["x"], v["y"], v["z"]] for v in crack["vertices"]])
        np.testing.assert_allclose(corners.mean(axis=0), centre, atol=2e-6)
        np.testing.assert_allclose(np.ptp(corners @ right), size, atol=2e-6)

    def test_decal_constants_match_the_runtime(self):
        folder = REPO / "runtime/mw3-re/src/frontend/core_critical"
        header = (folder / "prepared_cockpits.hpp").read_text("utf-8")
        source = (folder / "prepared_cockpits.cpp").read_text("utf-8")

        def constant(name):
            match = re.search(rf"{name} = ([0-9.]+);", header)
            self.assertIsNotNone(match, name)
            return float(match.group(1))

        self.assertEqual(constant("kCrackDecalFraction"), cockpit_base.CRACK_DECAL_FRACTION)
        self.assertEqual(constant("kDingDecalFraction"), cockpit_base.DING_DECAL_FRACTION)
        self.assertEqual(constant("kDecalPlacementFraction"), cockpit_base.DECAL_PLACEMENT_FRACTION)
        offsets = re.search(r"kDecalSlotOffsets\{\{(.*?)\}\};", source, re.S)
        self.assertIsNotNone(offsets)
        pairs = re.findall(r"\{(-?[0-9.]+), (-?[0-9.]+)\}", offsets.group(1))
        self.assertEqual(
            tuple((float(x), float(y)) for x, y in pairs), cockpit_base.DECAL_SLOT_OFFSETS
        )
        self.assertIn("const double lift = 0.02 * size + 0.002;", source)
        self.assertIn("cos_10_degrees = 0.98480775301220806", source)

    def test_budget_and_edge_cases(self):
        project = copy.deepcopy(self.project)
        project["cockpit"]["base"]["target_triangles"] = 12
        scene = cockpit_scene()
        for index in range(4):
            label = f"Part{index}"
            project["cockpit"]["materials"][label] = {
                "color": [0.5, 0.5, 0.5],
                "output_name": f"walker_part{index}",
            }
            for k in range(4):
                z = index + k * 0.1
                scene["objects"].append(triangle([(1, 0, z), (0, 1, z), (0, 0, z + 1)], label))
        with self.assertRaises(CockpitError) as raised:
            self.build(scene, project)
        self.assertEqual(raised.exception.code, "cockpit-base-budget")
        # Every HD material has a role: dbase has no model, and the base is still valid.
        scene = cockpit_scene()
        scene["objects"].pop(0)
        hd, base = self.build(scene)
        self.check(hd, base)
        self.assertEqual(self.node(base, "dbase")["model_index"], -1)
        # A closed screen (normals cancel) faces the eye instead.
        scene = cockpit_scene()
        flipped = triangle([(1, -1, 0), (1, -1, 1), (1, 0, 0)], "Screen")
        scene["objects"].append(flipped)
        hd, base = self.build(scene)
        self.check(hd, base)
        quad = base.tree["models"][self.node(base, "cpit_ania")["model_index"]]
        corners = [[v[axis] for axis in "xyz"] for v in quad["vertices"]]
        a, b, c = corners[0], corners[1], corners[2]
        winding = [
            (b[1] - a[1]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[1] - a[1]),
            (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2]),
            (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]),
        ]
        centre = [sum(p[axis] for p in corners) / 4 for axis in range(3)]
        toward_eye = [hd.eye[axis] - centre[axis] for axis in range(3)]
        self.assertGreater(sum(winding[k] * toward_eye[k] for k in range(3)), 0)
        # The eye on the glass centroid has no decal frame.
        with self.assertRaises(CockpitError) as raised:
            self.build(cockpit_scene(eye=(2, 0, -1 / 3)))
        self.assertEqual(raised.exception.code, "cockpit-geometry-invalid")

    def test_authored_base(self):
        project = copy.deepcopy(self.project)
        project["cockpit"]["base"] = {
            "mode": "authored",
            "source": "low.json",
            "target_triangles": 12,
        }
        project["cockpit"]["materials"]["Low paint"] = {
            "color": [1, 0, 0],
            "output_name": "walker_low",
        }
        base_scene = {
            "version": 1,
            "objects": [
                triangle([(1, 0, 0), (0, 1, 0), (0, 0, 1)], "Low paint", name="Low"),
                triangle([(2, -1, -1), (2, 1, -1), (2, 0, 1)], "Canopy", name="Low"),
            ],
        }
        hd, base = self.build(project=project, base_scene=base_scene)
        self.check(hd, base, project)
        self.assertIn(
            {"Colored": {"color": {"r": 255, "g": 0, "b": 0}, "alpha": 255}}, base.materials
        )
        base_scene["objects"].append(triangle([(1, -1, 0), (1, 0, 0), (1, -1, 1)], "Screen"))
        with self.assertRaises(CockpitError) as raised:
            self.build(project=project, base_scene=base_scene)
        self.assertEqual(raised.exception.code, "cockpit-base-invalid")
        base_scene["objects"].pop()
        for _ in range(12):
            base_scene["objects"].append(triangle([(1, 0, 0), (0, 1, 0), (0, 0, 1)], "Low paint"))
        with self.assertRaises(CockpitError) as raised:
            self.build(project=project, base_scene=base_scene)
        self.assertEqual(raised.exception.code, "cockpit-base-budget")

    def test_inputs(self):
        translucent = {"Colored": {"color": {"r": 77, "g": 77, "b": 89}, "alpha": 10}}
        textured = {"Textured": {"texture_name": "walker_paint", "ptr": 1}}
        hd, base = self.build(materials=[textured, translucent])
        self.assertEqual(base.materials[:2], [textured, translucent])
        self.assertEqual(base.first_material, 2)
        for bad in ([{"Shiny": {}}], [{"Textured": {"texture_name": "walker_paint", "ptr": 0}}]):
            with self.subTest(materials=bad), self.assertRaises(CockpitError) as raised:
                self.build(materials=bad)
            self.assertEqual(raised.exception.code, "cockpit-base-invalid")
        clash = {"version": 1, "images": [{"name": "WALKER_CK", "file": "x.zimg"}]}
        with self.assertRaises(CockpitError) as raised:
            self.build(overlays=clash)
        self.assertEqual(raised.exception.code, "cockpit-base-invalid")
        kept = {"version": 1, "sounds": [{"name": "s"}], "images": [{"name": "icon", "file": "i"}]}
        _, base = self.build(overlays=kept)
        self.assertEqual(base.overlays["sounds"], [{"name": "s"}])
        self.assertEqual(base.overlays["images"][0], {"name": "icon", "file": "i"})

    def test_self_check_refuses_broken_trees(self):
        hd, base = self.build()
        marks = dict(hd.marks, damage=[{"material": "walker_x", "piece": "hcrack02"}])

        def refused(mutate):
            tree = copy.deepcopy(base.tree)
            materials = copy.deepcopy(base.materials)
            mutate(tree, materials)
            with self.assertRaises(CockpitError) as raised:
                cockpit_base.check_base(
                    tree, materials, base.images, marks, "walker", "walker_cage", 1
                )
            self.assertEqual(raised.exception.code, "cockpit-self-check")

        def drop_hcrack(tree, materials):
            tree["nodes"][self.index(tree, "hcrack02")]["name"] = "other"

        def hide_g1(tree, materials):
            tree["nodes"][self.index(tree, "g1")]["flags"]["active"] = False

        def share_screen(tree, materials):
            screen = tree["models"][tree["nodes"][self.index(tree, "cpit_ania")]["model_index"]]
            crack = tree["models"][tree["nodes"][self.index(tree, "crack01")]["model_index"]]
            crack["polygons"][0]["materials"][0]["material_index"] = screen["polygons"][0][
                "materials"
            ][0]["material_index"]

        def no_uvs(tree, materials):
            crack = tree["models"][tree["nodes"][self.index(tree, "crack01")]["model_index"]]
            crack["polygons"][0]["materials"][0]["uv_coords"] = None

        def long_name(tree, materials):
            materials[-1]["Textured"]["texture_name"] = "walker_cpit_screen0"

        def null_pointer(tree, materials):
            # The mechlib reader reads a texture name only after a non-zero ptr.
            materials[-1]["Textured"]["ptr"] = 0

        for mutate in (drop_hcrack, hide_g1, share_screen, no_uvs, long_name, null_pointer):
            with self.subTest(mutate=mutate.__name__):
                refused(mutate)

    @staticmethod
    def index(tree, name):
        return [node["name"] for node in tree["nodes"]].index(name)

    def test_eye_precheck(self):
        box = ((-0.25, -0.25, -0.5), (0.25, 0.25, 0.25))
        for eye in ([0.5, 0.0, 0.0], [-0.5, 0.0, 0.5]):
            texts, values = cockpit.format_eye(eye)
            cockpit_base.eye_precheck(box, texts, values)
        for eye, code in (
            ([0.500001, 0, 0], "cockpit-eye-outside"),
            ([0, 2, 0], "cockpit-eye-default"),
        ):
            texts, values = cockpit.format_eye(eye)
            with self.assertRaises(CockpitError) as raised:
                cockpit_base.eye_precheck(
                    ((-5, -5, -5), (5, 5, 5)) if code.endswith("default") else box, texts, values
                )
            self.assertEqual(raised.exception.code, code)


class CockpitCommandTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.project, scene = fixture()
        (self.root / "scene.json").write_text(json.dumps(scene))
        self.project["cockpit"] = cockpit_section()
        (self.root / "cockpit.json").write_text(json.dumps(cockpit_scene()))
        (self.root / "materials.json").write_text(json.dumps(WHITE))
        self.write()

    def write(self):
        (self.root / "project.json").write_text(json.dumps(self.project))

    def run_cockpit(self, output="out", **kwargs):
        kwargs.setdefault("materials_input", self.root / "materials.json")
        return cockpit.convert_cockpit(self.root / "project.json", self.root / output, **kwargs)

    def test_outputs_report_and_determinism(self):
        report = self.run_cockpit()
        files = sorted(
            str(p.relative_to(self.root / "out")).replace("\\", "/")
            for p in (self.root / "out").rglob("*")
            if p.is_file()
        )
        self.assertEqual(
            files,
            [
                "cockpit-report.json",
                "cockpit-visual.json",
                "images/walker_ck.zimg",
                "images/walker_dg.zimg",
                "images/walker_g0.zimg",
                "images/walker_s0.zimg",
                "materials.json",
                "mech_walker_hud.flt.json",
                "named-overlays.json",
                "walker-cockpit-marks.json",
                "walker-cockpit.bwmesh",
                "walker-cockpit.bwtex",
            ],
        )
        self.assertEqual(report["eye"]["torso"], ["0.0", "0.0", "0.0"])
        self.assertEqual(
            report["eye"]["definition_line"], '"camera" ("attach" ("desired_pos" (0.0 0.0 0.0)))'
        )
        self.assertEqual(report["eye"]["cage_line"], '"hud" ("cage" ("walker_cage"))')
        visual = json.loads((self.root / "out/cockpit-visual.json").read_text("utf-8"))
        self.assertEqual(visual["needs_gameplay"], True)
        self.assertEqual(visual["files"]["marks"], "visuals/walker-cockpit-marks.json")
        for name, entry in report["files"].items():
            data = (self.root / "out" / name).read_bytes()
            self.assertEqual(entry["bytes"], len(data))
            self.assertEqual(entry["sha256"], hashlib.sha256(data).hexdigest())
        self.run_cockpit("again")
        for name in files:
            self.assertEqual(
                (self.root / "out" / name).read_bytes(), (self.root / "again" / name).read_bytes()
            )

    def test_refusals_publish_nothing(self):
        def refused(code, output, **kwargs):
            with self.assertRaises(CockpitError) as raised:
                self.run_cockpit(output, **kwargs)
            self.assertEqual(raised.exception.code, code, str(raised.exception))
            self.assertFalse((self.root / output).exists())

        (self.root / "taken").mkdir()
        with self.assertRaises(CockpitError) as raised:
            self.run_cockpit("taken")
        self.assertEqual(raised.exception.code, "cockpit-output-exists")
        refused("cockpit-base-invalid", "no-materials", materials_input=None)
        # An eye far outside the base box fails after conversion; nothing is published.
        (self.root / "cockpit.json").write_text(json.dumps(cockpit_scene(eye=(0, 0, 9))))
        refused("cockpit-eye-outside", "far-eye")
        (self.root / "cockpit.json").write_text(json.dumps(cockpit_scene()))
        self.project["cockpit"]["base"] = {"mode": "stock", "stock_eye": [0, 1.75, 0]}
        self.write()
        refused("cockpit-base-invalid", "stock-inputs")
        del self.project["cockpit"]
        self.write()
        refused("cockpit-section-missing", "missing")
        leftovers = [p.name for p in self.root.iterdir() if p.name.startswith("mech-cockpit-")]
        self.assertEqual(leftovers, [])

    def test_output_containing_an_input_is_refused(self):
        # A path the output folder would hold is never written over or hidden.
        with self.assertRaises(CockpitError) as raised:
            cockpit.convert_cockpit(
                self.root / "project.json",
                self.root / "new",
                materials_input=self.root / "new/materials.json",
            )
        self.assertEqual(raised.exception.code, "cockpit-output-exists")
        self.assertFalse((self.root / "new").exists())

    def test_stock_mode_writes_no_base(self):
        self.project["cockpit"]["base"] = {"mode": "stock", "stock_eye": [0, 1.75, 0]}
        self.write()
        report = self.run_cockpit(materials_input=None)
        self.assertEqual(report["stock_fit"], {"offset": [0.0, 1.75, 0.0], "scale": 1.0})
        names = sorted(p.name for p in (self.root / "out").iterdir())
        self.assertEqual(
            names,
            [
                "cockpit-report.json",
                "cockpit-visual.json",
                "walker-cockpit-marks.json",
                "walker-cockpit.bwmesh",
                "walker-cockpit.bwtex",
            ],
        )
        visual = json.loads((self.root / "out/cockpit-visual.json").read_text("utf-8"))
        self.assertNotIn("needs_gameplay", visual)

    def test_command_line(self):
        script = Path(__file__).resolve().parents[1] / "convert_mech_cockpit.py"
        base = [sys.executable, "-B", str(script), str(self.root / "project.json")]
        good = subprocess.run(
            base + [str(self.root / "cli"), "--materials-input", str(self.root / "materials.json")],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(good.returncode, 0, good.stderr)
        self.assertIn("walker cockpit (generate) written to", good.stdout)
        self.assertIn("eye 0.0 0.0 0.0", good.stdout)
        bad = subprocess.run(
            base + [str(self.root / "cli2")], capture_output=True, text=True, check=False
        )
        self.assertEqual(bad.returncode, 1)
        self.assertIn("mech-cockpit-converter: --materials-input: cockpit-base-invalid", bad.stderr)
        usage = subprocess.run(base, capture_output=True, text=True, check=False)
        self.assertEqual(usage.returncode, 2)


class CockpitRefusalTests(unittest.TestCase):
    """Inputs that once escaped as raw exceptions now refuse with a code."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.project, _ = fixture()
        self.project["cockpit"] = cockpit_section()
        core._project(self.project)

    def code(self, work):
        with self.assertRaises(CockpitError) as raised:
            work()
        return raised.exception.code

    def test_float32_range_and_scene_field_types(self):
        huge = cockpit_scene(eye=(1e300, 0, 0))
        self.assertEqual(
            self.code(lambda: cockpit.hd_cockpit(self.project, huge, Path("."))),
            "cockpit-geometry-invalid",
        )
        stock = copy.deepcopy(self.project)
        stock["cockpit"]["base"] = {"mode": "stock", "stock_eye": [1e39, 0, 0]}
        self.assertEqual(
            self.code(lambda: cockpit.hd_cockpit(stock, cockpit_scene(), Path("."))),
            "cockpit-geometry-invalid",
        )
        scene = cockpit_scene()
        scene["objects"][0]["name"] = ["not", "text"]
        self.assertEqual(
            self.code(lambda: cockpit.hd_cockpit(self.project, scene, Path("."))),
            "cockpit-geometry-invalid",
        )

    def test_budgets_and_images_are_coded(self):
        scene = cockpit_scene()
        with patch.object(core.Budget, "corners", side_effect=ConversionError("x: over budget")):
            self.assertEqual(
                self.code(lambda: cockpit.hd_cockpit(self.project, scene, Path("."))),
                "cockpit-limit",
            )
        project = copy.deepcopy(self.project)
        project["cockpit"]["materials"]["Frame"] = {
            "image": "missing.png",
            "output_name": "walker_cpit_frame",
        }
        self.assertEqual(
            self.code(lambda: cockpit.hd_cockpit(project, scene, self.root)),
            "cockpit-source-invalid",
        )

    def test_overlays_input_shape(self):
        for overlays in (
            {"version": True, "images": []},
            {"version": 1, "images": [123]},
            {"version": 1, "sounds": [None]},
        ):
            with self.subTest(overlays=overlays):
                self.assertEqual(
                    self.code(lambda: cockpit_base.check_overlays_input(overlays)),
                    "cockpit-base-invalid",
                )

    def test_cage_and_authored_source_names(self):
        for cage in ("dbase_base001", "G1_BASE002"):
            project = copy.deepcopy(self.project)
            project["cockpit"]["cage"] = cage
            self.assertEqual(self.code(lambda: core._project(project)), "cockpit-name-invalid")
        project = copy.deepcopy(self.project)
        project["cockpit"]["source"] = "cockpit.blend"
        project["cockpit"]["base"] = {"mode": "authored", "source": "./cockpit.blend"}
        self.assertEqual(self.code(lambda: core._project(project)), "cockpit-section-invalid")

    def test_blender_timeout_and_deep_json(self):
        executable = self.root / "blender.exe"
        executable.touch()
        (self.root / "cockpit.blend").touch()
        (self.root / "project.json").write_text(json.dumps(self.project))

        def hang(command, **kwargs):
            raise subprocess.TimeoutExpired(command, 30)

        with patch.object(core.subprocess, "run", hang):
            self.assertEqual(
                self.code(
                    lambda: cockpit.load_scene(
                        self.root / "project.json",
                        "cockpit.blend",
                        {},
                        "cockpit",
                        executable,
                        self.root,
                        core.Budget(),
                    )
                ),
                "cockpit-source-invalid",
            )
        deep = self.root / "deep.json"
        deep.write_text("[" * 100000 + "]" * 100000)
        self.assertEqual(
            self.code(lambda: cockpit._read_input(deep, "--materials-input")),
            "cockpit-base-invalid",
        )

    def test_outward_faces_are_reported(self):
        hd = cockpit.hd_cockpit(self.project, cockpit_scene(), Path("."))
        inward = cockpit.facing_away(hd, self.project)
        scene = cockpit_scene()
        for vertex in scene["objects"][0]["vertices"]:
            vertex["position"] = [-v for v in vertex["position"]]
        flipped = cockpit.facing_away(
            cockpit.hd_cockpit(self.project, scene, Path(".")), self.project
        )
        self.assertEqual({inward, flipped}, {0.0, 1.0})


class BastionFixtureTests(unittest.TestCase):
    def test_bastion_fixture_is_current(self):
        """tests/fixtures/complete-mech is generated; rerun tools/packs/make_bastion_fixture.py
        after changing the generator or the cockpit converter."""
        fixture_root = REPO / "tests/fixtures/complete-mech"
        with tempfile.TemporaryDirectory() as folder:
            generated = Path(folder) / "complete-mech"
            command = [sys.executable, "-B", str(REPO / "tools/packs/make_bastion_fixture.py")]
            result = subprocess.run(
                command + ["--output", str(generated)], capture_output=True, text=True, check=False
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            names = sorted(p.relative_to(generated) for p in generated.rglob("*") if p.is_file())
            self.assertIn(Path("payload/visuals/cockpit.bwmesh"), names)
            # Every checked-in file is generated, except the two hand-written ones: a file
            # the generator no longer writes must be deleted from the fixture too.
            hand_written = {Path("README.md"), Path("payload/LICENSE.txt")}
            checked = {p.relative_to(fixture_root) for p in fixture_root.rglob("*") if p.is_file()}
            self.assertEqual(checked - hand_written, set(names), "stale or missing fixture files")
            for name in names:
                with self.subTest(file=str(name)):
                    checked_in = fixture_root / name
                    self.assertTrue(checked_in.is_file(), f"{name} is missing; rerun the generator")
                    drift_message = f"{name} drifted; rerun tools/packs/make_bastion_fixture.py"
                    if name.parent == MOTION_FOLDER and name.suffix == ".json":
                        # The motion clips come from sin/cos, whose last float digits differ
                        # between the Windows and Linux maths libraries, so these files are
                        # compared by value within a tiny tolerance instead of byte for byte.
                        self.assert_json_close(
                            json.loads((generated / name).read_text(encoding="utf-8")),
                            json.loads(checked_in.read_text(encoding="utf-8")),
                            drift_message,
                        )
                    else:
                        self.assertEqual(
                            (generated / name).read_bytes(),
                            checked_in.read_bytes(),
                            drift_message,
                        )

    def assert_json_close(self, generated, checked_in, message, where="$"):
        """Compare two parsed JSON values; floats may differ by MOTION_FLOAT_TOLERANCE."""
        if isinstance(generated, dict) and isinstance(checked_in, dict):
            self.assertEqual(sorted(generated), sorted(checked_in), f"{message} (keys at {where})")
            for key in generated:
                self.assert_json_close(generated[key], checked_in[key], message, f"{where}.{key}")
        elif isinstance(generated, list) and isinstance(checked_in, list):
            self.assertEqual(len(generated), len(checked_in), f"{message} (length at {where})")
            for index, (left, right) in enumerate(zip(generated, checked_in)):
                self.assert_json_close(left, right, message, f"{where}[{index}]")
        elif isinstance(generated, float) or isinstance(checked_in, float):
            both_numbers = all(
                isinstance(value, (int, float)) and not isinstance(value, bool)
                for value in (generated, checked_in)
            )
            self.assertTrue(both_numbers, f"{message} (type at {where})")
            self.assertTrue(
                math.isclose(generated, checked_in, rel_tol=0.0, abs_tol=MOTION_FLOAT_TOLERANCE),
                f"{message} ({where}: {generated!r} != {checked_in!r})",
            )
        else:
            self.assertEqual(generated, checked_in, f"{message} (value at {where})")


class PackagedLayoutTests(unittest.TestCase):
    def test_cockpit_and_normal_entrypoints_use_fixed_layout_imports(self):
        # P13: the packaged cockpit/normal tools must load under python -I -B from the
        # installed bundle, so they resolve siblings from their own fixed directory and
        # never rely on the muzzle-marker studio path or the cwd.
        mod_tools = REPO / "games/mw3/mod-tools"
        for name in ("prepare_mech_normals.py", "convert_mech_cockpit.py",
                     "donor_surfaces.py", "donor_cockpit.py"):
            source = (mod_tools / name).read_text(encoding="utf-8")
            with self.subTest(module=name):
                self.assertIn("MOD_TOOLS_DIR = Path(__file__).resolve().parent", source)
                self.assertNotIn("muzzle-marker-studio", source)
                self.assertNotIn("extract_assets_3d", source)
        prepare = (mod_tools / "prepare_mech_normals.py").read_text(encoding="utf-8")
        self.assertIn("from mech_controller_io import read_json", prepare)
        self.assertIn('"tools" / "remaster-launcher"', prepare)
        # The converter package itself needs no path bootstrap: it is a package
        # imported relative to the mod-tools directory its callers insert.
        self.assertTrue((mod_tools / "mech_model_converter" / "cockpit.py").is_file())
        self.assertTrue((mod_tools / "mech_model_converter" / "cockpit_base.py").is_file())


if __name__ == "__main__":
    unittest.main()
