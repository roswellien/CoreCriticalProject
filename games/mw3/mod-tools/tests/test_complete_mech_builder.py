"""Complete-mech admission uses the real native readers, never mocked success."""

import hashlib
import importlib.util
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import pack_builder


class CompleteMechBuilderTests(unittest.TestCase):
    def setUp(self):
        temporary_parent = TOOLS.parents[2] / "local"
        temporary_parent.mkdir(exist_ok=True)
        self.temporary = tempfile.TemporaryDirectory(dir=temporary_parent)
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)

    def builder(self):
        spec = importlib.util.spec_from_file_location(
            "complete_mech_builder", TOOLS / "complete_mech_builder.py"
        )
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module

    def test_snapshot_streams_files(self):
        data = b"authored payload" * 100000
        (self.root / "large.bin").write_bytes(data)
        with patch.object(Path, "read_bytes", side_effect=AssertionError("whole-file read")):
            self.assertEqual(
                self.builder()._snapshot(self.root),
                {"large.bin": hashlib.sha256(data).hexdigest()},
            )

    def test_bastion_motion_rotations_use_native_field_order(self):
        # motion_from_json (si_script_json.cpp) looks up the JSON keys "x", "y", "z"
        # and "w" by name and writes them, in that order, into the native motion
        # slots that the sampler reads as w, x, y, z. So identity on disk is x=1, w=0;
        # see the quaternion paragraph in docs/packs/complete-mech-source.md.
        fixture = TOOLS.parents[2] / "tests/fixtures/complete-mech"
        motion = fixture / "payload/mod/zbd/motion"
        gaits = ("stand", "step", "walk", "trot", "run", "limp")
        for gait in gaits:
            path = motion / f"bastion_{gait}.json"
            data = json.loads(path.read_text(encoding="utf-8"))
            for part in data["parts"]:
                for index, frame in enumerate(part["frames"]):
                    with self.subTest(file=path.name, part=part["name"], frame=index):
                        rotation = frame["rotation"]
                        self.assertEqual(set(rotation), {"x", "y", "z", "w"})
                        native = tuple(rotation[key] for key in ("x", "y", "z", "w"))
                        # The generator authors every Bastion pose without rotation.
                        self.assertEqual(native, (1, 0, 0, 0))

    @unittest.skipUnless(
        os.environ.get("MW3_COMPLETE_RUNTIME") and os.environ.get("MW3_COMPLETE_STOCK"),
        "requires the built native checker and admitted stock",
    )
    def test_native_model_draw_workspace(self):
        source = self.root / "workspace-source"
        shutil.copytree(TOOLS.parents[2] / "tests/fixtures/complete-mech", source)
        runtime = Path(os.environ["MW3_COMPLETE_RUNTIME"])
        stock = Path(os.environ["MW3_COMPLETE_STOCK"])
        builder = self.builder()
        paths = [f"mechlib/mech_bastion{suffix}.flt.json" for suffix in ("", "_1", "_hud")]
        paths.append("anim/bastion_print.flt.json")
        for case, relative in enumerate(paths):
            suffix = str(case)
            path = source / f"payload/mod/zbd/{relative}"
            original = path.read_bytes()
            for field in ("vertices", "normals", "morphs"):
                with self.subTest(lod=suffix, field=field):
                    value = json.loads(original)
                    values = value["models"][0][field]
                    # Repeat a point the model already has, so the cockpit's
                    # vertex box still holds its explicit eye.
                    sample = values[0] if values else value["models"][0]["vertices"][0]
                    values.extend([sample] * (1024 - len(values)))
                    if field == "morphs":
                        value["models"][0]["vertices"] = [sample] * 1024
                    path.write_text(json.dumps(value), encoding="utf-8")
                    # Exact boundary is safe; unused entries still count toward
                    # the native transform workspace, just as used ones do.
                    builder.build_complete_mech(
                        source,
                        self.root / f"boundary{suffix}-{field}",
                        native_runtime=runtime,
                        stock_root=stock,
                    )
                    if field == "morphs":
                        value["models"][0]["vertices"].pop()
                        path.write_text(json.dumps(value), encoding="utf-8")
                        with self.assertRaisesRegex(pack_builder.PackBuildError, "draw workspace"):
                            builder.build_complete_mech(
                                source,
                                self.root / f"short{suffix}",
                                native_runtime=runtime,
                                stock_root=stock,
                            )
                        value["models"][0]["vertices"].append(sample)
                    values.append(sample)
                    path.write_text(json.dumps(value), encoding="utf-8")
                    output = self.root / f"overflow{suffix}-{field}"
                    try:
                        with self.assertRaisesRegex(pack_builder.PackBuildError, "draw workspace"):
                            builder.build_complete_mech(
                                source,
                                output,
                                native_runtime=runtime,
                                stock_root=stock,
                            )
                        self.assertEqual(list(output.glob("*.mw3pack")), [])
                    finally:
                        path.write_bytes(original)

    @unittest.skipUnless(
        os.environ.get("MW3_COMPLETE_RUNTIME") and os.environ.get("MW3_COMPLETE_STOCK"),
        "requires the built native checker and admitted stock",
    )
    def test_review_resource_ownership(self):
        # Renamed fixtures prove short model prefixes are allowed while global
        # names outside their exact namespaces remain unavailable to authors.
        cases = [
            ("tho", "sound", "thor_voice"),
            ("tho", "image", "thor_icon"),
            ("tho", "effect", "thor_destroy"),
            ("soil", "model", ""),
            ("mech", "sound", "mech_engine"),
            ("mech", "effect", "mech_splash"),
            ("bastion", "image", "icon_bastion_blue"),
            ("bastion", "sound", "bastiondefault_extra"),
            ("bastion", "effect", "bastionDefault_extra"),
            ("bastion", "motion", "thor_walk"),
            ("bastion", "voice-set", "unused"),
            ("bastion", "voice-set", "common"),
            ("bastion", "soil-set", "menu"),
            ("bastion", "soil-set", "common"),
            ("bastion", "effect-set", "unused"),
            ("bastion", "unused-sound", "bastion_unused"),
            ("bastion", "unused-image", "bastion_unused"),
            ("bastion", "sound", "bastion_unused_alias"),
            ("bastion", "image", "bastion_unused_alias"),
            ("icon", "model", ""),
            ("icon_thor", "image", "icon_thor_red"),
            ("bastion", "node", "mac_trc.flt"),
            ("bastion", "node", "foreign_print.flt"),
        ]
        builder = self.builder()
        for index, (model, kind, name) in enumerate(cases):
            with self.subTest(model=model, kind=kind, name=name):
                source = self.root / f"source-{index}"
                shutil.copytree(TOOLS.parents[2] / "tests/fixtures/complete-mech", source)
                for path in sorted(source.rglob("*"), reverse=True):
                    if path.is_file() and path.suffix in (".json", ".txt", ".zrd"):
                        path.write_bytes(path.read_bytes().replace(b"bastion", model.encode()))
                    if "bastion" in path.name:
                        path.rename(path.with_name(path.name.replace("bastion", model)))
                mod = source / "payload/mod"
                registry = mod / "zbd/named-overlays.json"
                overlays = json.loads(registry.read_text())
                if index == 0:
                    definition = mod / "zbd/dfn_tho.zrd"
                    definition.write_bytes(
                        definition.read_bytes().replace(
                            b'"canned" (',
                            b'"motion" ("walk" ("anim" ("tho_custom_walk"))) "canned" (',
                        )
                    )
                    (mod / "zbd/motion/tho_walk.json").rename(
                        mod / "zbd/motion/tho_custom_walk.json"
                    )
                    overlays["sounds"].append(
                        {"name": "tho_tone", "set": "common", "file": "audio/voice.wav"}
                    )
                    effect_path = mod / "zbd/anim/tho_grass.json"
                    effect = json.loads(effect_path.read_text())
                    effect["static_sounds"] = [{"name": "tho_tone", "pad": None}]
                    effect_path.write_text(json.dumps(effect))
                    registry.write_text(json.dumps(overlays))
                    builder.build_complete_mech(
                        source,
                        self.root / "valid-tho",
                        native_runtime=Path(os.environ["MW3_COMPLETE_RUNTIME"]),
                        stock_root=Path(os.environ["MW3_COMPLETE_STOCK"]),
                    )
                if kind in ("sound", "image", "unused-sound", "unused-image"):
                    sound = kind.endswith("sound")
                    record = {
                        "name": name,
                        "file": "audio/voice.wav" if sound else "icons/red.zimg",
                    }
                    if sound:
                        record["set"] = "mech"
                    if kind.startswith("unused-"):
                        original = mod / record["file"]
                        record["file"] = "audio/unused.wav" if sound else "icons/unused.zimg"
                        shutil.copyfile(original, mod / record["file"])
                    overlays["sounds" if sound else "images"].append(record)
                    if name == "icon_thor_red":
                        materials = mod / "zbd/mechlib/materials.json"
                        materials.write_text(
                            json.dumps([{"Textured": {"texture_name": name, "ptr": 0}}])
                        )
                elif kind == "effect-set":
                    overlays["sounds"].append(
                        {"name": "bastion_tone", "set": name, "file": "audio/voice.wav"}
                    )
                    path = mod / "zbd/anim/bastion_grass.json"
                    effect = json.loads(path.read_text())
                    effect["static_sounds"] = [{"name": "bastion_tone", "pad": None}]
                    path.write_text(json.dumps(effect))
                elif kind.endswith("-set"):
                    overlays["sounds"][0 if kind == "voice-set" else 1]["set"] = name
                elif kind == "effect":
                    effect = json.loads((mod / f"zbd/anim/{model}_grass.json").read_text())
                    effect["anim_name"] = name
                    (mod / f"zbd/anim/{model}_extra.json").write_text(json.dumps(effect))
                elif kind == "motion":
                    definition = mod / f"zbd/dfn_{model}.zrd"
                    definition.write_bytes(
                        definition.read_bytes().replace(
                            b'"canned" (', b'"motion" ("walk" ("anim" ("thor_walk"))) "canned" ('
                        )
                    )
                    (mod / f"zbd/motion/{model}_walk.json").rename(
                        mod / "zbd/motion/thor_walk.json"
                    )
                elif kind == "node":
                    for path in mod.rglob("*"):
                        if path.is_file() and path.suffix in (".json", ".zrd"):
                            path.write_bytes(
                                path.read_bytes().replace(b"bastion_print.flt", name.encode())
                            )
                    (mod / "zbd/anim/bastion_print.flt.json").rename(mod / f"zbd/anim/{name}.json")
                registry.write_text(json.dumps(overlays))
                output = self.root / f"refused-{index}"
                expected = "cannot replace"
                if kind == "model":
                    expected = f"stock {model} namespace"
                elif kind == "effect-set":
                    expected = "requires a loaded mech/common set"
                elif kind.endswith("-set"):
                    expected = "requires a loaded mech set"
                elif "unused" in name:
                    expected = "unreferenced named overlay"
                with self.assertRaisesRegex(pack_builder.PackBuildError, expected):
                    builder.build_complete_mech(
                        source,
                        output,
                        native_runtime=Path(os.environ["MW3_COMPLETE_RUNTIME"]),
                        stock_root=Path(os.environ["MW3_COMPLETE_STOCK"]),
                    )
                self.assertEqual(list(output.glob("*.mw3pack")), [])

    @unittest.skipUnless(
        os.environ.get("MW3_COMPLETE_RUNTIME") and os.environ.get("MW3_COMPLETE_STOCK"),
        "requires the built native checker and admitted stock",
    )
    def test_stock_motion_collision_and_mixed_case_worlds(self):
        stock = self.root / "stock"
        shutil.copytree(Path(os.environ["MW3_COMPLETE_STOCK"]), stock)
        zbd = next(path for path in stock.iterdir() if path.name.lower() == "zbd")
        # Change letters through an intermediate name on case-insensitive hosts.
        for world in list(zbd.iterdir()):
            if not world.is_dir():
                continue
            for path in list(world.iterdir()):
                if path.name.lower() == "anim.zbd":
                    temporary = path.with_name("rename-bank")
                    path.rename(temporary)
                    temporary.rename(path.with_name("ANIM.ZBD"))
            temporary = world.with_name(world.name + "-rename")
            world.rename(temporary)
            temporary.rename(world.with_name(world.name.upper()))
        zbd.rename(stock / "rename-zbd")
        (stock / "rename-zbd").rename(stock / "ZBD")
        runtime = Path(os.environ["MW3_COMPLETE_RUNTIME"])
        source = TOOLS.parents[2] / "tests/fixtures/complete-mech"
        builder = self.builder()
        archive = builder.build_complete_mech(
            source, self.root / "mixed-case", native_runtime=runtime, stock_root=stock
        )
        self.assertTrue(archive.is_file())
        # An otherwise owned image must not shadow even an unused stock entry.
        image_bank = stock / "ZBD/rimage.zbd"
        original = image_bank.read_bytes()
        data = bytearray(original)
        self.assertGreater(struct.unpack_from("<i", data, 12)[0], 0)
        data[24:56] = b"BASTION_STOCK_IMAGE".ljust(32, b"\0")
        image_bank.write_bytes(data)
        owned_source = self.root / "owned-image-source"
        shutil.copytree(source, owned_source)
        mod = owned_source / "payload/mod"
        registry = mod / "zbd/named-overlays.json"
        overlays = json.loads(registry.read_text())
        overlays["images"].append({"name": "bastion_stock_image", "file": "icons/red.zimg"})
        registry.write_text(json.dumps(overlays))
        (mod / "zbd/mechlib/materials.json").write_text(
            json.dumps([{"Textured": {"texture_name": "bastion_stock_image", "ptr": 0}}])
        )
        try:
            with self.subTest(collision="stock image, case-insensitive"):
                output = self.root / "image-collision"
                with self.assertRaisesRegex(pack_builder.PackBuildError, "cannot replace.*image"):
                    builder.build_complete_mech(
                        owned_source, output, native_runtime=runtime, stock_root=stock
                    )
                self.assertEqual(list(output.glob("*.mw3pack")), [])
        finally:
            image_bank.write_bytes(original)
        # Reserve a valid admitted bank entry even when no stock share uses it.
        bank = stock / "ZBD/motion.zbd"
        data = bytearray(bank.read_bytes())
        version, count = struct.unpack_from("<II", data, len(data) - 8)
        self.assertEqual(version, 1)
        table = len(data) - 8 - count * 148
        renamed = False
        for index in range(count):
            offset = table + index * 148 + 8
            if data[offset : offset + 64].split(b"\0", 1)[0].lower() == b"thor_walk":
                data[offset : offset + 64] = b"bastion_walk".ljust(64, b"\0")
                renamed = True
        self.assertTrue(renamed, "stock must contain Thor's walk motion")
        bank.write_bytes(data)
        with self.assertRaisesRegex(pack_builder.PackBuildError, "stock/global motion"):
            builder.build_complete_mech(
                source, self.root / "motion-collision", native_runtime=runtime, stock_root=stock
            )
        self.assertEqual(list((self.root / "motion-collision").glob("*.mw3pack")), [])

    @unittest.skipUnless(
        os.environ.get("MW3_COMPLETE_RUNTIME") and os.environ.get("MW3_COMPLETE_STOCK"),
        "requires the built native checker and admitted stock",
    )
    def test_case_mismatched_stock_root(self):
        stock = self.root / "MixedCaseStock"
        shutil.copytree(Path(os.environ["MW3_COMPLETE_STOCK"]), stock)
        # Invoke the checker directly: Path.resolve in the builder can repair
        # the caller's spelling before the native --install entry sees it.
        result = subprocess.run(
            [
                os.environ["MW3_COMPLETE_RUNTIME"],
                "--check-mech-source",
                str(TOOLS.parents[2] / "tests/fixtures/complete-mech"),
                "--install",
                (stock.parent / "mIXEDcASEsTOCK").as_posix(),
            ],
            check=False,
            capture_output=True,
            text=True,
            timeout=180,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("mech-source-v1: valid", result.stdout.splitlines())

    def test_incomplete_mech_is_refused_without_an_archive(self):
        source = self.root / "source"
        payload = source / "payload"
        (payload / "mod").mkdir(parents=True)
        (source / "mech-source.json").write_text(
            json.dumps(
                {
                    "version": 1,
                    "roster": "missing808",
                    "model": "missing808",
                    "stock_services": [],
                    "soils": [],
                }
            )
        )
        (payload / "pack.json").write_text(
            json.dumps(
                {
                    "schema_version": 3,
                    "game_id": "mw3",
                    "id": "missing808",
                    "name": "Incomplete",
                    "version": "0.1.0",
                    "gameplay": {"root": "mod"},
                }
            )
        )
        (payload / "mod/mod.txt").write_text(
            "name=Missing\nmech=missing808 tech=clan mass=70 class=heavy\n"
        )
        with self.assertRaises(pack_builder.PackBuildError):
            self.builder().build_complete_mech(source, self.root / "output")
        self.assertEqual(list(self.root.rglob("*.mw3pack")), [])

    def development_source(self, payload_extra: dict | None = None) -> Path:
        """A complete-mech source whose payload pack.json carries the extra fields."""
        source = self.root / f"dev-source-{len(list(self.root.iterdir()))}"
        payload = source / "payload"
        (payload / "mod").mkdir(parents=True)
        (source / "mech-source.json").write_text(
            json.dumps(
                {
                    "version": 1,
                    "roster": "devmech",
                    "model": "devmech",
                    "stock_services": [],
                    "soils": [],
                }
            ),
            encoding="utf-8",
        )
        manifest = {
            "schema_version": 3,
            "game_id": "mw3",
            "id": "dev-pack",
            "name": "Dev pack",
            "version": "0.1.0",
            "gameplay": {"root": "mod"},
        }
        manifest.update(payload_extra or {})
        (payload / "pack.json").write_text(json.dumps(manifest), encoding="utf-8")
        (payload / "mod" / "mod.txt").write_text(
            "name=Dev pack\nmech=devmech tech=clan mass=70 class=heavy model=devmech\n",
            encoding="utf-8",
        )
        return source

    def fake_native_admission(self) -> subprocess.CompletedProcess:
        # The only subprocess the builder starts in these tests is the native
        # --check-mech-source admission, faked as a success.
        return subprocess.CompletedProcess([], 0, stdout="mech-source-v1: valid\n", stderr="")

    def test_reserved_development_version_refused_by_default_and_built_locally(self):
        builder = self.builder()
        source = self.development_source({"min_engine_version": "0.0.0"})
        runtime = self.root / "runtime.exe"
        runtime.write_bytes(b"authored fixture")
        stock = self.root / "stock"
        (stock / "zbd").mkdir(parents=True)
        with patch.object(subprocess, "run", return_value=self.fake_native_admission()):
            with self.assertRaises(pack_builder.PackBuildError) as refused:
                builder.build_complete_mech(
                    source, self.root / "out", native_runtime=runtime, stock_root=stock
                )
            self.assertIn("min-engine-version-reserved", str(refused.exception))
            self.assertEqual(list((self.root / "out").glob("*.mw3pack")), [])
            archive = builder.build_complete_mech(
                source, self.root / "out-local", native_runtime=runtime, stock_root=stock,
                local_mod_studio=True,
            )
        self.assertTrue(archive.is_file())

    def test_local_context_is_forwarded_to_the_generic_builder(self):
        builder = self.builder()
        source = self.development_source({"min_engine_version": "0.0.0"})
        runtime = self.root / "runtime.exe"
        runtime.write_bytes(b"authored fixture")
        stock = self.root / "stock"
        (stock / "zbd").mkdir(parents=True)
        seen: list[bool] = []

        def fake_build_pack(*_args, **kwargs):
            seen.append(bool(kwargs.get("local_mod_studio", False)))
            return self.root / "candidate.mw3pack"

        with (
            patch.object(subprocess, "run", return_value=self.fake_native_admission()),
            patch.object(builder.pack_builder, "build_pack", fake_build_pack),
        ):
            builder.build_complete_mech(
                source, self.root / "o1", native_runtime=runtime, stock_root=stock
            )
            builder.build_complete_mech(
                source, self.root / "o2", native_runtime=runtime, stock_root=stock,
                local_mod_studio=True,
            )
        self.assertEqual(seen, [False, True])

    def test_forged_flag_in_the_payload_manifest_is_refused(self):
        builder = self.builder()
        source = self.development_source(
            {"min_engine_version": "0.0.0", "local_mod_studio": True}
        )
        runtime = self.root / "runtime.exe"
        runtime.write_bytes(b"authored fixture")
        stock = self.root / "stock"
        (stock / "zbd").mkdir(parents=True)
        with patch.object(subprocess, "run", return_value=self.fake_native_admission()):
            with self.assertRaises(pack_builder.PackBuildError) as refused:
                builder.build_complete_mech(
                    source, self.root / "out", native_runtime=runtime, stock_root=stock,
                    local_mod_studio=True,
                )
        # The local flag relaxes no other check: the closed manifest schema still
        # refuses the forged field.
        self.assertIn("manifest-unknown-field", str(refused.exception))
        self.assertEqual(list((self.root / "out").glob("*.mw3pack")), [])

    @unittest.skipUnless(os.environ.get("MW3_COMPLETE_RUNTIME"), "requires built native runtime")
    def test_native_checker_requires_explicit_stock_input(self):
        result = subprocess.run(
            [
                os.environ["MW3_COMPLETE_RUNTIME"],
                "--check-mech-source",
                str(TOOLS.parents[2] / "tests/fixtures/complete-mech"),
            ],
            check=False,
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(result.returncode, 1)
        self.assertIn("--install STOCK is required", result.stdout + result.stderr)

    @unittest.skipUnless(
        os.environ.get("MW3_COMPLETE_RUNTIME") and os.environ.get("MW3_COMPLETE_STOCK"),
        "requires the built native checker and admitted stock",
    )
    def test_authored_fixture_and_resource_mutations(self):
        source = self.root / "source"
        shutil.copytree(TOOLS.parents[2] / "tests/fixtures/complete-mech", source)
        (source / "donor-provenance.json").write_text(
            '{"version":1,"note":"authored build-only provenance fixture"}', encoding="utf-8"
        )
        runtime = Path(os.environ["MW3_COMPLETE_RUNTIME"])
        stock = Path(os.environ["MW3_COMPLETE_STOCK"])
        builder = self.builder()
        snapshot = lambda folder: {
            p.relative_to(folder).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in folder.rglob("*")
            if p.is_file()
        }
        before, stock_before = snapshot(source), snapshot(stock)
        with patch.object(subprocess, "run", wraps=subprocess.run) as native_run:
            archive = builder.build_complete_mech(
                source, self.root / "good", native_runtime=runtime, stock_root=stock
            )
            environment = native_run.call_args_list[0].kwargs["env"]
            self.assertEqual(environment.get("TMPDIR"), environment["TEMP"])
            self.assertEqual(environment["TMP"], environment["TEMP"])
        second = builder.build_complete_mech(
            source, self.root / "repeat", native_runtime=runtime, stock_root=stock
        )
        self.assertEqual(archive.read_bytes(), second.read_bytes())
        self.assertEqual(snapshot(source), before)
        self.assertEqual(snapshot(stock), stock_before)
        with zipfile.ZipFile(archive) as packed:
            self.assertNotIn("mech-source.json", packed.namelist())
            self.assertNotIn("donor-provenance.json", packed.namelist())
            self.assertTrue(all(not n.endswith((".zbd", ".zip")) for n in packed.namelist()))
            for name in packed.namelist():
                if name != "pack.json":
                    self.assertEqual(packed.read(name), (source / "payload" / name).read_bytes())
        # Each family is required. Restore the exact input after each refusal.
        required = [
            "mod/zbd/dfn_bastion.zrd",
            "mod/zbd/mechlib/materials.json",
            "mod/zbd/mechlib/mech_bastion.flt.json",
            "mod/zbd/mechlib/mech_bastion_1.flt.json",
            "mod/zbd/mechlib/mech_bastion_hud.flt.json",
            "mod/zbd/motion/bastion_walk.json",
            "mod/zbd/mech-stock-shares.json",
            "mod/zbd/named-overlays.json",
            "mod/zbd/anim/bastion_print.flt.json",
            "mod/zbd/anim/bastion_narc.json",
            "mod/zbd/anim/bastion_grass.json",
            "mod/audio/voice.wav",
            "mod/audio/step.wav",
            "mod/icons/green.zimg",
            "visuals/close.bwmesh",
            "visuals/distant.bwmesh",
            "visuals/colour.bwtex",
        ]
        for i, name in enumerate(required):
            with self.subTest(missing=name):
                path = source / "payload" / name
                original = path.read_bytes()
                path.unlink()
                try:
                    output = self.root / f"missing-{i}"
                    with self.assertRaises(pack_builder.PackBuildError):
                        builder.build_complete_mech(
                            source, output, native_runtime=runtime, stock_root=stock
                        )
                    self.assertEqual(list(output.glob("*.mw3pack")), [])
                finally:
                    path.write_bytes(original)
        mutations = [
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(
                    b'"narc" ("bastion_narc" "node" ("bastion_print.flt") "ofs" (0.0 1.0 0.0))', b""
                ),
                "narc",
            ),
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(b'"radius" (0.0)', b'"radius" (-1.0)'),
                "radius",
            ),
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(
                    b'"canned" (',
                    b'"motion" ("walk" ("trans" (0.02 0.1)) "trot" ("trans" (0.9 0.95))) "canned" (',
                ),
                "overlap",
            ),
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(b'"ofs" (0.0 6.0 0.0)', b'"ofs" (0.0 6.0)'),
                "offset",
            ),
            ("mech-source.json", lambda b: b.replace(b'"version": 1', b'"version": 2'), "version"),
            (
                "mech-source.json",
                lambda b: b.replace(b'"roster": "bastion"', b'"roster": "other"'),
                "disagree",
            ),
            (
                "mech-source.json",
                lambda b: b.replace(b'"version": 1', b'"version": 1, "donor": "C:/game"'),
                "field",
            ),
            (
                "payload/mod/zbd/mechlib/mech_bastion_1.flt.json",
                lambda b: b.replace(b'"name": "rfoot"', b'"name": "lfoot"'),
                "duplicate",
            ),
            (
                "payload/mod/zbd/mechlib/mech_bastion_1.flt.json",
                lambda b: b.replace(b'"name": "firepoint02"', b'"name": "missingfp"'),
                "firepoint02",
            ),
            (
                "payload/mod/zbd/mechlib/mech_bastion.flt.json",
                lambda b: b.replace(b'"material_index": 0', b'"material_index": 99'),
                "material",
            ),
            (
                "payload/mod/zbd/mechlib/mech_bastion.flt.json",
                lambda b: b.replace(b'"Object3d"', b'"Camera"', 1),
                "Object3d",
            ),
            (
                "payload/mod/zbd/motion/bastion_walk.json",
                lambda b: b.replace(b'"name": "hip"', b'"name": "missing"'),
                "channel",
            ),
            (
                "payload/mod/zbd/mech-stock-shares.json",
                lambda b: b.replace(b"thor_destroy", b"unresolved"),
                "unresolved",
            ),
            (
                "payload/mod/zbd/mech-stock-shares.json",
                lambda b: b.replace(b'"stock": "thor_fallf"', b'"stock": "../thor_fallf"'),
                "identifier",
            ),
            (
                "payload/mod/zbd/mech-stock-shares.json",
                lambda b: b.replace(b'"version": 1', b'"version": 1, "version": 1'),
                "duplicate",
            ),
            (
                "payload/mod/zbd/named-overlays.json",
                lambda b: b.replace(b"audio/voice.wav", b"../voice.wav"),
                "overlay",
            ),
            (
                "payload/mod/zbd/anim/bastion_grass.json",
                lambda b: b.replace(b"bastion_print.flt", b"missing_node.flt"),
                "node",
            ),
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(b'"bastion_cage"', b'"absent_cage"'),
                "cage",
            ),
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(b'"firepoint02" "group"', b'"missingfp" "group"'),
                "part",
            ),
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(b'"ammo" (200', b'"ammo" (0'),
                "ammo",
            ),
            (
                "payload/visuals/distant.bwmesh",
                lambda b: b.replace(b"Pelvis", b"Wrong_", 1),
                "joint",
            ),
            (
                "payload/visuals/distant.bwmesh",
                lambda b: b.replace(b"rfoot", b"other", 1),
                "control",
            ),
            ("payload/visuals/colour.bwtex", lambda b: b[:20], "prepared"),
            # An own cockpit needs an explicit eye inside its own model.
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(b'"camera" ("attach" ("desired_pos" (0.0 0.02 0.0)))\n', b""),
                "cockpit eye (camera attach desired_pos) is required",
            ),
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(b"(0.0 0.02 0.0)", b"(0.0 2.0 0.0)"),
                "cockpit eye is the game default",
            ),
            (
                "payload/mod/zbd/dfn_bastion.zrd",
                lambda b: b.replace(b"(0.0 0.02 0.0)", b"(0.0 5.0 0.0)"),
                "cockpit eye is outside the cockpit",
            ),
            # Cockpit materials use own images, and no payload image may replace a
            # stock cockpit image (existing rules, cockpit cases).
            (
                "payload/mod/zbd/mechlib/materials.json",
                lambda b: b.replace(
                    b"[", b'[{"Textured": {"texture_name": "cpit_anib", "ptr": 1}},', 1
                ),
                "own named image",
            ),
            (
                "payload/mod/zbd/named-overlays.json",
                lambda b: b.replace(
                    b'"images": [', b'"images": [{"name": "cpit_anib", "file": "icons/grey.zimg"},'
                ),
                "cannot replace another mech/global image: cpit_anib",
            ),
        ]
        for i, (name, mutate, message) in enumerate(mutations):
            with self.subTest(mutation=name, expected=message):
                path = source / name
                original = path.read_bytes()
                path.write_bytes(mutate(original))
                try:
                    output = self.root / f"invalid-{i}"
                    with self.assertRaises(pack_builder.PackBuildError) as refused:
                        builder.build_complete_mech(
                            source, output, native_runtime=runtime, stock_root=stock
                        )
                    self.assertIn(message.lower(), str(refused.exception).lower())
                    self.assertEqual(list(output.glob("*.mw3pack")), [])
                finally:
                    path.write_bytes(original)
        hidden = source / "payload/mod/zbd/hidden-stock.dat"
        hidden.write_bytes(b"undeclared bytes")
        with self.assertRaisesRegex(pack_builder.PackBuildError, "untraversed payload"):
            builder.build_complete_mech(
                source, self.root / "hidden", native_runtime=runtime, stock_root=stock
            )
        hidden.unlink()
        self.assertEqual(snapshot(source), before)
        self.assertEqual(snapshot(stock), stock_before)

    @unittest.skipUnless(
        os.environ.get("MW3_COMPLETE_RUNTIME") and os.environ.get("MW3_COMPLETE_STOCK"),
        "requires the built native checker and admitted stock",
    )
    def test_own_cockpit_eye_is_finite_and_inside_by_margin(self):
        runtime = Path(os.environ["MW3_COMPLETE_RUNTIME"])
        stock = Path(os.environ["MW3_COMPLETE_STOCK"])
        builder = self.builder()
        source = self.root / "eye-source"
        shutil.copytree(TOOLS.parents[2] / "tests/fixtures/complete-mech", source)
        definition = source / "payload/mod/zbd/dfn_bastion.zrd"
        original = definition.read_bytes()
        fixture_eye = b"(0.0 0.02 0.0)"
        self.assertIn(fixture_eye, original)

        def check_eye(name, eye, message=None):
            definition.write_bytes(original.replace(fixture_eye, eye))
            output = self.root / name
            with self.subTest(eye=eye, expected=message or "admitted"):
                if message is None:
                    archive = builder.build_complete_mech(
                        source, output, native_runtime=runtime, stock_root=stock
                    )
                    self.assertTrue(archive.is_file())
                    return
                with self.assertRaises(pack_builder.PackBuildError) as refused:
                    builder.build_complete_mech(
                        source, output, native_runtime=runtime, stock_root=stock
                    )
                self.assertIn(message.lower(), str(refused.exception).lower())
                self.assertEqual(list(output.glob("*.mw3pack")), [])

        # 1e999 overflows the reader's float to infinity on either axis.
        check_eye("plus-infinity", b"(1e999 0.02 0.0)", "cockpit eye is not finite")
        check_eye("minus-infinity", b"(0.0 0.02 -1e999)", "cockpit eye is not finite")
        # The fixture cockpit's box is x -0.25..0.25, y -0.25..0.25, z -0.5..0.25 (the
        # converter's micrometre quantization keeps it exact). The eye may sit up to 0.25
        # outside it, edge included: 0.5 is admitted and 0.501 is not.
        check_eye("margin-edge", b"(0.5 0.02 0.0)")
        check_eye("margin-edge-opposite", b"(-0.5 0.02 0.5)")
        check_eye("past-margin", b"(0.501 0.02 0.0)", "cockpit eye is outside the cockpit")

        # A rotated facade part with no vertices must not stretch the cockpit box:
        # model_box would mirror its unset box into an infinite one.
        cockpit_path = source / "payload/mod/zbd/mechlib/mech_bastion_hud.flt.json"
        cockpit = json.loads(cockpit_path.read_text(encoding="utf-8"))
        empty_model = dict(cockpit["models"][0])
        empty_model.update(
            model_type="Facade",
            vertices=[],
            polygons=[],
            polygons_ptr=0,
            vertices_ptr=0,
            bbox_diag=0,
        )
        cockpit["models"].append(empty_model)
        empty_node = json.loads(json.dumps(cockpit["nodes"][0]))
        empty_node.update(
            name="bastion_empty",
            model_index=len(cockpit["models"]) - 1,
            parent_indices=[0],
            child_indices=[],
            index=2,
        )
        # The generated cockpit's nodes use "Initial"; this part needs a rotation.
        empty_node["data"]["Object3d"]["transform"] = {
            "RotateTranslateScale": {
                "rotate": {"x": 0.3, "y": 0.4, "z": 0.5},
                "translate": {"x": 0, "y": 0, "z": 0},
                "scale": {"x": 1, "y": 1, "z": 1},
            }
        }
        cockpit["nodes"][0]["child_indices"].append(len(cockpit["nodes"]))
        cockpit["nodes"].append(empty_node)
        cockpit_path.write_text(json.dumps(cockpit), encoding="utf-8")
        check_eye("empty-part-in-box", fixture_eye)
        check_eye("empty-part-far", b"(0.0 5.0 0.0)", "cockpit eye is outside the cockpit")

    @unittest.skipUnless(
        os.environ.get("MW3_COMPLETE_RUNTIME") and os.environ.get("MW3_COMPLETE_STOCK"),
        "requires the built native checker and admitted stock",
    )
    def test_cockpit_is_own_or_borrowed_and_may_carry_an_hd_visual(self):
        runtime = Path(os.environ["MW3_COMPLETE_RUNTIME"])
        stock = Path(os.environ["MW3_COMPLETE_STOCK"])
        builder = self.builder()

        def build(source, name):
            return builder.build_complete_mech(
                source, self.root / name, native_runtime=runtime, stock_root=stock
            )

        def refused(source, name, message):
            with self.assertRaises(pack_builder.PackBuildError) as refusal:
                build(source, name)
            self.assertIn(message.lower(), str(refusal.exception).lower())
            self.assertEqual(list((self.root / name).glob("*.mw3pack")), [])

        # Borrow Orion's stock cockpit. Its cage node is the stock tree's root,
        # and the stock eye is kept, so no own cockpit tree is needed.
        source = self.root / "borrow-source"
        shutil.copytree(TOOLS.parents[2] / "tests/fixtures/complete-mech", source)
        mod = source / "payload/mod/zbd"
        own_cockpit = mod / "mechlib/mech_bastion_hud.flt.json"
        own_cockpit_bytes = own_cockpit.read_bytes()
        shares_path = mod / "mech-stock-shares.json"
        shares = json.loads(shares_path.read_text(encoding="utf-8"))
        shares["shares"].append(
            {"mech": "bastion", "kind": "cockpit", "slot": "hud", "stock": "mech_orion_hud"}
        )
        shares_path.write_text(json.dumps(shares, indent=2) + "\n", encoding="utf-8")
        definition = mod / "dfn_bastion.zrd"
        # Drop the eye too: a borrowed cockpit may omit it.
        borrowed_definition = definition.read_bytes().replace(
            b'("bastion_cage")', b'("mech_orion_hud.flt")'
        )
        eye_line = b'"camera" ("attach" ("desired_pos" (0.0 0.02 0.0)))\n'
        self.assertIn(eye_line, borrowed_definition)
        definition.write_bytes(borrowed_definition.replace(eye_line, b""))
        own_cockpit.unlink()
        self.assertTrue(build(source, "borrowed").is_file())
        # Own and borrowed together is ambiguous.
        own_cockpit.write_bytes(own_cockpit_bytes)
        refused(source, "both", "cockpit.hud: both own and shared")
        # Neither own nor borrowed leaves the mech without a cockpit.
        own_cockpit.unlink()
        shares["shares"].pop()
        shares_path.write_text(json.dumps(shares, indent=2) + "\n", encoding="utf-8")
        refused(source, "neither", "cockpit.hud: missing own resource or explicit stock share")

        # The fixture's own cockpit, generated by the cockpit converter with its HD
        # cockpit visual, is admitted and packaged.
        source = self.root / "visual-source"
        shutil.copytree(TOOLS.parents[2] / "tests/fixtures/complete-mech", source)
        manifest_path = source / "payload/pack.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertEqual(manifest["min_engine_version"], "1.0.0")
        cockpit_visual = next(v for v in manifest["visuals"] if v["kind"] == "cockpit")
        archive = build(source, "hd-cockpit")
        with zipfile.ZipFile(archive) as packed:
            self.assertIn("visuals/cockpit-marks.json", packed.namelist())
            self.assertIn("visuals/cockpit.bwmesh", packed.namelist())
        # A second cockpit visual on the same model is refused.
        manifest["visuals"].append(cockpit_visual)
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        refused(source, "two-cockpits", "one own cockpit visual")

    @unittest.skipUnless(
        os.environ.get("MW3_COMPLETE_RUNTIME") and os.environ.get("MW3_COMPLETE_STOCK"),
        "requires the built native checker and admitted stock",
    )
    def test_native_leg_topology(self):
        source = self.root / "source"
        shutil.copytree(TOOLS.parents[2] / "tests/fixtures/complete-mech", source)
        runtime = Path(os.environ["MW3_COMPLETE_RUNTIME"])
        stock = Path(os.environ["MW3_COMPLETE_STOCK"])
        builder = self.builder()
        # Both LODs use authored hip-frame targets, like the stock Orion.
        builder.build_complete_mech(
            source, self.root / "good", native_runtime=runtime, stock_root=stock
        )
        for lod, suffix in enumerate(("", "_1")):
            path = source / f"payload/mod/zbd/mechlib/mech_bastion{suffix}.flt.json"
            original = path.read_bytes()
            for case, message in (
                ("missing", "missing part/control lfoot"),
                ("unrelated", "lfoot must have parent hip"),
                ("calf-parent", "lfoot must have parent hip"),
                ("crossed-calf", "lcalf must have parent lthigh"),
                ("cycle", "loop in child_indices"),
                ("zero-thigh", "zero-length leg segments"),
                ("lateral-thigh", "zero-length leg segments"),
                ("zero-calf", "zero-length leg segments"),
                # "lateral-calf" leaves the ankle at (1, 0, 0) in the calf frame: an
                # X-only segment the YZ length refuses. "rotated-lateral-calf" gives
                # lthigh a Matrix transform holding a half turn about Z, so the ankle
                # is (0.5, 0, 0) in the calf frame only when inverse_point's rotation
                # terms are applied; ignoring them would give about (-0.5, 3.8, 0),
                # which the YZ length would admit.
                ("lateral-calf", "zero-length leg segments"),
                ("rotated-lateral-calf", "zero-length leg segments"),
            ):
                with self.subTest(lod=lod, case=case):
                    tree = json.loads(original)
                    nodes = tree["nodes"]
                    indices = {node["name"]: i for i, node in enumerate(nodes)}
                    foot = nodes[indices["lfoot"]]
                    calf = nodes[indices["lcalf"]]
                    if case == "missing":
                        foot["name"] = "missingfoot"
                    elif case in ("unrelated", "calf-parent", "crossed-calf"):
                        child = calf if case == "crossed-calf" else foot
                        parent = {
                            "unrelated": "torso",
                            "calf-parent": "lcalf",
                            "crossed-calf": "rthigh",
                        }[case]
                        index = indices[child["name"]]
                        nodes[child["parent_indices"][0]]["child_indices"].remove(index)
                        child["parent_indices"] = [indices[parent]]
                        nodes[indices[parent]]["child_indices"].append(index)
                    elif case == "cycle":
                        foot["child_indices"].append(indices["hip"])
                    elif case == "rotated-lateral-calf":
                        # Half turn about Z on lthigh: r00 = r11 = -1, r22 = 1, the
                        # other rotation entries 0, the r3x entries the translation.
                        matrix = {
                            "r00": -1, "r01": 0, "r02": 0,
                            "r10": 0, "r11": -1, "r12": 0,
                            "r20": 0, "r21": 0, "r22": 1,
                            "r30": -1, "r31": -0.6, "r32": 0,
                        }  # fmt: skip
                        thigh = nodes[indices["lthigh"]]
                        thigh["data"]["Object3d"]["transform"] = {"Matrix": matrix}
                        transform = foot["data"]["Object3d"]["transform"]
                        transform["RotateTranslateScale"]["translate"] = dict(
                            zip("xyz", (-1.5, 1.3, 0.2))
                        )
                    else:
                        child = foot if case in ("zero-calf", "lateral-calf") else calf
                        position = {
                            "zero-thigh": (0, 0, 0),
                            "lateral-thigh": (1, 0, 0),
                            "zero-calf": (-1, -2.5, 0.2),
                            "lateral-calf": (0, -2.5, 0.2),
                        }[case]
                        transform = child["data"]["Object3d"]["transform"]
                        transform["RotateTranslateScale"]["translate"] = dict(zip("xyz", position))
                    path.write_text(json.dumps(tree))
                    try:
                        output = self.root / f"invalid-{lod}-{case}"
                        with self.assertRaisesRegex(pack_builder.PackBuildError, message):
                            builder.build_complete_mech(
                                source, output, native_runtime=runtime, stock_root=stock
                            )
                        self.assertEqual(list(output.glob("*.mw3pack")), [])
                    finally:
                        path.write_bytes(original)


if __name__ == "__main__":
    unittest.main()
