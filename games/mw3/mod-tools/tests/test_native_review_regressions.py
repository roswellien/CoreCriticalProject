"""Authored regressions for the native base, surface and cockpit review (#1409)."""

import builtins
import contextlib
import hashlib
import importlib.util
import json
import os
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
import prepare_mech_normals
from donor_fit import run_donor_fit
from mech_base_simplify import simplify
from prepare_mech_normals import prepare
from test_donor_bases import (
    IDENTITY16, authored_bwmesh, authored_bwtex, field, file_record, make_run,
    triangle_corners, write_json,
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
        # A real project subfolder with real, valid PNGs at the escape locations,
        # so only the path and size checks can refuse them.
        project = self.root / "sub" / "project"
        write_normal_png(project / "images" / "frame.png", [[(40, 80, 120)]])
        write_normal_png(self.root / "sub" / "outside.png", [[(1, 2, 3)]])
        write_normal_png(project / "big.png", [[(9, 9, 9)]])
        request["project"] = str(project)
        for relative in ("../outside.png", "C:/outside.png", "images\\frame.png"):
            section = cockpit_section()
            section["materials"]["Frame"] = {"image": relative,
                                                "output_name": "walker_cpit_frame"}
            write_json(Path(request["section"]), section)
            with self.subTest(relative=relative), mock.patch.object(
                    donor_cockpit.cockpit_module, "build_cockpit",
                    side_effect=AssertionError("converted despite the bad image path")):
                with self.assertRaisesRegex(donor_bases.BasesError,
                                            "Unsafe relative input path"):
                    donor_cockpit.prepare_cockpit(request)
        section = cockpit_section()
        section["materials"]["Frame"] = {"image": "big.png",
                                            "output_name": "walker_cpit_frame"}
        write_json(Path(request["section"]), section)
        with mock.patch.object(donor_cockpit, "MAX_IMAGE_BYTES", 4), mock.patch.object(
                donor_cockpit.cockpit_module, "build_cockpit",
                side_effect=AssertionError("converted despite the oversized image")):
            with self.assertRaisesRegex(donor_bases.BasesError, "exceeds"):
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
        """Count binary opens of `paths` through both Path.open and builtins.open, so a
        re-read through either (PIL opens via builtins.open) is caught."""
        counts = Counter()
        paths = {Path(path) for path in paths}
        original_path_open = Path.open
        original_builtin_open = builtins.open
        inside_path_open = [0]

        def counted_path_open(path, mode="r", *args, **kwargs):
            if "b" in mode and Path(path) in paths:
                counts[Path(path)] += 1
            inside_path_open[0] += 1
            try:
                return original_path_open(path, mode, *args, **kwargs)
            finally:
                inside_path_open[0] -= 1

        def counted_builtin_open(file, mode="r", *args, **kwargs):
            # Path.open delegates to io.open, not builtins.open, so a nested call is
            # only counted when it did not come through the patched Path.open.
            if (inside_path_open[0] == 0 and "b" in mode
                    and isinstance(file, (str, os.PathLike)) and Path(file) in paths):
                counts[Path(file)] += 1
            return original_builtin_open(file, mode, *args, **kwargs)

        stack = contextlib.ExitStack()
        stack.enter_context(mock.patch.object(Path, "open", counted_path_open))
        stack.enter_context(mock.patch("builtins.open", counted_builtin_open))
        return counts, stack

    def test_bases_hash_and_build_one_read_of_each_input(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        expected = ({run / name for name in ("project.candidate.json", "fit-report.json",
                                             "controller-0.json", "controller-1.json",
                                             "lod0.json", "lod1.json")}
                    | {path for path in conversion.iterdir() if path.is_file()})
        counts, patch = self.count_input_reads(expected)
        with patch:
            donor_bases.build_native_bases(self.bases_request(run, conversion))
        self.assertEqual(set(counts), expected)
        self.assertTrue(all(count == 1 for count in counts.values()), counts)

    def test_surfaces_hash_bake_and_report_one_read_of_each_input(self):
        request = self.surfaces_request()
        conversion = Path(request["conversion"])
        expected = ({conversion / "report.json",
                     conversion / "authored-lod0.bwtex", conversion / "authored-lod1.bwtex",
                     Path(request["recipe"]), self.root / "normal.png"})
        original = (self.root / "normal.png").read_bytes()
        counts, patch = self.count_input_reads(expected)
        with patch:
            result = donor_surfaces.prepare_surfaces(request)
        self.assertEqual(set(counts), expected)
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

    # --- Review 1 A / Gemini 1: the converter's 512 MiB scene limit, streaming checks ---

    def test_oversized_input_record_gets_its_own_message_not_malformed(self):
        path = self.root / "scene.json"
        path.write_bytes(b"{}")
        record = file_record(path, self.root)
        with self.assertRaises(donor_bases.BasesError) as raised:
            donor_bases._verified_record(self.root, {**record, "bytes": record["bytes"] + 1},
                                         "scene", limit=record["bytes"])
        message = str(raised.exception)
        self.assertIn(f"over the {record['bytes']}-byte limit", message)
        self.assertNotIn("Malformed", message)

    def test_fit_lods_are_stream_verified_with_the_512_mib_limit(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        captured = []
        original = donor_bases._verified_record

        def spy(root, record, label, *, inputs=None, limit=donor_bases.MAX_INPUT_BYTES,
                stream=False):
            captured.append((label, limit, stream))
            return original(root, record, label, inputs=inputs, limit=limit, stream=stream)

        with mock.patch.object(donor_bases, "_verified_record", spy):
            donor_bases.build_native_bases(self.bases_request(run, conversion))
        lods = [entry for entry in captured if entry[0] == "fit-report.lods"]
        self.assertEqual(len(lods), 2)
        for _label, limit, stream in lods:
            self.assertEqual(limit, 512 * 1024 * 1024)
            self.assertTrue(stream)

    def test_cockpit_scene_is_verified_with_the_converters_512_mib_limit(self):
        request = self.cockpit_request()
        captured = []
        original = donor_cockpit._verified_record

        def spy(root, record, label, *, inputs=None, limit=donor_bases.MAX_INPUT_BYTES,
                stream=False):
            captured.append((label, limit, stream))
            return original(root, record, label, inputs=inputs, limit=limit, stream=stream)

        with mock.patch.object(donor_cockpit, "_verified_record", spy):
            donor_cockpit.prepare_cockpit(request)
        scenes = [entry for entry in captured if entry[0] == "cockpit"]
        self.assertEqual(len(scenes), 1)
        self.assertEqual(scenes[0][1], 512 * 1024 * 1024)

    def test_cockpit_separate_base_source_is_streamed_with_the_512_mib_limit(self):
        request = self.cockpit_request()
        section = cockpit_section()
        section.pop("screens")
        section["base"] = {"mode": "authored", "objects": ["Cockpit", "Canopy"],
                           "source": "base.json"}
        request["project"] = str(self.root)
        scene = json.loads((Path(request["run"]) / "cockpit.json").read_bytes())
        scene["objects"] = scene["objects"][:2]
        write_json(self.root / "base.json", scene)
        write_json(Path(request["section"]), section)
        copied = []
        original = donor_bases.InputSnapshot.copy

        def spy(snapshot, path, label, destination, limit=donor_bases.MAX_INPUT_BYTES):
            copied.append((Path(path), limit))
            return original(snapshot, path, label, destination, limit)

        with mock.patch.object(donor_bases.InputSnapshot, "copy", spy):
            result = donor_cockpit.prepare_cockpit(request)
        self.assertTrue(result["ok"])
        self.assertEqual([(path.name, limit) for path, limit in copied],
                         [("base.json", 512 * 1024 * 1024)])

    def test_fit_report_must_pin_the_candidate_and_lod_files(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        report = json.loads((run / "fit-report.json").read_bytes())
        report["candidate"] = file_record(run / "preset.json", run)
        write_json(run / "fit-report.json", report)
        with self.assertRaisesRegex(donor_bases.BasesError, "project.candidate.json"):
            donor_bases.build_native_bases(self.bases_request(run, conversion))

    def test_fit_report_lods_must_point_at_their_accepted_scenes(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        report = json.loads((run / "fit-report.json").read_bytes())
        report["lods"][0] = file_record(run / "preset.json", run)
        write_json(run / "fit-report.json", report)
        with self.assertRaisesRegex(donor_bases.BasesError, "accepted source scene"):
            donor_bases.build_native_bases(self.bases_request(run, conversion))

    def test_cockpit_fit_report_must_pin_the_candidate_file(self):
        request = self.cockpit_request()
        run = Path(request["run"])
        report = json.loads((run / "fit-report.json").read_bytes())
        report["candidate"] = file_record(run / "preset.json", run)
        write_json(run / "fit-report.json", report)
        with self.assertRaisesRegex(ValueError, "project.candidate.json"):
            donor_cockpit.prepare_cockpit(request)

    # --- Review 1 B / Gemini 3: an authored base sharing the cockpit's own file ---

    def test_authored_base_sharing_the_cockpit_file_with_screens_is_refused(self):
        request = self.cockpit_request()
        for source in ("cockpit.json", "./cockpit.json"):
            section = cockpit_section()  # keeps its screens
            section["base"] = {"mode": "authored", "source": source}
            write_json(Path(request["section"]), section)
            with self.subTest(source=source), self.assertRaisesRegex(
                    donor_bases.BasesError, "separate base file"):
                donor_cockpit.prepare_cockpit(request)
        self.assertFalse(Path(request["output"]).exists())

    def test_authored_base_sharing_the_cockpit_file_needs_objects_like_the_converter(self):
        request = self.cockpit_request()
        section = cockpit_section()
        section.pop("screens")
        section["source"] = "cockpit.glb"
        section["base"] = {"mode": "authored", "source": "cockpit.glb"}
        write_json(Path(request["section"]), section)
        with self.assertRaisesRegex(ValueError, "collection or objects"):
            donor_cockpit.prepare_cockpit(request)

    def test_authored_base_sharing_the_cockpit_file_without_screens_still_works(self):
        request = self.cockpit_request()
        section = cockpit_section()
        section.pop("screens")
        section["base"] = {"mode": "authored", "source": "cockpit.json",
                           "objects": ["Cockpit", "Canopy", "Screen"]}
        write_json(Path(request["section"]), section)
        request["output"] = str(self.root / "cockpit-shared")
        result = donor_cockpit.prepare_cockpit(request)
        self.assertTrue(result["ok"])

    # --- Review 1 C: a part that vanishes in the 0.1 mm weld ---

    def tiny_triangles(self, count):
        """`count` triangles so small that the 0.1 mm weld collapses every face."""
        corners = []
        for index in range(count):
            offset = (index % 7) * 1e-7
            for point in ((offset, 0.0, 0.0), (offset + 1e-6, 0.0, 0.0), (offset, 1e-6, 0.0)):
                corners.append((list(point), [0.0, 0.0, 1.0], [0.0, 0.0]))
        return corners

    def test_part_vanishing_in_the_weld_is_refused_when_it_is_the_controls_only_geometry(self):
        run, _ = make_run(self.root)
        controller = json.loads((run / "controller-0.json").read_bytes())
        textures = authored_bwtex([("paint", 1, 1, b"\0\0")])
        mesh = authored_bwmesh([("hip", "torso", 0, self.tiny_triangles(2))])
        with self.assertRaisesRegex(ValueError, "hip"):
            build_mech_base.build_base(controller, mesh, textures, target_triangles=1)

    def test_vanished_part_is_left_out_with_a_warning_when_the_control_keeps_geometry(self):
        run, _ = make_run(self.root)
        controller = json.loads((run / "controller-0.json").read_bytes())
        textures = authored_bwtex([("paint", 1, 1, b"\0\0"), ("paint2", 1, 1, b"\0\0")])
        mesh = authored_bwmesh([
            ("hip", "torso", 0, self.tiny_triangles(2)),
            ("hip", "lfoot", 0, triangle_corners()),
        ])
        warnings = []
        result = build_mech_base.build_base(controller, mesh, textures,
                                            target_triangles=2, warnings=warnings)
        self.assertTrue(any("hip" in warning for warning in warnings), warnings)
        names = [node["name"] for node in result["nodes"]]
        self.assertEqual(result["nodes"][names.index("torso")]["model_index"], -1)
        self.assertNotEqual(result["nodes"][names.index("lfoot")]["model_index"], -1)

    def test_vanished_part_warning_reaches_the_bases_report(self):
        run, conversion = make_run(self.root)
        self.record_controllers(run)
        # LOD 0 has a 700-triangle sub-0.1 mm part (reduced, so the weld runs and
        # removes it) next to one surviving triangle on the same owner control.
        mesh = authored_bwmesh([
            ("hip", "torso", 0, self.tiny_triangles(700)),
            ("hip", "lfoot", 0, triangle_corners()),
        ])
        textures = authored_bwtex([("m0", 1, 1, b"\0\0"), ("m1", 1, 1, b"\0\0")])
        (conversion / "authored-lod0.bwmesh").write_bytes(mesh)
        (conversion / "authored-lod0.bwtex").write_bytes(textures)
        report = json.loads((conversion / "report.json").read_bytes())
        report["lods"][0]["bwmesh"] = file_record(conversion / "authored-lod0.bwmesh", conversion)
        report["lods"][0]["bwtex"] = file_record(conversion / "authored-lod0.bwtex", conversion)
        write_json(conversion / "report.json", report)
        result = donor_bases.build_native_bases(self.bases_request(run, conversion))
        report_document = json.loads(Path(result["report"]).read_bytes())
        self.assertTrue(any("hip" in warning for warning in report_document["warnings"]),
                        report_document["warnings"])

    # --- Review 1 D / Gemini 9: standalone prepare_mech_normals ---

    def test_prepare_refuses_a_recipe_that_is_not_an_object(self):
        textures = authored_bwtex([("material_0", 1, 1, b"\0\0")])
        with self.assertRaisesRegex(ValueError, "object"):
            prepare(textures, ["material_0"], self.root)

    def test_standalone_prepare_refuses_materials_the_model_does_not_have(self):
        textures = authored_bwtex([("material_0", 1, 1, b"\0\0")])
        (self.root / "t.bwtex").write_bytes(textures)
        write_json(self.root / "maps.json", {"material_0": None, "extra": None})
        output = self.root / "out.bwnrm2"
        arguments = ["prepare_mech_normals",
                     "--textures", str(self.root / "t.bwtex"),
                     "--maps", str(self.root / "maps.json"),
                     "--output", str(output)]
        with mock.patch.object(sys, "argv", arguments):
            with self.assertRaises(SystemExit):
                prepare_mech_normals.main()
        self.assertFalse(output.exists())
        # The exact model share is accepted standalone.
        write_json(self.root / "maps.json", {"material_0": None})
        with mock.patch.object(sys, "argv", arguments):
            prepare_mech_normals.main()
        self.assertTrue(output.exists())

    def test_decompression_bomb_in_a_normal_map_is_a_plain_refusal(self):
        from PIL import Image

        textures = authored_bwtex([("material_0", 1, 1, b"\0\0")])
        recipe = {"material_0": {"file": "normal.png", "strength": 10.2}}
        write_normal_png(self.root / "normal.png", [[(200, 128, 255)]])
        with mock.patch.object(Image, "open",
                               side_effect=Image.DecompressionBombError("bomb")):
            with self.assertRaisesRegex(ValueError, "pixel limit"):
                prepare(textures, recipe, self.root)

    # --- Gemini 2: one read of every cockpit input, overlays recorded ---

    def test_cockpit_hash_convert_and_report_one_read_of_each_input(self):
        request = self.cockpit_request()
        run, bases, conversion = (Path(request["run"]), Path(request["bases"]),
                                  Path(request["conversion"]))
        expected = ({run / name for name in ("project.candidate.json", "fit-report.json",
                                             "controller-0.json", "controller-1.json",
                                             "cockpit.json")}
                    | {path for path in bases.iterdir() if path.is_file()}
                    | {conversion / "report.json", Path(request["section"])})
        counts, patch = self.count_input_reads(expected)
        with patch:
            donor_cockpit.prepare_cockpit(request)
        self.assertEqual(set(counts), expected)
        self.assertTrue(all(count == 1 for count in counts.values()), counts)

    def test_cockpit_overlays_are_read_once_and_recorded(self):
        request = self.cockpit_request()
        overlays = self.root / "overlays.json"
        write_json(overlays, {"version": 1, "sounds": [{"name": "s"}],
                              "images": [{"name": "icon", "file": "i"}]})
        request["overlays"] = str(overlays)
        counts, patch = self.count_input_reads({overlays})
        with patch:
            result = donor_cockpit.prepare_cockpit(request)
        self.assertEqual(dict(counts), {overlays: 1})
        report = json.loads(Path(result["report"]).read_bytes())
        self.assertEqual(report["inputs"]["overlays"], {
            "path": "overlays.json", "bytes": overlays.stat().st_size,
            "sha256": hashlib.sha256(overlays.read_bytes()).hexdigest()})

    def test_cockpit_non_string_overlays_is_refused(self):
        request = self.cockpit_request()
        request["overlays"] = 123
        with self.assertRaisesRegex(donor_bases.BasesError, "overlays"):
            donor_cockpit.prepare_cockpit(request)

    # --- Gemini 4: one bounded BWTEX1 parser ---

    def test_bwtex1_names_are_bounded_in_one_pass(self):
        def bwtex(batches, count, indices, images):
            out = bytearray(b"BWTEX1\0\0")
            out += struct.pack("<II", batches, count)
            out += struct.pack(f"<{len(indices)}I", *indices)
            for name, width, height in images:
                out += name.encode("ascii").ljust(32, b"\0")
                out += struct.pack("<IIQ", width, height, 0)
                out += b"\0" * (width * height * 2)
            return bytes(out)

        names, batch_names = donor_surfaces._bwtex1_names(
            bwtex(2, 2, [1, 0], [("a", 1, 1), ("b", 1, 1)]))
        self.assertEqual(names, ["a", "b"])
        self.assertEqual(batch_names, ["b", "a"])
        cases = (
            (300, 1, [0], [("a", 1, 1)], "Invalid texture counts"),
            (1, 300, [0], [("a", 1, 1)], "Invalid texture counts"),
            (1, 2, [5], [("a", 1, 1), ("b", 1, 1)], "Invalid texture index"),
            (1, 2, [0], [("a", 1, 1), ("a", 1, 1)], "duplicate image name"),
            (1, 1, [0], [("a", 5000, 1)], "Invalid texture dimensions"),
            (1, 1, [0], [("a/b", 1, 1)], "Invalid or duplicate image name"),
        )
        for batches, count, indices, images, message in cases:
            with self.subTest(message=message), self.assertRaisesRegex(
                    donor_bases.BasesError, message):
                donor_surfaces._bwtex1_names(bwtex(batches, count, indices, images))

    # --- Gemini 5: maps are bounded and read only after validation ---

    def test_surfaces_validates_conversion_before_reading_any_map(self):
        request = self.surfaces_request()
        report = json.loads((Path(request["conversion"]) / "report.json").read_bytes())
        report["model"] = "Bad Name"
        write_json(Path(request["conversion"]) / "report.json", report)
        counts, patch = self.count_input_reads({self.root / "normal.png"})
        with patch, self.assertRaises(donor_bases.BasesError):
            donor_surfaces.prepare_surfaces(request)
        self.assertEqual(counts, Counter())

    def test_surfaces_enforces_the_cumulative_map_byte_budget_before_reading(self):
        request = self.surfaces_request()
        with mock.patch.object(donor_surfaces, "MAX_TOTAL_MAP_BYTES", 10):
            counts, patch = self.count_input_reads({self.root / "normal.png"})
            with patch, self.assertRaisesRegex(donor_bases.BasesError, "budget"):
                donor_surfaces.prepare_surfaces(request)
        self.assertEqual(counts, Counter())

    def test_surfaces_caps_supplied_maps_per_lod_before_reading(self):
        request = self.surfaces_request()
        conversion = Path(request["conversion"])
        textures = authored_bwtex([("m0", 1, 1, b"\0\0"), ("m1", 1, 1, b"\0\0"),
                                   ("m2", 1, 1, b"\0\0")])
        for lod in (0, 1):
            path = conversion / f"authored-lod{lod}.bwtex"
            path.write_bytes(textures)
        report = json.loads((conversion / "report.json").read_bytes())
        for lod in (0, 1):
            report["lods"][lod]["bwtex"] = file_record(
                conversion / f"authored-lod{lod}.bwtex", conversion)
        write_json(conversion / "report.json", report)
        recipe = {f"m{i}": {"file": f"n{i}.png", "strength": 10.2} for i in range(3)}
        for i in range(3):
            write_normal_png(self.root / f"n{i}.png", [[(200, 128, 255)]])
        write_json(Path(request["recipe"]), recipe)
        with mock.patch.object(donor_surfaces, "MAX_LOD_MAPS", 2):
            counts, patch = self.count_input_reads({self.root / f"n{i}.png" for i in range(3)})
            with patch, self.assertRaisesRegex(donor_bases.BasesError, "per LOD"):
                donor_surfaces.prepare_surfaces(request)
        self.assertEqual(counts, Counter())

    # --- Gemini 6: child indices, null child lists, no recursion ---

    def test_constructor_subtree_checks_the_first_child_index(self):
        run, _ = make_run(self.root)
        controller = json.loads((run / "controller-0.json").read_bytes())
        controller["nodes"][0]["child_indices"] = [9999]
        with self.assertRaisesRegex(donor_bases.BasesError, "Invalid controller child"):
            donor_bases.constructor_subtree(controller["nodes"], 0, "LOD 0")

    def test_constructor_subtree_survives_a_deep_chain_without_recursion(self):
        nodes = [{"name": "root", "parent_indices": [], "child_indices": [1]}]
        for index in range(1, 1200):
            nodes.append({"name": f"chain{index}", "parent_indices": [index - 1],
                          "child_indices": [index + 1] if index < 1199 else []})
        nodes[1]["name"] = "hip"
        names, root_name, surviving = donor_bases.constructor_subtree(nodes, 0, "LOD 0")
        self.assertEqual(root_name, "hip")
        # Every node survives except the root above the hip.
        self.assertEqual(surviving, set(range(1, 1200)))

    def test_null_child_indices_mean_no_children_in_the_base_build(self):
        run, conversion = make_run(self.root)
        controller = json.loads((run / "controller-0.json").read_bytes())
        controller["nodes"][2]["child_indices"] = None  # the torso leaf
        write_json(run / "controller-0.json", controller)
        self.record_controllers(run)
        self.assertTrue(donor_bases.build_native_bases(
            self.bases_request(run, conversion))["ok"])

    def test_build_base_bounds_a_deep_chain_without_recursion(self):
        nodes = [{"name": "hip", "parent_indices": [], "child_indices": [1],
                  "data": {"Object3d": {"transform": "Initial"}}}]
        for index in range(1, 1200):
            nodes.append({"name": f"chain{index}", "parent_indices": [index - 1],
                          "child_indices": [index + 1] if index < 1199 else [],
                          "data": {"Object3d": {"transform": "Initial"}}})
        controller = {"nodes": nodes, "models": []}
        textures = authored_bwtex([("paint", 1, 1, b"\0\0")])
        mesh = authored_bwmesh([("hip", "hip", 0, triangle_corners())])
        result = build_mech_base.build_base(controller, mesh, textures)
        self.assertTrue(result["nodes"][-1]["node_bbox"])

    # --- Gemini 7: float32 proper rotations and normalized reference names ---

    def test_reflection_or_scaled_reference_is_refused_and_named(self):
        for matrix in ([1, 0, 0, 0, 0, 1, 0, 3, 0, 0, -1, 0, 0, 0, 0, 1],
                       [2, 0, 0, 0, 0, 2, 0, 3, 0, 0, 2, 0, 0, 0, 0, 1]):
            def mutate(controller, matrix=matrix):
                controller["references"]["torso"] = matrix
                return controller

            run, conversion = make_run(self.root, mutate_controller_1=mutate)
            self.record_controllers(run)
            with self.subTest(matrix=matrix), self.assertRaisesRegex(
                    donor_bases.BasesError, "torso.*proper rotation"):
                donor_bases.build_native_bases(self.bases_request(run, conversion))

    def test_standing_agreement_compares_reference_names_after_normalizing(self):
        def mutate(controller):
            references = controller["references"]
            torso = list(references.pop("torso"))
            torso[7] = 3.5  # a real shift once compared under the normalized name
            references["Torso"] = torso
            return controller

        run, conversion = make_run(self.root, mutate_controller_1=mutate)
        self.record_controllers(run)
        with self.assertRaisesRegex(donor_bases.BasesError, "torso"):
            donor_bases.build_native_bases(self.bases_request(run, conversion))

    # --- Gemini 8: bases roles, run records, corrupt cockpit record, project null ---

    def test_cockpit_bases_report_must_have_exactly_the_three_roles(self):
        request = self.cockpit_request()
        for role in ("close", "materials"):
            report = json.loads((Path(request["bases"]) / "bases-report.json").read_bytes())
            del report["roles"][role]
            write_json(Path(request["bases"]) / "bases-report.json", report)
            with self.subTest(role=role), self.assertRaisesRegex(
                    donor_bases.BasesError, "close, distance and materials"):
                donor_cockpit.prepare_cockpit(request)

    def test_cockpit_bases_report_must_pin_all_accepted_run_records(self):
        request = self.cockpit_request()
        report = json.loads((Path(request["bases"]) / "bases-report.json").read_bytes())
        del report["inputs"]["run/controller-0.json"]
        write_json(Path(request["bases"]) / "bases-report.json", report)
        with self.assertRaisesRegex(donor_bases.BasesError, "controller-0.json"):
            donor_cockpit.prepare_cockpit(request)

    def test_cockpit_refuses_a_corrupt_fit_report_cockpit_record(self):
        request = self.cockpit_request()
        run = Path(request["run"])
        report = json.loads((run / "fit-report.json").read_bytes())
        report["cockpit"] = "cockpit.json"
        write_json(run / "fit-report.json", report)
        with self.assertRaisesRegex(ValueError, "donor-fit-report"):
            donor_cockpit.prepare_cockpit(request)

    def test_cockpit_accepts_project_null_when_no_project_input_is_needed(self):
        request = self.cockpit_request()
        request["project"] = None
        result = donor_cockpit.prepare_cockpit(request)
        self.assertTrue(result["ok"])

    # --- Gemini 9: truncated BWNRM2 bindings ---

    def test_read_bwnrm2_refuses_truncated_bindings(self):
        with self.assertRaisesRegex(donor_bases.BasesError, "Truncated BWNRM2 bindings"):
            donor_surfaces.read_bwnrm2(b"BWNRM2\0\0" + struct.pack("<II", 1, 0))

    # --- Gemini 10: expect digests are checked before reading ---

    def test_expect_digest_shape_is_checked_before_the_file_is_read(self):
        run, conversion = make_run(self.root)
        request = self.bases_request(run, conversion)
        request["expect"] = {"controller-0.json": "not-a-digest"}
        with mock.patch.object(Path, "open",
                               side_effect=AssertionError("read before digest check")):
            with self.assertRaises(donor_bases.BasesError) as raised:
                donor_bases.build_native_bases(request)
        self.assertIn("64 lowercase hex", str(raised.exception))

    # --- Gemini 13: the batch owner must be the visibility's owning control ---

    def mesh_with_references(self, batches, references):
        out = bytearray(b"BWMESH4\0")
        out += struct.pack("<4I", len(batches), 1, len(references), 1)
        out += struct.pack("<5d", *([0.0] * 5))
        out += field("Pelvis") + field("hip") + struct.pack("<i", -1)
        out += struct.pack("<16d", *IDENTITY16)
        for name, matrix in references.items():
            out += field(name) + struct.pack("<16d", *matrix)
        for owner, visibility, bone, corners in batches:
            out += field(owner) + field(visibility)
            out += struct.pack("<III", bone, len(corners), 0xFFFFFFFF)
            for position, normal, uv in corners:
                out += struct.pack("<8f", *position, *normal, *uv)
            if bone == 0xFFFFFFFF:
                out += struct.pack(f"<{len(corners)}I", *range(len(corners)))
        return bytes(out)

    def test_batch_owner_must_be_the_visibilities_owning_reference_control(self):
        run, _ = make_run(self.root)
        controller = json.loads((run / "controller-0.json").read_bytes())
        textures = authored_bwtex([("paint", 1, 1, b"\0\0")])
        hip = [1, 0, 0, 0, 0, 1, 0, 2, 0, 0, 1, 0, 0, 0, 0, 1]
        torso = [1, 0, 0, 0, 0, 1, 0, 3, 0, 0, 1, 0, 0, 0, 0, 1]
        # The mesh carries both references, so the torso visibility's nearest
        # reference control is torso, not the batch owner hip.
        mesh = self.mesh_with_references([("hip", "torso", 0, triangle_corners())],
                                         {"hip": hip, "torso": torso})
        with self.assertRaisesRegex(ValueError, "owning reference control"):
            build_mech_base.build_base(controller, mesh, textures)


if __name__ == "__main__":
    unittest.main()
