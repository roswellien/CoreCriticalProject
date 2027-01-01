"""P11 regressions: rebuild both native bases from an accepted fit run.

Authored fixtures only: the two-LOD control fixture tests/fixtures/donor-fit/
native-controls.json plus BWMESH4/BWTEX1 bytes packed here from scratch. The tests
check geometry and structure (constructor subtrees, workspace splitting, material
index preservation, standing agreement), not only file counts.
"""

import copy
import hashlib
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

import numpy as np

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parents[2]
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT / "tools/packs"))

from donor_bases import BasesError, _rotation_delta, build_native_bases
from mw3_donor import _schema, decode

FIXTURE = ROOT / "tests/fixtures/donor-fit/native-controls.json"
IDENTITY16 = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]


def field(name):
    return name.encode("ascii").ljust(32, b"\0")


def authored_bwtex(images):
    """BWTEX1 with one batch per image; images are (name, width, height, RGB565 bytes)."""
    out = bytearray(b"BWTEX1\0\0")
    out += struct.pack("<II", len(images), len(images))
    out += struct.pack(f"<{len(images)}I", *range(len(images)))
    for name, width, height, pixels in images:
        out += field(name) + struct.pack("<IIQ", width, height, 0) + pixels
    return bytes(out)


def authored_bwmesh(batches):
    """BWMESH4 with one Pelvis bone and one hip reference. Each batch is
    (owner, visibility, bone, corners); corners are (position, normal, uv)."""
    out = bytearray(b"BWMESH4\0")
    out += struct.pack("<4I", len(batches), 1, 1, 1)
    out += struct.pack("<5d", 0.0, 0.0, 0.0, 0.0, 0.0)  # rest of the 64-byte header
    out += field("Pelvis") + field("hip") + struct.pack("<i", -1) + struct.pack("<16d", *IDENTITY16)
    hip_reference = [1, 0, 0, 0, 0, 1, 0, 2, 0, 0, 1, 0, 0, 0, 0, 1]
    out += field("hip") + struct.pack("<16d", *hip_reference)
    for owner, visibility, bone, corners in batches:
        out += field(owner) + field(visibility)
        out += struct.pack("<III", bone, len(corners), 0xFFFFFFFF)
        for position, normal, uv in corners:
            out += struct.pack("<8f", *position, *normal, *uv)
        if bone == 0xFFFFFFFF:
            out += struct.pack(f"<{len(corners)}I", *range(len(corners)))
    return bytes(out)


def triangle_corners(scale=1.0):
    positions = ([0, 0, 0], [scale, 0, 0], [0, scale, 0])
    uvs = ([0, 0], [1, 0], [0, 1])
    return [
        (list(position), [0, 0, 1], list(uv))
        for position, uv in zip(positions, uvs, strict=True)
    ]


def write_json(path, document):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(document, allow_nan=False, separators=(",", ":")), encoding="utf-8")


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def file_record(path, root):
    path = Path(path)
    return {
        "path": path.relative_to(root).as_posix(),
        "sha256": sha256_file(path),
        "bytes": path.stat().st_size,
    }


def make_run(root, triangles=(1, 1), mutate_controller_1=None, candidate=None, with_cockpit=False):
    """Assemble an accepted fit run plus the newest verified HD conversion."""
    controllers = decode(FIXTURE.read_bytes())["controllers"]
    if mutate_controller_1 is not None:
        controllers[1] = mutate_controller_1(copy.deepcopy(controllers[1]))
    run = root / "fit" / "run-001"
    run.mkdir(parents=True, exist_ok=True)
    for lod in (0, 1):
        write_json(run / f"controller-{lod}.json", controllers[lod])
        write_json(run / f"lod{lod}.json", {"version": 1, "objects": []})
    if candidate is None:
        candidate = {
            "version": 1,
            "model": "authored",
            "motion_donor": "bastion",
            "target_height": 4.0,
            "donor_height": 4.0,
            "normalization": {"axes": ["+X", "+Y", "+Z"], "units": 1, "offset": [0, 0, 0]},
            "rig": {"bones": [], "references": [], "hip_drop": 0, "walk_x": [0, 0],
                    "walk_z": [0, 0], "ground_reference": True},
            "lods": [{"source": "lod0.json"}, {"source": "lod1.json"}],
            "materials": {},
            "triangle_owner": "strict",
        }
    model = candidate["model"]
    write_json(run / "project.candidate.json", candidate)
    write_json(run / "preset.json", {"authored": True})
    cockpit_record = None
    if with_cockpit:
        shutil.copyfile(ROOT / "tests/fixtures/donor-fit/cockpit-eye.json", run / "cockpit.json")
        cockpit_record = file_record(run / "cockpit.json", run)
    report = {
        "version": 1,
        "run": "run-001",
        "basis": {"forward": "+X", "up": "+Z", "storage": "row-major", "vectors": "column",
                  "units": 1},
        "inputs": {},
        "preset": file_record(run / "preset.json", run),
        "tools": [],
        "candidate": file_record(run / "project.candidate.json", run),
        "lods": [file_record(run / "lod0.json", run), file_record(run / "lod1.json", run)],
        "cockpit": cockpit_record,
        "counts": {
            "source_triangles": triangles[0] + triangles[1],
            "lod0_triangles": triangles[0],
            "lod1_triangles": triangles[1],
            "source_corners": 3 * (triangles[0] + triangles[1]),
            "prepared_corners": 3 * (triangles[0] + triangles[1]),
            "reserved_bytes": 0,
        },
        "seams": {},
        "warnings": [],
        "refusals": [],
        "height": 4.0,
        "height_error": 0.0,
        "boundary_position_tolerance": 1e-6,
        "boundary_uv_tolerance": 1e-6,
        "boundary_normal_tolerance": 1e-4,
    }
    write_json(run / "fit-report.json", report)

    conversion = root / "build" / "convert-001"
    conversion.mkdir(parents=True, exist_ok=True)
    lod_reports = []
    # Red for LOD 0, green for LOD 1, so the distance build really appends a material.
    colours = (0xF800, 0x07E0)
    for lod in (0, 1):
        corners = []
        for index in range(triangles[lod]):
            shift = [index * 0.001, 0.0, 0.0]
            corners.extend(
                ([position[axis] + shift[axis] for axis in range(3)], normal, list(uv))
                for position, normal, uv in triangle_corners()
            )
        mesh = authored_bwmesh([("hip", "torso", 0, corners)])
        textures = authored_bwtex([("material_0", 1, 1, struct.pack("<H", colours[lod]))])
        (conversion / f"{model}-lod{lod}.bwmesh").write_bytes(mesh)
        (conversion / f"{model}-lod{lod}.bwtex").write_bytes(textures)
        lod_reports.append({
            "lod": lod,
            "triangles": triangles[lod],
            "bwmesh": file_record(conversion / f"{model}-lod{lod}.bwmesh", conversion),
            "bwtex": file_record(conversion / f"{model}-lod{lod}.bwtex", conversion),
        })
    conversion_report = {
        "version": 1,
        "model": model,
        "motion_donor": candidate.get("motion_donor", "bastion"),
        "target_height": candidate["target_height"],
        "lods": lod_reports,
        "warnings": [],
    }
    write_json(conversion / "report.json", conversion_report)
    return run, conversion


def make_request(root, run, conversion):
    return {
        "version": 1,
        "run": str(run),
        "conversion": str(conversion),
        "output": str(root / "build" / "bases-001"),
        "expect": {
            "controller-0.json": sha256_file(run / "controller-0.json"),
            "controller-1.json": sha256_file(run / "controller-1.json"),
            "project.candidate.json": sha256_file(run / "project.candidate.json"),
        },
    }


class DonorBasesTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def test_fixture_controllers_are_schema_valid_two_lod(self):
        fixture = decode(FIXTURE.read_bytes())
        self.assertEqual(fixture["version"], 1)
        self.assertEqual(len(fixture["controllers"]), 2)
        for lod, controller in enumerate(fixture["controllers"]):
            with self.subTest(lod=lod):
                _schema(controller, "mw3-controller")
                self.assertEqual(controller["lod"], lod)

    def test_both_bases_built_close_first_with_preserved_material_indices(self):
        run, conversion = make_run(self.root)
        result = build_native_bases(make_request(self.root, run, conversion))
        self.assertTrue(result["ok"])
        output = Path(result["output"])
        close_path = output / "mech_authored.flt.json"
        distance_path = output / "mech_authored_1.flt.json"
        materials_path = output / "materials.json"
        report_path = output / "bases-report.json"
        for path in (close_path, distance_path, materials_path, report_path):
            self.assertTrue(path.is_file(), path)
        report = decode(report_path.read_bytes())
        # Role identities and exact hashes in the build-only report.
        for role, path in (("close", close_path), ("distance", distance_path),
                           ("materials", materials_path)):
            record = report["roles"][role]
            self.assertEqual(record["path"], path.name)
            self.assertEqual(record["sha256"], sha256_file(path))
            self.assertEqual(record["bytes"], path.stat().st_size)
        close = decode(close_path.read_bytes())
        distance = decode(distance_path.read_bytes())
        materials = decode(materials_path.read_bytes())
        # One authored triangle per LOD, one model each, inside the workspace limit.
        self.assertEqual(sum(len(m["polygons"]) for m in close["models"]), 1)
        self.assertEqual(sum(len(m["polygons"]) for m in distance["models"]), 1)
        for base in (close, distance):
            for model in base["models"]:
                self.assertLessEqual(len(model["vertices"]), 1024)
                self.assertLessEqual(len(model["normals"] or []), 1024)
        # Close built first: the distance build appended its green material after
        # the close entries (palette white + sampled red), preserving indices.
        self.assertEqual(report["counts"]["materials"], 3)
        self.assertEqual(report["counts"]["materials_appended_by_distance"], 1)
        self.assertEqual(len(materials), 3)
        for model in close["models"]:
            for polygon in model["polygons"]:
                self.assertEqual(polygon["materials"][0]["material_index"], 1)
        for model in distance["models"]:
            for polygon in model["polygons"]:
                self.assertEqual(polygon["materials"][0]["material_index"], 2)
        # Per-LOD constructor roots and control/firepoint derivation are recorded.
        self.assertEqual([info["lod"] for info in report["controllers"]], [0, 1])
        self.assertEqual(report["controllers"][0]["root"], "hip")
        self.assertEqual(report["controllers"][1]["root"], "hip")
        self.assertEqual(report["controllers"][0]["firepoints"], ["firepoint01"])
        self.assertEqual(report["standing"]["hip_forward"], 0.0)
        self.assertEqual(report["workspace"]["limit"], 1024)
        # The geometry really landed in the torso mount of each controller (node
        # index 2 in the close fixture, index 3 in the distant one).
        for base in (close, distance):
            names = [node["name"] for node in base["nodes"]]
            mounted = [node["name"] for node in base["nodes"] if node["model_index"] != -1]
            self.assertEqual(mounted, ["torso"])
            self.assertEqual(base["nodes"][names.index("torso")]["model_index"], 0)
            self.assertEqual(base["nodes"][1]["parent_indices"], [0])

    def test_workspace_splitting_keeps_every_triangle_under_1024(self):
        run, conversion = make_run(self.root, triangles=(400, 400))
        result = build_native_bases(make_request(self.root, run, conversion))
        close = decode((Path(result["output"]) / "mech_authored.flt.json").read_bytes())
        # 400 triangles = 1200 corners split into 1023 + 177 corner chunks.
        self.assertEqual(len(close["models"]), 2)
        self.assertEqual(sum(len(m["polygons"]) for m in close["models"]), 400)
        self.assertTrue(all(len(m["vertices"]) <= 1024 for m in close["models"]))
        # The second chunk hangs on the torso mount (node 2) as a generated child.
        names = [node["name"] for node in close["nodes"]]
        self.assertIn("torso_base001", names)
        chunk_position = names.index("torso_base001")
        chunk = close["nodes"][chunk_position]
        self.assertEqual(close["nodes"][2]["child_indices"], [chunk_position])
        self.assertEqual(chunk["parent_indices"], [2])
        self.assertEqual(chunk["data"]["Object3d"]["transform"], "Initial")
        self.assertEqual(chunk["model_index"], 1)

    def test_a_base_far_above_the_usual_size_is_refused(self):
        run, conversion = make_run(self.root)
        with mock.patch("donor_bases.BASE_OVERRUN", 0.001):
            with self.assertRaisesRegex(BasesError, "far above the usual 600"):
                build_native_bases(make_request(self.root, run, conversion))

    def test_stale_controller_digest_is_refused(self):
        run, conversion = make_run(self.root)
        request = make_request(self.root, run, conversion)
        request["expect"]["controller-1.json"] = "0" * 64
        with self.assertRaisesRegex(BasesError, "stale"):
            build_native_bases(request)
        self.assertFalse(Path(request["output"]).exists())

    def test_stale_conversion_file_is_refused(self):
        run, conversion = make_run(self.root)
        mesh = conversion / "authored-lod0.bwmesh"
        data = bytearray(mesh.read_bytes())
        data[-1] ^= 0xFF  # same length, different bytes: the report digest no longer matches
        mesh.write_bytes(bytes(data))
        with self.assertRaisesRegex(BasesError, "stale digest"):
            build_native_bases(make_request(self.root, run, conversion))
        self.assertFalse((self.root / "build" / "bases-001").exists())

    def test_regenerated_run_is_refused_by_its_own_report(self):
        run, conversion = make_run(self.root)
        # Simulate a regenerated run: the candidate changed but the report was not rewritten.
        candidate = decode((run / "project.candidate.json").read_bytes())
        candidate["target_height"] = 5.0
        write_json(run / "project.candidate.json", candidate)
        with self.assertRaisesRegex(BasesError, "stale digest"):
            build_native_bases(make_request(self.root, run, conversion))

    def test_lod_rest_disagreement_requests_a_corrected_fit(self):
        def mutate(controller):
            hip = list(controller["references"]["hip"])
            hip[7] = 2.5  # the distant LOD's standing hip moved
            controller["references"]["hip"] = hip
            return controller

        run, conversion = make_run(self.root, mutate_controller_1=mutate)
        with self.assertRaisesRegex(BasesError, "Correct the fit"):
            build_native_bases(make_request(self.root, run, conversion))

    def test_a_hip_away_from_the_origin_is_refused(self):
        # Both models agree with each other, but the hip stands forward of the origin. Its
        # height above the ground (index 11) must not count as such an error.
        run, conversion = make_run(self.root)
        for lod in (0, 1):
            path = run / f"controller-{lod}.json"
            controller = decode(path.read_bytes())
            hip = list(controller["references"]["hip"])
            hip[3] = 0.1
            hip[11] = 4.0
            controller["references"]["hip"] = hip
            write_json(path, controller)
        with self.assertRaisesRegex(BasesError, "over the origin"):
            build_native_bases(make_request(self.root, run, conversion))

    def test_missing_distant_constructor_subtree_is_refused(self):
        def mutate(controller):
            # Drop the middle level: root->children[0] is then the hip itself, so the
            # distant subtree root->children[0]->children[0] is the torso and no
            # longer contains the hip reference.
            nodes = controller["nodes"]
            nodes[0]["child_indices"] = [2]
            nodes[2]["parent_indices"] = [0]
            return controller

        run, conversion = make_run(self.root, mutate_controller_1=mutate)
        with self.assertRaisesRegex(BasesError, "surviving constructor subtree"):
            build_native_bases(make_request(self.root, run, conversion))

    def test_emitter_outside_the_subtree_is_refused(self):
        def mutate(controller):
            controller["emitters"] = ["root"]
            controller["controls"] = ["hip", "torso", "lfoot", "rfoot", "firepoint01", "root"]
            return controller

        run, conversion = make_run(self.root, mutate_controller_1=mutate)
        with self.assertRaisesRegex(BasesError, "surviving constructor subtree"):
            build_native_bases(make_request(self.root, run, conversion))

    def test_reserved_and_invalid_model_names_are_refused(self):
        for model in ("soil", "icon", "Mech", "mech-name", "a" * 16):
            with self.subTest(model=model):
                run, conversion = make_run(self.root)
                candidate = decode((run / "project.candidate.json").read_bytes())
                candidate["model"] = model
                write_json(run / "project.candidate.json", candidate)
                report = decode((run / "fit-report.json").read_bytes())
                report["candidate"] = file_record(run / "project.candidate.json", run)
                write_json(run / "fit-report.json", report)
                with self.assertRaisesRegex(BasesError, "model"):
                    build_native_bases(make_request(self.root, run, conversion))

    def test_existing_output_is_refused_and_inputs_are_never_written(self):
        run, conversion = make_run(self.root)
        request = make_request(self.root, run, conversion)
        before = {
            str(path): sha256_file(path)
            for path in sorted(run.iterdir()) + sorted(conversion.iterdir())
        }
        Path(request["output"]).mkdir(parents=True)
        with self.assertRaisesRegex(BasesError, "already exists"):
            build_native_bases(request)
        # A fresh build succeeds and leaves every input byte-identical.
        request["output"] = str(self.root / "build" / "bases-002")
        self.assertTrue(build_native_bases(request)["ok"])
        after = {
            str(path): sha256_file(path)
            for path in sorted(run.iterdir()) + sorted(conversion.iterdir())
        }
        self.assertEqual(before, after)

    def test_rest_rotation_check_ignores_rounding_but_not_a_real_turn(self):
        def about_z(angle):
            sine, cosine = np.sin(angle), np.cos(angle)
            return np.array([[cosine, -sine, 0], [sine, cosine, 0], [0, 0, 1]])

        rest = about_z(0.7)
        # The stored matrix is slightly short, as 32-bit rounding can leave it.
        self.assertLess(_rotation_delta(rest, rest * (1 - 1.2e-7)), 1e-9)
        for angle in (2e-4, 0.5, 3.0):
            self.assertAlmostEqual(_rotation_delta(rest, about_z(0.7 + angle)), angle, places=9)

    def test_import_chain_loads_without_the_editor(self):
        # The installed Studio has no editor package, and importing it would read the
        # current folder. Loading the chain in a clean process shows what it really needs.
        script = (
            "import sys; sys.path[:0] = sys.argv[1:]; import donor_bases; "
            "sys.exit('extract_assets_3d' in sys.modules or 'editor' in sys.modules)"
        )
        numpy_folder = Path(np.__file__).parents[1]
        with tempfile.TemporaryDirectory() as elsewhere:
            result = subprocess.run(
                [sys.executable, "-I", "-B", "-c", script, str(TOOLS), str(numpy_folder)],
                cwd=elsewhere, capture_output=True, text=True, check=False,
            )
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
