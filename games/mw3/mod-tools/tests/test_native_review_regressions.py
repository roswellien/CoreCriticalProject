"""Authored regressions for the native base, surface and cockpit review (#1409)."""

import hashlib
import importlib.util
import json
import struct
import sys
import tempfile
import unittest
from collections import Counter
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))

import build_mech_base
import donor_bases
import donor_cockpit
import donor_surfaces
from donor_fit import run_donor_fit
from mech_base_simplify import simplify
from prepare_mech_normals import prepare
from test_donor_bases import (
    authored_bwmesh, authored_bwtex, file_record, make_run, triangle_corners, write_json,
)
from test_donor_fit import authored_project
from test_donor_surfaces import expected_bake, read_bwnrm2, write_normal_png
from test_mech_cockpit import cockpit_section
from test_mech_model_converter import fixture


class NativeReviewRegressions(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def bases_request(self, run, conversion):
        # Deliberately no controller expectations: tests must exercise the fit record.
        return dict(version=1, run=str(run), conversion=str(conversion),
                    output=str(self.root / "bases"))

    def record_controllers(self, run):
        path = run / "fit-report.json"
        report = json.loads(path.read_bytes())
        report["controllers"] = [file_record(run / f"controller-{lod}.json", run)
                                 for lod in (0, 1)]
        write_json(path, report)

    def cockpit_request(self):
        project, _ = fixture()
        run, conversion = make_run(self.root, candidate=project, with_cockpit=True)
        self.record_controllers(run)
        bases = donor_bases.build_native_bases(self.bases_request(run, conversion))
        section = self.root / "section.json"
        write_json(section, cockpit_section())
        return dict(version=1, run=str(run), conversion=str(conversion), bases=bases["output"],
                    output=str(self.root / "cockpit"), section=str(section))

    def surfaces_request(self):
        _, conversion = make_run(self.root)
        recipe = self.root / "normal-maps.json"
        write_json(recipe, {"material_0": {"file": "normal.png", "strength": 10.2}})
        write_normal_png(self.root / "normal.png", [[(200, 128, 255)]])
        return dict(version=1, conversion=str(conversion), recipe=str(recipe),
                    output=str(self.root / "surfaces"))

    def test_marker_package_contains_shared_controller_reader(self):
        path = TOOLS / "muzzle-marker-studio/package_studio.py"
        spec = importlib.util.spec_from_file_location("review_package_studio", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.assertIn(Path("games/mw3/mod-tools/mech_controller_io.py"), module.FILES)

    def test_fit_writer_records_both_controller_files(self):
        request, _ = authored_project(self.root)
        result = run_donor_fit(request)
        path = Path(result["report"])
        report = json.loads(path.read_bytes())
        self.assertEqual(report.get("controllers"),
                         [file_record(path.parent / f"controller-{lod}.json", path.parent)
                          for lod in (0, 1)])

    def test_legacy_fit_without_controller_expectations_requests_refit(self):
        run, conversion = make_run(self.root)
        request = dict(version=1, run=str(run), conversion=str(conversion),
                       output=str(self.root / "bases"))
        with self.assertRaisesRegex(donor_bases.BasesError, "fit this mech again"):
            donor_bases.build_native_bases(request)

    def test_legacy_fit_accepts_both_explicit_controller_expectations(self):
        run, conversion = make_run(self.root)
        request = dict(version=1, run=str(run), conversion=str(conversion),
                       output=str(self.root / "bases"), expect={
                           "controller-0.json":
                               file_record(run / "controller-0.json", run)["sha256"],
                           "controller-1.json":
                               file_record(run / "controller-1.json", run)["sha256"],
                       })
        self.assertTrue(donor_bases.build_native_bases(request)["ok"])

    def test_legacy_fit_needs_both_explicit_controller_expectations(self):
        run, conversion = make_run(self.root)
        for lod in (0, 1):
            request = dict(version=1, run=str(run), conversion=str(conversion),
                           output=str(self.root / "bases"), expect={
                               f"controller-{lod}.json":
                                   file_record(run / f"controller-{lod}.json", run)["sha256"],
                           })
            with self.subTest(lod=lod), self.assertRaisesRegex(
                    donor_bases.BasesError, "fit this mech again"):
                donor_bases.build_native_bases(request)

    def test_recorded_controller_change_is_refused_without_expect(self):
        run, conversion = make_run(self.root)
        # Records are placed explicitly here; no request helper supplies hashes.
        report = json.loads((run / "fit-report.json").read_bytes())
        report["controllers"] = [file_record(run / f"controller-{lod}.json", run)
                                 for lod in (0, 1)]
        write_json(run / "fit-report.json", report)
        controller = json.loads((run / "controller-1.json").read_bytes())
        controller["nodes"][0]["index"] = 7
        write_json(run / "controller-1.json", controller)
        request = dict(version=1, run=str(run), conversion=str(conversion),
                       output=str(self.root / "bases"))
        with self.assertRaisesRegex(donor_bases.BasesError, "controller-1.*stale digest"):
            donor_bases.build_native_bases(request)

    def test_mesh_reference_change_names_the_part(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        path = conversion / "authored-lod1.bwmesh"
        mesh = bytearray(path.read_bytes())
        struct.pack_into("<d", mesh, 64 + 196 + 32 + 7 * 8, 2.1)
        path.write_bytes(mesh)
        report = json.loads((conversion / "report.json").read_bytes())
        report["lods"][1]["bwmesh"] = file_record(path, conversion)
        write_json(conversion / "report.json", report)
        with self.assertRaisesRegex(donor_bases.BasesError, "hip.*reference"):
            donor_bases.build_native_bases(self.bases_request(run, conversion))

    def test_mesh_reference_rounding_is_allowed(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        path = conversion / "authored-lod0.bwmesh"
        mesh = bytearray(path.read_bytes())
        struct.pack_into("<d", mesh, 64 + 196 + 32 + 7 * 8, 2.0 + 1e-7)
        path.write_bytes(mesh)
        report = json.loads((conversion / "report.json").read_bytes())
        report["lods"][0]["bwmesh"] = file_record(path, conversion)
        write_json(conversion / "report.json", report)
        self.assertTrue(donor_bases.build_native_bases(self.bases_request(run, conversion))["ok"])

    def test_cockpit_refuses_bases_from_a_different_candidate(self):
        request = self.cockpit_request()
        run = Path(request["run"])
        candidate = json.loads((run / "project.candidate.json").read_bytes())
        candidate["target_height"] += 0.1
        write_json(run / "project.candidate.json", candidate)
        report = json.loads((run / "fit-report.json").read_bytes())
        report["candidate"] = file_record(run / "project.candidate.json", run)
        write_json(run / "fit-report.json", report)
        with self.assertRaisesRegex(donor_bases.BasesError, "bases.*candidate"):
            donor_cockpit.prepare_cockpit(request)

    def test_cockpit_refuses_bases_from_a_different_fit_report(self):
        request = self.cockpit_request()
        path = Path(request["run"]) / "fit-report.json"
        report = json.loads(path.read_bytes())
        report["warnings"].append("A different accepted fit.")
        write_json(path, report)
        with self.assertRaisesRegex(donor_bases.BasesError, "bases.*fit-report"):
            donor_cockpit.prepare_cockpit(request)

    def test_cockpit_images_use_checked_project_bytes_and_report_hashes(self):
        request = self.cockpit_request()
        section = cockpit_section()
        section["materials"]["Frame"] = {"image": "images/frame.png",
                                            "output_name": "walker_cpit_frame"}
        write_json(Path(request["section"]), section)
        project = self.root / "real-project"
        image = project / "images/frame.png"
        write_normal_png(image, [[(40, 80, 120)]])
        original = image.read_bytes()
        request["project"] = str(project)
        result = donor_cockpit.prepare_cockpit(request)
        report = json.loads(Path(result["report"]).read_bytes())
        self.assertEqual(report["inputs"]["project/images/frame.png"],
                         {"path": "images/frame.png", "bytes": len(original),
                          "sha256": hashlib.sha256(original).hexdigest()})
        self.assertTrue(any(name.endswith(".zimg") for name in result["files"]))

    def test_cockpit_image_without_project_has_plain_refusal(self):
        request = self.cockpit_request()
        section = cockpit_section()
        section["materials"]["Frame"] = {"image": "frame.png",
                                            "output_name": "walker_cpit_frame"}
        write_json(Path(request["section"]), section)
        with self.assertRaisesRegex(donor_bases.BasesError, "project folder"):
            donor_cockpit.prepare_cockpit(request)

    def test_cockpit_image_paths_and_size_are_checked_before_copy(self):
        request = self.cockpit_request()
        request["project"] = str(self.root)
        for relative in ("../outside.png", "C:/outside.png", "images\\frame.png", "big.png"):
            section = cockpit_section()
            section["materials"]["Frame"] = {"image": relative,
                                                "output_name": "walker_cpit_frame"}
            write_json(Path(request["section"]), section)
            (self.root / "big.png").write_bytes(b"oversized")
            with self.subTest(relative=relative), mock.patch(
                    "donor_cockpit.MAX_IMAGE_BYTES", 4), self.assertRaises(ValueError):
                donor_cockpit.prepare_cockpit(request)
        self.assertFalse(Path(request["output"]).exists())

    def test_cockpit_rejects_linked_project_image(self):
        request = self.cockpit_request()
        request["project"] = str(self.root)
        image = self.root / "image.png"
        write_normal_png(image, [[(40, 80, 120)]])
        link = self.root / "linked.png"
        try:
            link.symlink_to(image)
        except OSError as error:
            self.skipTest(f"Creating a symlink is unavailable: {error}")
        section = cockpit_section()
        section["materials"]["Frame"] = {"image": "linked.png",
                                            "output_name": "walker_cpit_frame"}
        write_json(Path(request["section"]), section)
        with self.assertRaisesRegex(ValueError, "link|reparse"):
            donor_cockpit.prepare_cockpit(request)

    def test_cockpit_checks_links_on_image_and_parent(self):
        request = self.cockpit_request()
        request["project"] = str(self.root)
        image = self.root / "images/frame.png"
        write_normal_png(image, [[(40, 80, 120)]])
        section = cockpit_section()
        section["materials"]["Frame"] = {"image": "images/frame.png",
                                            "output_name": "walker_cpit_frame"}
        write_json(Path(request["section"]), section)
        original = Path.is_symlink
        for linked in (image, image.parent):
            def is_link(path):
                return path == linked or original(path)

            with self.subTest(linked=linked), mock.patch.object(Path, "is_symlink", is_link):
                with self.assertRaisesRegex(ValueError, "[Ll]inked"):
                    donor_cockpit.prepare_cockpit(request)

    def test_cockpit_rejects_hardlinked_project_image(self):
        request = self.cockpit_request()
        request["project"] = str(self.root)
        image = self.root / "image.png"
        write_normal_png(image, [[(40, 80, 120)]])
        linked = self.root / "hardlinked.png"
        linked.hardlink_to(image)
        section = cockpit_section()
        section["materials"]["Frame"] = {"image": "hardlinked.png",
                                            "output_name": "walker_cpit_frame"}
        write_json(Path(request["section"]), section)
        with self.assertRaisesRegex(ValueError, "[Ll]inked"):
            donor_cockpit.prepare_cockpit(request)

    def test_authored_cockpit_loads_default_and_separate_base_scenes(self):
        request = self.cockpit_request()
        for separate in (False, True):
            section = cockpit_section()
            section.pop("screens")
            section["base"] = {"mode": "authored", "objects": ["Cockpit", "Canopy", "Screen"]}
            if separate:
                section["base"]["objects"] = ["Cockpit", "Canopy"]
                section["base"]["source"] = "base.json"
                request["project"] = str(self.root)
                scene = json.loads((Path(request["run"]) / "cockpit.json").read_bytes())
                scene["objects"] = scene["objects"][:2]
                write_json(self.root / "base.json", scene)
            write_json(Path(request["section"]), section)
            request["output"] = str(self.root / f"cockpit-{separate}")
            with self.subTest(separate=separate):
                result = donor_cockpit.prepare_cockpit(request)
                self.assertTrue(result["ok"])

    def test_private_cockpit_project_is_removed_before_rename(self):
        request = self.cockpit_request()
        original = Path.rename

        def checked_rename(path, target):
            if str(target) == request["output"]:
                self.assertFalse((path / "project").exists())
            return original(path, target)

        with mock.patch.object(Path, "rename", checked_rename):
            result = donor_cockpit.prepare_cockpit(request)
        self.assertFalse((Path(result["output"]) / "project").exists())

    def test_many_parts_share_a_smaller_triangle_reserve(self):
        vertices = [(1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)]
        faces = [(0, 2, 4), (2, 1, 4), (1, 3, 4), (3, 0, 4),
                 (2, 0, 5), (1, 2, 5), (3, 1, 5), (0, 3, 5)]
        corners = [(vertices[index], [0, 0, 1], [0, 0]) for face in faces for index in face]
        mesh = authored_bwmesh([("hip", "torso", 0, corners)] * 50)
        textures = authored_bwtex([(f"part_{i}", 1, 1, b"\0\0") for i in range(50)])
        run, _ = make_run(self.root)
        controller = json.loads((run / "controller-0.json").read_bytes())
        result = build_mech_base.build_base(controller, mesh, textures, target_triangles=300)
        self.assertEqual(sum(len(model["polygons"]) for model in result["models"]), 300)

    def test_welding_caps_the_part_minimum_at_surviving_faces(self):
        colour = {"r": 10, "g": 20, "b": 30}
        corners = [(p, colour) for p in ([0, 0, 0], [1, 0, 0], [0, 1, 0])]
        corners += [(p, colour) for p in ([0, 0, 0], [0.000001, 0, 0], [0, 0.000001, 0])]
        reduced = simplify(corners, 1, minimum=2)
        self.assertEqual(len(reduced), 3)

    def test_normal_recipe_matches_union_and_each_lod_uses_its_share(self):
        request = self.surfaces_request()
        conversion = Path(request["conversion"])
        textures = authored_bwtex([("distance", 1, 1, b"\0\0")])
        path = conversion / "authored-lod1.bwtex"
        path.write_bytes(textures)
        report = json.loads((conversion / "report.json").read_bytes())
        report["lods"][1]["bwtex"] = file_record(path, conversion)
        write_json(conversion / "report.json", report)
        recipe = {"material_0": {"file": "normal.png", "strength": 10.2}, "distance": None}
        write_json(Path(request["recipe"]), recipe)
        # The lower-level baker also accepts the full two-model recipe.
        self.assertEqual(read_bwnrm2(prepare(textures, recipe, self.root)), ([0xFFFFFFFF], []))
        result = donor_surfaces.prepare_surfaces(request)
        close, distance = [read_bwnrm2(Path(path).read_bytes()) for path in result["normals"]]
        self.assertEqual(close[1][0][0], "material_0")
        self.assertEqual(distance, ([0xFFFFFFFF], []))

    def count_input_reads(self, paths):
        counts = Counter()
        original = Path.open

        def counted(path, mode="r", *args, **kwargs):
            if path in paths and mode == "rb":
                counts[path] += 1
            return original(path, mode, *args, **kwargs)

        return counts, mock.patch.object(Path, "open", counted)

    def test_bases_hash_and_build_one_read_of_each_input(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        paths = {p for folder in (run, conversion) for p in folder.iterdir() if p.is_file()}
        counts, patch = self.count_input_reads(paths)
        with patch:
            donor_bases.build_native_bases(self.bases_request(run, conversion))
        self.assertTrue(counts)
        self.assertTrue(all(count == 1 for count in counts.values()), counts)

    def test_surfaces_hash_bake_and_report_one_read_of_each_input(self):
        request = self.surfaces_request()
        paths = set(Path(request["conversion"]).iterdir()) | {
            Path(request["recipe"]), self.root / "normal.png"}
        original = (self.root / "normal.png").read_bytes()
        counts, patch = self.count_input_reads(paths)
        with patch:
            result = donor_surfaces.prepare_surfaces(request)
        self.assertTrue(all(count == 1 for count in counts.values()), counts)
        report = json.loads(Path(result["report"]).read_bytes())
        self.assertEqual(report["inputs"]["normal_maps"]["normal.png"], {
            "path": "normal.png", "bytes": len(original),
            "sha256": hashlib.sha256(original).hexdigest()})

    def test_bases_report_hashes_the_bytes_consumed_before_input_replacement(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        candidate_path = run / "project.candidate.json"
        original_candidate = candidate_path.read_bytes()
        texture_path = conversion / "authored-lod1.bwtex"
        original_texture = texture_path.read_bytes()
        build = build_mech_base.build_base

        def replace_inputs(*args, **kwargs):
            candidate_path.write_bytes(b"replaced after validation")
            texture_path.write_bytes(b"replaced after validation")
            return build(*args, **kwargs)

        with mock.patch("donor_bases.build_base", side_effect=replace_inputs):
            result = donor_bases.build_native_bases(self.bases_request(run, conversion))
        report = json.loads(Path(result["report"]).read_bytes())
        self.assertEqual(report["inputs"]["run/project.candidate.json"]["sha256"],
                         hashlib.sha256(original_candidate).hexdigest())
        self.assertEqual(report["conversion_inputs"]["conversion/authored-lod1.bwtex"]["sha256"],
                         hashlib.sha256(original_texture).hexdigest())

    def test_surfaces_bakes_and_reports_captured_png_after_input_replacement(self):
        request = self.surfaces_request()
        path = self.root / "normal.png"
        original_png = path.read_bytes()
        original_recipe = Path(request["recipe"]).read_bytes()
        original_prepare = donor_surfaces.prepare

        def replace_inputs(*args, **kwargs):
            write_normal_png(path, [[(0, 0, 255)]])
            Path(request["recipe"]).write_bytes(b"replaced after validation")
            return original_prepare(*args, **kwargs)

        with mock.patch("donor_surfaces.prepare", side_effect=replace_inputs):
            result = donor_surfaces.prepare_surfaces(request)
        report = json.loads(Path(result["report"]).read_bytes())
        self.assertEqual(report["inputs"]["recipe"]["sha256"],
                         hashlib.sha256(original_recipe).hexdigest())
        self.assertEqual(report["inputs"]["normal_maps"]["normal.png"]["sha256"],
                         hashlib.sha256(original_png).hexdigest())
        for output in result["normals"]:
            _, images = read_bwnrm2(Path(output).read_bytes())
            self.assertEqual(images[0][4], expected_bake([[(200, 128, 255)]]))

    def test_verified_record_rejects_bad_metadata_before_read(self):
        path = self.root / "input.bin"
        path.write_bytes(b"data")
        record = file_record(path, self.root)
        for value in (True, "4", -1, 512 * 1024 * 1024 + 1):
            with self.subTest(bytes=value), mock.patch.object(
                    Path, "open", side_effect=AssertionError("Read before metadata check")):
                with self.assertRaises(donor_bases.BasesError):
                    donor_bases._verified_record(self.root, {**record, "bytes": value}, "input")

    def test_verified_record_checks_disk_size_before_read(self):
        path = self.root / "input.bin"
        path.write_bytes(b"data")
        record = file_record(path, self.root)
        with mock.patch.object(Path, "open", side_effect=AssertionError("Read before size check")):
            with self.assertRaises(donor_bases.BasesError):
                donor_bases._verified_record(self.root, {**record, "bytes": 3}, "input")

    def test_base_refuses_huge_finite_coordinates_after_transforms(self):
        run, _ = make_run(self.root)
        controller = json.loads((run / "controller-0.json").read_bytes())
        textures = authored_bwtex([("paint", 1, 1, b"\0\0")])
        for scale in (1e10, 3e38):
            mesh = authored_bwmesh([("hip", "torso", 0, triangle_corners(scale))])
            with self.subTest(scale=scale), self.assertRaisesRegex(ValueError, "coordinate|vertex"):
                build_mech_base.build_base(controller, mesh, textures)

    def test_stock_eye_and_cage_refuse_bad_values_without_traceback(self):
        candidate = {"model": "walker", "motion_donor": "bastion"}
        definition = self.root / "definition.json"
        for eye, cage in ((["bad", "0", "0"], "safe"),
                          (["1e100", "0", "0"], "safe"),
                          (["0", "0", "0"], 'bad\") injected'),
                          (["0", "0", "0"], "../escape")):
            write_json(definition, [["desired_pos", eye], ["cage", [cage]]])
            with self.subTest(eye=eye, cage=cage), self.assertRaises(donor_bases.BasesError):
                donor_cockpit._stock_share({"definition": str(definition)}, self.root,
                                           candidate, self.root / "output")

    def test_non_object_conversion_lod_is_a_normal_refusal(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        path = conversion / "report.json"
        report = json.loads(path.read_bytes())
        report["lods"][0] = None
        write_json(path, report)
        with self.assertRaises(donor_bases.BasesError):
            donor_bases.build_native_bases(self.bases_request(run, conversion))
        request = self.surfaces_request()
        report["lods"][0] = []
        write_json(path, report)
        with self.assertRaises(donor_bases.BasesError):
            donor_surfaces.prepare_surfaces(request)

    def test_non_object_candidate_lod_is_a_normal_refusal(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        path = run / "project.candidate.json"
        candidate = json.loads(path.read_bytes())
        candidate["lods"][0] = None
        write_json(path, candidate)
        report_path = run / "fit-report.json"
        report = json.loads(report_path.read_bytes())
        report["candidate"] = file_record(path, run)
        write_json(report_path, report)
        with self.assertRaisesRegex(donor_bases.BasesError, "LOD objects"):
            donor_bases.build_native_bases(self.bases_request(run, conversion))


if __name__ == "__main__":
    unittest.main()
