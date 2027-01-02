"""Skin authoring contracts, using only the converter's authored triangle fixture."""

import copy
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import patch

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import pack_builder
import skin_builder as skins
from mech_model_converter import convert
from test_mech_model_converter import fixture


def normal_records(raw):
    """Decode the small authored BWNRM2 fixtures for pixel-level assertions."""
    assert raw[:8] == b"BWNRM2\0\0"
    batches, count = struct.unpack_from("<II", raw, 8)
    offset = 16 + batches * 4
    images = {}
    for _ in range(count):
        name = raw[offset : offset + 32].split(b"\0", 1)[0].decode("ascii")
        width, height = struct.unpack_from("<II", raw, offset + 32)
        offset += 48
        end = offset + width * height * 4
        images[name] = (width, height, raw[offset:end])
        offset = end
    assert offset == len(raw)
    return images



def file_snapshot(root):
    """Map every file under root to its bytes, to prove a command left it untouched."""
    return {p.relative_to(root): p.read_bytes() for p in root.rglob("*") if p.is_file()}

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

    def stock_share_pack(self):
        source = self.root / "shares"
        shutil.copytree(self.source, source)
        (source / "mod/zbd").mkdir(parents=True)
        (source / "mod/mod.txt").write_text(
            "name=Walker\nmech=walker tech=clan mass=70 class=heavy model=walker\n"
        )
        skins.write_json(
            source / "mod/zbd/mech-stock-shares.json",
            {
                "version": 1,
                "shares": [
                    {"mech": "walker", "kind": "voice", "slot": "model", "stock": "mech_thor"}
                ],
            },
        )
        manifest = copy.deepcopy(self.manifest)
        manifest["gameplay"] = {"root": "mod"}
        manifest["files"] = pack_builder.fill_file_table.build_file_table(source, {})
        skins.write_json(source / "pack.json", manifest)
        archive = self.root / "shares.mw3pack"
        with zipfile.ZipFile(archive, "w") as packed:
            for path in source.rglob("*"):
                if path.is_file():
                    packed.write(path, path.relative_to(source).as_posix())
        # Authored stock voice inputs, matching the pack builder's native fixture.
        stock = self.root / "stock"
        (stock / "zbd").mkdir(parents=True)
        (stock / "zbd/sounds.zrd").write_text(
            '"SYNTAX" (2) "SETS" ("mech" (("mech_thor" "voice.wav")))'
        )
        wave = (
            struct.pack(
                "<4sI4s4sIHHIIHH4sI",
                b"RIFF", 38, b"WAVE", b"fmt ", 16, 1, 1, 8000, 8000, 1, 8, b"data", 2,
            )
            + bytes([31, 31])
        )
        (stock / "zbd/voice.wav").write_bytes(wave)
        return source, archive, stock

    def test_stock_shares_require_both_verification_options(self):
        source, archive, stock = self.stock_share_pack()
        for pack in (source, archive):
            commands = [
                ["list", str(pack)],
                ["export-template", str(pack)],
                ["build", str(self.project), "--pack-source", str(pack), "--name", "Paint"],
                ["update", str(self.project), "--pack", str(pack), "--name", "Paint"],
            ]
            for arguments in commands:
                output = self.root / "refused"
                if arguments[0] != "list":
                    arguments += ["--target", "mech-model:walker", "--output", str(output)]
                for options in ([], ["--stock-root", str(stock)], ["--native-runtime", "mw3"]):
                    with self.subTest(command=arguments, options=options):
                        stderr = io.StringIO()
                        with redirect_stderr(stderr):
                            self.assertEqual(skins.main(arguments + options), 1)
                        self.assertIn("--native-runtime", stderr.getvalue())
                        self.assertIn("--stock-root", stderr.getvalue())
                        self.assertFalse(output.exists())

    def test_cli_threads_verification_options_to_every_pack_check(self):
        first = self.build(pack_source=self.archive)
        separate = self.build("separate")
        library = self.root / "library"
        with zipfile.ZipFile(self.archive) as packed:
            packed.extractall(library / "walker-model")
        runtime, stock = self.root / "native-runtime", self.root / "stock"
        commands = [
            ["export-template", str(self.archive)],
            ["export-template", str(library)],
            ["list", first["archive"]],
            ["build", str(self.project), "--name", "New Paint", "--pack-source", str(self.archive)],
            ["update", str(self.project), "--name", "Blue Steel", "--pack", first["archive"]],
            [
                "update", str(self.project), "--name", "Blue Steel",
                "--pack", separate["archive"], "--pack-source", str(self.archive),
            ],
        ]
        checker = pack_builder.check_pack.check_pack
        for index, arguments in enumerate(commands):
            with self.subTest(command=arguments):
                if arguments[0] != "list":
                    arguments += [
                        "--target", "mech-model:walker",
                        "--output", str(self.root / f"threaded-{index}"),
                    ]
                arguments += ["--native-runtime", str(runtime), "--stock-root", str(stock)]
                with patch.object(pack_builder.check_pack, "check_pack", wraps=checker) as check:
                    with redirect_stdout(io.StringIO()):
                        self.assertEqual(skins.main(arguments), 0)
                self.assertTrue(check.call_args_list)
                for call in check.call_args_list:
                    options = dict(call.kwargs)
                    # A skin is made to be shared, so the development exception stays off.
                    self.assertIs(options.pop("local_mod_studio", False), False)
                    self.assertEqual(options, {"native_runtime": runtime, "stock_root": stock})

    @unittest.skipUnless(os.environ.get("MW3_STOCK_SHARE_RUNTIME"), "requires built native runtime")
    def test_stock_shares_read_build_and_update_with_native_verification(self):
        source, archive, stock = self.stock_share_pack()
        runtime = Path(os.environ["MW3_STOCK_SHARE_RUNTIME"])
        options = ["--native-runtime", str(runtime), "--stock-root", str(stock)]
        checker = pack_builder.check_pack.check_pack
        self.assertEqual(checker(source, native_runtime=runtime, stock_root=stock), [])
        before = file_snapshot(source)
        stock_before = file_snapshot(stock)
        own = self.root / "shares-built"
        separate = self.build("separate")
        commands = [
            ["export-template", str(archive), "--output", str(self.root / "shares-template")],
            ["list", str(archive)],
            [
                "build", str(self.project), "--name", "Blue Steel",
                "--pack-source", str(archive), "--output", str(own),
            ],
            [
                "update", str(self.project), "--name", "Blue Steel",
                "--pack", str(own / "packs/walker-model-1.0.1.mw3pack"),
                "--output", str(self.root / "shares-updated"),
            ],
            [
                "update", str(self.project), "--name", "Blue Steel",
                "--pack", separate["archive"], "--pack-source", str(archive),
                "--output", str(self.root / "separate-updated"),
            ],
        ]
        for arguments in commands:
            with self.subTest(command=arguments), redirect_stdout(io.StringIO()):
                if arguments[0] != "list":
                    arguments += ["--target", "mech-model:walker"]
                self.assertEqual(skins.main(arguments + options), 0)
        for name in ("shares-built", "shares-updated", "separate-updated"):
            packed = next((self.root / name / "packs").glob("*.mw3pack"))
            with skins.pack_checker.pack_folder_argument(str(packed)) as folder:
                self.assertEqual(checker(folder, native_runtime=runtime, stock_root=stock), [])
        self.assertEqual(before, file_snapshot(source))
        self.assertEqual(stock_before, file_snapshot(stock))
        # Supplied options must still refuse unresolved shares, with no output published.
        bad_output = self.root / "unresolved-template"
        with redirect_stderr(io.StringIO()) as stderr:
            self.assertEqual(
                skins.main([
                    "export-template", str(archive), "--target", "mech-model:walker",
                    "--output", str(bad_output), "--native-runtime", str(runtime),
                    "--stock-root", str(self.root / "missing-stock"),
                ]),
                1,
            )
        self.assertIn("stock-share-invalid", stderr.getvalue())
        self.assertFalse(bad_output.exists())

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
            pack_source=self.source,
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
                pack_source=self.source,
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

    def test_output_refuses_every_input_tree(self):
        first = self.build(pack_source=self.source)
        prepared = [
            (self.source / f"walker-lod{lod}.bwmesh", self.source / f"walker-lod{lod}.bwtex")
            for lod in (0, 1)
        ]
        library = self.root / "library"
        shutil.copytree(self.source, library / "provider")
        cases = [
            (self.source, lambda out: skins.export_template(self.source, "mech-model:walker", out)),
            (library, lambda out: skins.export_template(library, "mech-model:walker", out)),
            (
                self.project_dir,
                lambda out: skins.import_skin(self.project, "mech-model:walker", out),
            ),
            (
                self.source,
                lambda out: skins.build_skin(
                    self.project, "mech-model:walker", "Other", out, pack_source=self.source
                ),
            ),
            (
                Path(first["source"]),
                lambda out: skins.update_skin(
                    Path(first["source"]), self.project, "mech-model:walker", "Blue Steel", out
                ),
            ),
            (
                self.source,
                lambda out: skins.export_template(
                    None, "mech-model:walker", out, prepared=prepared
                ),
            ),
        ]
        for index, (input_root, command) in enumerate(cases):
            for output in (input_root, input_root.parent, input_root / f"out-{index}"):
                with self.subTest(command=index, output=output):
                    before = sorted(str(p.relative_to(input_root)) for p in input_root.rglob("*"))
                    with self.assertRaisesRegex(
                        (ValueError, pack_builder.OutputExistsError), "output"
                    ):
                        command(output)
                    self.assertEqual(
                        before,
                        sorted(str(p.relative_to(input_root)) for p in input_root.rglob("*")),
                    )

    def make_link(self, link, target, directory=False):
        try:
            link.symlink_to(target, target_is_directory=directory)
        except OSError as error:
            if os.name != "nt" or not directory:
                self.skipTest(f"symbolic links unavailable: {error}")
            result = subprocess.run(
                ["cmd", "/c", "mklink", "/J", str(link), str(target)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_output_refuses_dangling_link(self):
        output = self.root / "dangling"
        self.make_link(output, self.root / "missing", directory=True)
        with self.assertRaisesRegex(ValueError, "output already exists"):
            self.import_images("dangling")
        self.assertTrue(pack_builder._is_link(output))

    def test_failed_command_removes_only_created_empty_parents(self):
        slot = json.loads(self.project.read_text())["lods"][0]["slots"][0]
        (self.project_dir / slot["png"]).unlink()
        output = self.root / "new" / "nested" / "output"
        with self.assertRaisesRegex(ValueError, "missing"):
            skins.import_skin(self.project, "mech-model:walker", output)
        self.assertFalse((self.root / "new").exists())
        self.assertTrue(self.project_dir.is_dir())
        existing = self.root / "existing"
        existing.mkdir()
        with self.assertRaisesRegex(ValueError, "missing"):
            skins.import_skin(self.project, "mech-model:walker", existing / "new" / "output")
        self.assertEqual(list(existing.iterdir()), [])

    def test_output_refuses_missing_filesystem_root(self):
        output = self.root / "missing-root" / "output"
        visited = {}

        def missing(path):
            # Model an unmounted drive on every platform, stopping the old loop
            # before it can consume unbounded memory at the missing root.
            visited[path] = visited.get(path, 0) + 1
            self.assertLessEqual(
                visited[path], 2, "output parent walk repeated the filesystem root"
            )
            return False

        with (
            patch.object(Path, "exists", missing),
            self.assertRaisesRegex(ValueError, "output root does not exist"),
            skins.fresh_output(output),
        ):
            self.fail("missing output root accepted")
        self.assertFalse(output.parent.exists())

    def test_subfolder_normal_paths(self):
        document = json.loads(self.project.read_text())
        (self.project_dir / "paint").mkdir()
        for config in document["lods"]:
            for slot in config["slots"]:
                old = self.project_dir / slot["png"]
                slot["png"] = "paint/" + slot["png"]
                old.rename(self.project_dir / slot["png"])
                Image.new("RGBA", tuple(slot["size"]), (128, 64, 255, 96)).save(
                    (self.project_dir / slot["png"]).with_suffix(".normal.png")
                )
        self.project.write_text(json.dumps(document))
        result = self.import_images()
        self.assertIn("lod1.normals", result["files"])
        normals = normal_records((self.root / "import/lod1.normals").read_bytes())
        self.assertTrue(
            all(normal[2][-4:] == bytes((128, 64, 255, 96)) for normal in normals.values())
        )

    def test_library_malformed_siblings_are_skipped(self):
        library = self.root / "library"
        shutil.copytree(self.source, library / "provider")
        for index, manifest in enumerate(([1], {"visuals": [None]}, {"visuals": None})):
            sibling = library / "broken"
            sibling.mkdir(exist_ok=True)
            (sibling / "pack.json").write_text(json.dumps(manifest))
            with self.subTest(manifest=manifest):
                project = skins.export_template(
                    library, "mech-model:walker", self.root / f"scanned-{index}"
                )
                self.assertEqual(project["provider"], "walker-model")

    def test_library_and_explicit_prepared_links_refused(self):
        library = self.root / "library"
        shutil.copytree(self.source, library / "provider")
        linked = self.root / "linked-library"
        self.make_link(linked, library, directory=True)
        with self.assertRaisesRegex(ValueError, "link|junction"):
            skins.export_template(linked, "mech-model:walker", self.root / "linked-output")
        for lod in (0, 1):
            for role, suffix in ((0, "bwmesh"), (1, "bwtex")):
                with self.subTest(lod=lod, role=role):
                    prepared = [
                        [
                            self.source / f"walker-lod{i}.bwmesh",
                            self.source / f"walker-lod{i}.bwtex",
                        ]
                        for i in (0, 1)
                    ]
                    link = self.root / f"linked-{lod}-{suffix}"
                    self.make_link(link, self.source, directory=True)
                    prepared[lod][role] = link / prepared[lod][role].name
                    with self.assertRaisesRegex(ValueError, "link|junction"):
                        skins.export_template(
                            None,
                            "mech-model:walker",
                            self.root / "linked-output",
                            prepared=prepared,
                        )

    def test_inputs_below_linked_ancestor_are_accepted(self):
        linked = self.root / "linked-ancestor"
        self.make_link(linked, self.root, directory=True)
        for index, source in enumerate((linked / "source", linked / "packs" / self.archive.name)):
            with self.subTest(source=source):
                project = skins.export_template(
                    source, "mech-model:walker", self.root / f"ancestor-export-{index}"
                )
                self.assertEqual(project["provider"], "walker-model")
        skins.import_skin(
            linked / "paint" / "skin-project.json",
            "mech-model:walker",
            self.root / "ancestor-import",
        )
        prepared = [
            [linked / "source" / f"walker-lod{i}.{suffix}" for suffix in ("bwmesh", "bwtex")]
            for i in (0, 1)
        ]
        skins.export_template(
            None, "mech-model:walker", self.root / "ancestor-prepared", prepared=prepared
        )

    def test_normal_and_albedo_budgets_are_independent(self):
        document = json.loads(self.project.read_text())
        for config in document["lods"]:
            for slot in config["slots"]:
                Image.new("RGB", tuple(slot["size"]), (128, 128, 255)).save(
                    (self.project_dir / slot["png"]).with_suffix(".normal.png")
                )
        # Scale the actual allocation ceiling to this fixture's five pixels.
        # Each channel fits (216 B), whereas combining both channels does not.
        with patch("mech_model_converter.data.MAX_ALLOCATION_BYTES", 216):
            self.assertIn("lod1.normals", self.import_images()["files"])

    def test_generated_normals_charge_lod1_budget(self):
        from mech_model_converter.data import Budget

        document = json.loads(self.project.read_text())
        for slot in document["lods"][0]["slots"]:
            Image.new("RGB", tuple(slot["size"]), (128, 128, 255)).save(
                (self.project_dir / slot["png"]).with_suffix(".normal.png")
            )
        budgets = []

        def budget():
            result = Budget()
            budgets.append(result)
            return result

        with patch.object(skins, "Budget", side_effect=budget):
            self.import_images()
        # Real Budget accounting: five RGBA pixels for each LOD/channel.
        self.assertEqual(sorted(b.decoded for b in budgets), [20, 20, 20, 20])

    def test_authoring_folder_without_files_still_refuses_the_reserved_version(self):
        # An authoring folder omits the builder-owned files table, so the full pack
        # check cannot run on it; the reserved development min_engine_version is
        # still refused when it is read.
        source = self.root / "authoring"
        shutil.copytree(self.source, source)
        manifest = json.loads((source / "pack.json").read_text())
        self.assertNotIn("files", manifest)
        manifest["min_engine_version"] = "0.0.0"
        (source / "pack.json").write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "min-engine-version-reserved"):
            skins.export_template(source, "mech-model:walker", self.root / "reserved-template")
        self.assertFalse((self.root / "reserved-template").exists())
        # An ordinary release version in the same authoring folder is accepted.
        manifest["min_engine_version"] = "1.0.0"
        (source / "pack.json").write_text(json.dumps(manifest))
        skins.export_template(source, "mech-model:walker", self.root / "released-template")

    def test_provider_mesh_pins_for_build_and_update(self):
        first = self.build(pack_source=self.source)
        for lod in (0, 1):
            for operation in ("build", "update"):
                with self.subTest(lod=lod, operation=operation):
                    source = self.source if operation == "build" else Path(first["source"])
                    manifest = json.loads((source / "pack.json").read_text())
                    mesh = source / manifest["visuals"][lod]["files"]["mesh"]
                    original = mesh.read_bytes()
                    # Change one authored float without changing the payload's length.
                    changed = bytearray(original)
                    changed[-12:-8] = struct.pack("<f", 0.125)
                    mesh.write_bytes(changed)
                    if operation == "build":
                        manifest.pop("files", None)
                    else:
                        manifest["files"] = pack_builder.fill_file_table.build_file_table(
                            source, manifest["files"]
                        )
                    (source / "pack.json").write_text(json.dumps(manifest))
                    try:
                        with self.assertRaisesRegex(ValueError, "mesh.*hash|mesh.*pin"):
                            if operation == "build":
                                self.build(f"stale-{lod}-{operation}", pack_source=source)
                            else:
                                skins.update_skin(
                                    source,
                                    self.project,
                                    "mech-model:walker",
                                    "Blue Steel",
                                    self.root / f"stale-{lod}-{operation}",
                                )
                    finally:
                        mesh.write_bytes(original)
                        if operation == "update":
                            manifest["files"] = pack_builder.fill_file_table.build_file_table(
                                source, manifest["files"]
                            )
                            (source / "pack.json").write_text(json.dumps(manifest))

    def test_separate_update_checks_explicit_provider(self):
        first = self.build()
        arguments = [
            "update",
            str(self.project),
            "--pack",
            first["archive"],
            "--target",
            "mech-model:walker",
            "--name",
            "Blue Steel",
            "--output",
            str(self.root / "separate-updated"),
        ]
        stderr = io.StringIO()
        with redirect_stderr(stderr):
            self.assertEqual(skins.main(arguments), 1)
        self.assertIn("requires --pack-source", stderr.getvalue())
        wrong = self.root / "wrong-provider"
        shutil.copytree(self.source, wrong)
        manifest = json.loads((wrong / "pack.json").read_text())
        manifest["id"] = "wrong-model"
        (wrong / "pack.json").write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "wrong model provider"):
            skins.update_skin(
                Path(first["archive"]),
                self.project,
                "mech-model:walker",
                "Blue Steel",
                self.root / "wrong-update",
                pack_source=wrong,
            )
        for lod in (0, 1):
            mesh = self.source / f"walker-lod{lod}.bwmesh"
            original = mesh.read_bytes()
            mesh.write_bytes(original + b"changed")
            try:
                with self.assertRaisesRegex(ValueError, "mesh.*hash mismatch"):
                    skins.update_skin(
                        Path(first["archive"]),
                        self.project,
                        "mech-model:walker",
                        "Blue Steel",
                        self.root / "stale-provider",
                        pack_source=self.source,
                    )
            finally:
                mesh.write_bytes(original)
        with self.assertRaisesRegex(pack_builder.OutputExistsError, "output"):
            skins.update_skin(
                Path(first["archive"]),
                self.project,
                "mech-model:walker",
                "Blue Steel",
                self.source / "output",
                pack_source=self.source,
            )
        with redirect_stdout(io.StringIO()):
            self.assertEqual(skins.main(arguments + ["--pack-source", str(self.source)]), 0)

    def test_main_reports_decode_and_recursion_errors_cleanly(self):
        original = self.project.read_bytes()
        for fault in ("bomb", "recursion"):
            with self.subTest(fault=fault):
                stderr = io.StringIO()
                self.project.write_bytes(original)
                if fault == "recursion":
                    self.project.write_text("[" * 2000 + "0" + "]" * 2000)
                # Trigger Pillow's real header guard with a small authored PNG.
                # Python 3.14's C JSON scanner can avoid the Python recursion
                # limit; use the real stdlib Python scanner to exercise it too.
                with (
                    patch.object(Image, "MAX_IMAGE_PIXELS", 1 if fault == "bomb" else None),
                    patch("json.scanner.make_scanner", json.scanner.py_make_scanner),
                    redirect_stderr(stderr),
                ):
                    self.assertEqual(
                        skins.main(
                            [
                                "import",
                                str(self.project),
                                "--target",
                                "mech-model:walker",
                                "--output",
                                str(self.root / "decode-output"),
                            ]
                        ),
                        1,
                    )
                self.assertEqual(len(stderr.getvalue().splitlines()), 1)
                self.assertTrue(stderr.getvalue().startswith("skin-builder: "))
                self.assertIn(
                    "recursion" if fault == "recursion" else "Image size", stderr.getvalue()
                )
                self.assertFalse((self.root / "decode-output").exists())

    def test_update_refuses_shared_paths_and_new_normal_binding(self):
        first = self.build(pack_source=self.source)
        source = Path(first["source"])
        original = (source / "pack.json").read_text()
        manifest = json.loads(original)
        shared = copy.deepcopy(manifest["visuals"][2])
        shared["name"] = "Other Paint"
        manifest["visuals"].append(shared)
        (source / "pack.json").write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, "shared by another"):
            skins.update_skin(
                source, self.project, "mech-model:walker", "Blue Steel", self.root / "shared"
            )
        (source / "pack.json").write_text(original)
        slot = json.loads(self.project.read_text())["lods"][0]["slots"][0]
        Image.new("RGB", tuple(slot["size"]), (128, 128, 255)).save(
            (self.project_dir / slot["png"]).with_suffix(".normal.png")
        )
        with self.assertRaisesRegex(ValueError, "cannot add a new normal binding"):
            skins.update_skin(
                source, self.project, "mech-model:walker", "Blue Steel", self.root / "new-normal"
            )
        self.assertFalse((self.root / "shared").exists())
        self.assertFalse((self.root / "new-normal").exists())

    def test_surface_normal_update_requires_maps_only_when_repainted(self):
        document = json.loads(self.project.read_text())
        for config in document["lods"]:
            config["normal_format"] = "BWSNR2"
        self.project.write_text(json.dumps(document))
        normals = []
        for slot in document["lods"][0]["slots"]:
            path = (self.project_dir / slot["png"]).with_suffix(".normal.png")
            Image.new("RGBA", tuple(slot["size"]), (128, 128, 255, 96)).save(path)
            normals.append(path)
        first = self.build(pack_source=self.source)
        for path in normals:
            path.unlink()
        updated = skins.update_skin(
            Path(first["archive"]),
            self.project,
            "mech-model:walker",
            "Blue Steel",
            self.root / "preserved",
        )
        with (
            zipfile.ZipFile(first["archive"]) as before,
            zipfile.ZipFile(updated["archive"]) as after,
        ):
            manifest = json.loads(before.read("pack.json"))
            for visual in manifest["visuals"][2:]:
                name = visual["files"]["normals"]
                self.assertEqual(before.read(name), after.read(name))
        slot = document["lods"][0]["slots"][0]
        Image.new("RGB", tuple(slot["size"]), (255, 0, 255)).save(self.project_dir / slot["png"])
        with self.assertRaisesRegex(ValueError, "require normal PNGs"):
            skins.update_skin(
                Path(first["archive"]),
                self.project,
                "mech-model:walker",
                "Blue Steel",
                self.root / "stale-normal",
            )

    def test_export_named_skin_cli(self):
        document = json.loads(self.project.read_text())
        for slot in document["lods"][0]["slots"]:
            Image.new("RGB", tuple(slot["size"]), (255, 0, 255)).save(
                self.project_dir / slot["png"]
            )
        first = self.build(pack_source=self.source)
        output = self.root / "skin-template"
        with redirect_stdout(io.StringIO()):
            self.assertEqual(
                skins.main(
                    [
                        "export-template",
                        first["archive"],
                        "--target",
                        "mech-model:walker",
                        "--skin",
                        "Blue Steel",
                        "--output",
                        str(output),
                    ]
                ),
                0,
            )
        exported = json.loads((output / "skin-project.json").read_text())
        with zipfile.ZipFile(first["archive"]) as archive:
            manifest = json.loads(archive.read("pack.json"))
            for lod, visual in enumerate(manifest["visuals"][2:]):
                self.assertEqual(
                    (output / f"source-lod{lod}.bwtex").read_bytes(),
                    archive.read(visual["files"]["textures"]),
                )
                self.assertEqual(
                    exported["lods"][lod]["mesh_sha256"], document["lods"][lod]["mesh_sha256"]
                )

    def test_lod1_resampling_decoded_pixels_at_different_dimensions(self):
        from mech_model_converter.core import write_textures
        from surface_materials import texture_records

        # Keep the mesh/batches, replace distant textures with 1x1 images.
        Image.new("RGB", (1, 1), (0, 0, 0)).save(self.source / "small.png")
        assignments = {name: {"image": "small.png"} for name in ("paint", "glass")}
        raw = write_textures(assignments, ["glass", "paint"], self.source, [0, 1])
        (self.source / "small.png").unlink()
        (self.source / "walker-lod1.bwtex").write_bytes(raw)
        folder = self.root / "different"
        document = skins.export_template(self.source, "mech-model:walker", folder)
        image = Image.new("RGB", (2, 2))
        image.putdata([(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)])
        image.save(folder / document["lods"][0]["slots"][1]["png"])
        normal = Image.new("RGBA", (2, 2))
        normal.putdata(
            [(128, 128, 255, 10), (64, 128, 255, 20), (128, 64, 255, 30), (192, 192, 255, 40)]
        )
        normal.save((folder / document["lods"][0]["slots"][1]["png"]).with_suffix(".normal.png"))
        for missing in (False, True):
            if missing:
                (folder / document["lods"][1]["slots"][1]["png"]).unlink()
            output = self.root / f"resampled-{missing}"
            skins.import_skin(folder / "skin-project.json", "mech-model:walker", output)
            _, records = texture_records((output / "lod1.bwtex").read_bytes())
            self.assertEqual(records[1]["size"], (1, 1))
            # LANCZOS average is 128 per sRGB channel, then RGB565 quantization.
            self.assertEqual(records[1]["pixels"], struct.pack("<H", (16 << 11) | (32 << 5) | 16))
            normals = normal_records((output / "lod1.normals").read_bytes())
            self.assertEqual(normals["paint"], (1, 1, bytes((192, 192, 255, 40))))


if __name__ == "__main__":
    unittest.main()
