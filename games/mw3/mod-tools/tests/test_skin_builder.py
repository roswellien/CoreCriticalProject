"""Skin authoring contracts, using only the converter's authored triangle fixture."""

import copy
import json
import struct
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import pack_builder
import skin_builder as skins
from mech_model_converter import convert
from test_mech_model_converter import fixture


class SkinBuilderTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        project, scene = fixture()
        image = Image.new("RGB", (2, 2))
        image.putdata([(255, 0, 0), (0, 255, 0), (0, 0, 255), (128, 128, 128)])
        image.save(self.root / "paint.png")
        project["materials"] = {"paint": {"image": "paint.png"}}
        # Two material slots catch incomplete imports and binding-order loss.
        scene["objects"].append(copy.deepcopy(scene["objects"][0]))
        scene["objects"][1]["name"] = "window"
        scene["objects"][1]["material"] = "glass"
        project["materials"]["glass"] = {"color": [0.25, 0.5, 0.75]}
        for lod in project["lods"]:
            lod["parts"]["window"] = copy.deepcopy(lod["parts"]["armor"])
        (self.root / "scene.json").write_text(json.dumps(scene))
        (self.root / "model.json").write_text(json.dumps(project))
        convert(self.root / "model.json", self.root / "model")
        self.source = self.root / "source"
        self.source.mkdir()
        visuals = []
        for lod in (0, 1):
            files = {}
            for role, suffix in (("mesh", "bwmesh"), ("textures", "bwtex")):
                name = f"walker-lod{lod}.{suffix}"
                (self.source / name).write_bytes((self.root / "model" / name).read_bytes())
                files[role] = name
            visuals.append(
                {"kind": "model", "target": "mech-model:walker", "lod": lod, "files": files}
            )
        self.manifest = {
            "schema_version": 3,
            "game_id": "mw3",
            "id": "walker-model",
            "name": "Authored Walker",
            "version": "1.0.0",
            "author": "Tests",
            "description": "Authored triangles",
            "visuals": visuals,
        }
        (self.source / "pack.json").write_text(json.dumps(self.manifest))
        self.archive = pack_builder.build_pack(self.source, self.root / "packs")
        self.project_dir = self.root / "paint"
        skins.export_template(self.archive, "mech-model:walker", self.project_dir)
        self.project = self.project_dir / "skin-project.json"

    def import_images(self, suffix="import"):
        return skins.import_skin(self.project, "mech-model:walker", self.root / suffix)

    def build(self, suffix="build", **options):
        return skins.build_skin(
            self.project,
            "mech-model:walker",
            "Blue Steel",
            self.root / suffix,
            pack_id="walker-blue",
            **options,
        )

    def test_unchanged_roundtrip_preserves_bytes_and_uv_overlay(self):
        report = self.import_images()
        for lod in (0, 1):
            original = (self.source / f"walker-lod{lod}.bwtex").read_bytes()
            self.assertEqual(original, (self.root / "import" / f"lod{lod}.bwtex").read_bytes())
        document = json.loads(self.project.read_text())
        self.assertEqual(len(document["lods"][0]["slots"]), 2)
        for config in document["lods"]:
            for slot in config["slots"]:
                with Image.open(self.project_dir / slot["uv"]) as overlay:
                    self.assertEqual(overlay.mode, "RGBA")
                    self.assertIsNotNone(overlay.getbbox())
        self.assertFalse(report["warnings"])

    def test_legacy_texture_tags_roundtrip(self):
        # Historical writers use opaque cache tags rather than SHA prefixes.
        raw = bytearray((self.source / "walker-lod0.bwtex").read_bytes())
        struct.pack_into("<Q", raw, 16 + 8 + 40, 123456789)
        (self.source / "walker-lod0.bwtex").write_bytes(raw)
        skins.export_template(self.source, "mech-model:walker", self.root / "legacy")
        skins.import_skin(
            self.root / "legacy/skin-project.json", "mech-model:walker", self.root / "legacy-import"
        )
        self.assertEqual(raw, (self.root / "legacy-import/lod0.bwtex").read_bytes())

    def test_image_refusals(self):
        document = json.loads(self.project.read_text())
        path = self.project_dir / document["lods"][0]["slots"][0]["png"]
        original = path.read_bytes()
        for fault in ("size", "missing", "alpha", "mode"):
            with self.subTest(fault=fault):
                if fault == "missing":
                    path.unlink()
                else:
                    with Image.open(path) as image:
                        size = (3, 3) if fault == "size" else image.size
                    mode = {"alpha": "RGBA", "mode": "L"}.get(fault, "RGB")
                    Image.new(mode, size).save(path)
                with self.assertRaisesRegex(ValueError, "size|missing|alpha|mode"):
                    self.import_images()
                self.assertFalse((self.root / "import").exists())
                path.write_bytes(original)

    def test_name_and_target_refusals(self):
        for name in ("", "/Tiger", "C:\\Tiger", "bad\nname", "a/b", "a" * 65):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "name"):
                skins.build_skin(
                    self.project,
                    "mech-model:walker",
                    name,
                    self.root / "bad",
                    pack_id="walker-blue",
                )
        with self.assertRaisesRegex(ValueError, "target"):
            skins.import_skin(self.project, "mech-model:thor", self.root / "bad")
        with self.assertRaisesRegex(ValueError, "target"):
            skins.export_template(self.archive, "mech-model:thor", self.root / "bad")
        first = self.build(pack_source=self.source)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            self.build("duplicate", pack_source=Path(first["source"]))

    def test_lod_generation_and_bindings(self):
        document = json.loads(self.project.read_text())
        for slot in document["lods"][0]["slots"]:
            Image.new("RGB", tuple(slot["size"]), (255, 200, 0)).save(
                self.project_dir / slot["png"]
            )
        for slot in document["lods"][1]["slots"]:
            (self.project_dir / slot["png"]).unlink()
        report = self.import_images()
        self.assertEqual(len(report["generated"]), 2)
        for binding, lods in (("per-lod", (0, 1)), ("both", (0, 1)), ("per-lod", (1,))):
            result = self.build(f"build-{binding}-{len(lods)}", binding=binding, lods=lods)
            with zipfile.ZipFile(result["archive"]) as archive:
                manifest = json.loads(archive.read("pack.json"))
            self.assertEqual(manifest["dependencies"], [{"id": "walker-model"}])
            entries = manifest["visuals"]
            self.assertEqual(len(entries), 1 if binding == "both" else len(lods))
            if binding == "both":
                self.assertNotIn("lod", entries[0])
            else:
                self.assertEqual([v["lod"] for v in entries], list(lods))
            self.assertEqual(bool(result["warnings"]), len(lods) == 1)

    def test_untouched_lod1_is_regenerated_but_explicit_paint_wins(self):
        document = json.loads(self.project.read_text())
        for slot in document["lods"][0]["slots"]:
            Image.new("RGB", tuple(slot["size"]), (255, 0, 255)).save(
                self.project_dir / slot["png"]
            )
        report = self.import_images()
        self.assertEqual(len(report["generated"]), 2)
        slot = document["lods"][1]["slots"][0]
        Image.new("RGB", tuple(slot["size"]), (0, 255, 255)).save(self.project_dir / slot["png"])
        self.assertEqual(len(self.import_images("explicit")["generated"]), 1)

    def test_update_keeps_name_bumps_version_and_preserves_other_files(self):
        first = self.build()
        document = json.loads(self.project.read_text())
        slot = document["lods"][0]["slots"][0]
        Image.new("RGB", tuple(slot["size"]), (0, 255, 255)).save(self.project_dir / slot["png"])
        result = skins.update_skin(
            Path(first["archive"]),
            self.project,
            "mech-model:walker",
            "Blue Steel",
            self.root / "updated",
        )
        self.assertEqual(result["version"], "1.0.1")
        self.assertEqual(
            skins.list_skins(Path(result["archive"])),
            [{"target": "mech-model:walker", "name": "Blue Steel", "lods": [0, 1]}],
        )
        changes = result["changes"]
        self.assertTrue(any(row["before"] != row["after"] for row in changes))
        with (
            zipfile.ZipFile(first["archive"]) as before,
            zipfile.ZipFile(result["archive"]) as after,
        ):
            old, new = json.loads(before.read("pack.json")), json.loads(after.read("pack.json"))
            self.assertEqual(old["visuals"], new["visuals"])
            self.assertEqual(old["dependencies"], new["dependencies"])
        with self.assertRaisesRegex(ValueError, "version"):
            skins.update_skin(
                Path(first["archive"]),
                self.project,
                "mech-model:walker",
                "Blue Steel",
                self.root / "no-bump",
                version="1.0.0",
            )

    def test_project_paths_and_pins_are_checked(self):
        document = json.loads(self.project.read_text())
        for fault in ("path", "hash", "slots"):
            changed = copy.deepcopy(document)
            if fault == "path":
                changed["lods"][0]["slots"][0]["png"] = "../paint.png"
            elif fault == "hash":
                changed["lods"][0]["textures_sha256"] = "0" * 64
            else:
                changed["lods"][0]["slots"].pop()
            self.project.write_text(json.dumps(changed))
            with self.assertRaises(ValueError):
                self.import_images()
        self.project.write_text(json.dumps(document))

    def test_stock_pairs_library_lookup_and_own_pack_preservation(self):
        prepared = [
            (self.source / f"walker-lod{lod}.bwmesh", self.source / f"walker-lod{lod}.bwtex")
            for lod in (0, 1)
        ]
        skins.export_template(None, "mech-model:walker", self.root / "stock", prepared=prepared)
        stock = skins.build_skin(
            self.root / "stock/skin-project.json",
            "mech-model:walker",
            "Stock Paint",
            self.root / "stock-pack",
            pack_id="stock-paint",
        )
        with zipfile.ZipFile(stock["archive"]) as archive:
            self.assertNotIn("dependencies", json.loads(archive.read("pack.json")))
        library = self.root / "library"
        library.mkdir()
        import shutil

        shutil.copytree(self.source, library / "walker-model")
        skins.export_template(library, "mech-model:walker", self.root / "library-template")
        first = self.build(pack_source=self.archive)
        # The retained source must be reusable, including its builder-owned hashes.
        skins.export_template(
            Path(first["source"]), "mech-model:walker", self.root / "own-template"
        )
        updated = skins.update_skin(
            Path(first["archive"]),
            self.project,
            "mech-model:walker",
            "Blue Steel",
            self.root / "own-update",
        )
        with zipfile.ZipFile(updated["archive"]) as archive:
            self.assertEqual(len(json.loads(archive.read("pack.json"))["visuals"]), 4)
            for _, path in prepared:
                self.assertEqual(archive.read(path.name), path.read_bytes())
        shutil.copytree(self.source, library / "ambiguous")
        with self.assertRaisesRegex(ValueError, "one matching"):
            skins.export_template(library, "mech-model:walker", self.root / "ambiguous-template")

    def test_normals_use_existing_writer_and_report_809(self):
        document = json.loads(self.project.read_text())
        for slot in document["lods"][0]["slots"]:
            path = (self.project_dir / slot["png"]).with_suffix(".normal.png")
            Image.new("RGBA", tuple(slot["size"]), (128, 128, 255, 96)).save(path)
        result = self.build()
        self.assertTrue(any("809" in warning for warning in result["warnings"]))
        with zipfile.ZipFile(result["archive"]) as archive:
            manifest = json.loads(archive.read("pack.json"))
            for visual in manifest["visuals"]:
                raw = archive.read(visual["files"]["normals"])
                self.assertEqual(raw[:8], b"BWNRM2\0\0")
                self.assertEqual(raw[-1], 96)
        for config in document["lods"]:
            config["normal_format"] = "BWSNR2"
        self.project.write_text(json.dumps(document))
        surface = self.build("surface-normals")
        from normal_materials import read_surface_bindings

        with zipfile.ZipFile(surface["archive"]) as archive:
            manifest = json.loads(archive.read("pack.json"))
            for visual in manifest["visuals"]:
                entries = read_surface_bindings(archive.read(visual["files"]["normals"]))
                self.assertEqual(len(entries), 2)
                self.assertTrue(all(normal[2][-1] == 96 for _, normal in entries))

    def test_both_binding_refuses_incompatible_lod_layout(self):
        document = json.loads(self.project.read_text())
        slot = document["lods"][1]["slots"][0]
        Image.new("RGB", tuple(slot["size"]), (255, 255, 255)).save(self.project_dir / slot["png"])
        with self.assertRaisesRegex(ValueError, "identical LOD"):
            self.build(binding="both")
        self.assertFalse((self.root / "build").exists())


if __name__ == "__main__":
    unittest.main()
