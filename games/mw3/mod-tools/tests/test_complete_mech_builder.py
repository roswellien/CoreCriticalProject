"""Complete-mech admission uses the real native readers, never mocked success."""

import hashlib
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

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
        runtime = Path(os.environ["MW3_COMPLETE_RUNTIME"])
        stock = Path(os.environ["MW3_COMPLETE_STOCK"])
        builder = self.builder()
        snapshot = lambda folder: {
            p.relative_to(folder).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in folder.rglob("*")
            if p.is_file()
        }
        before, stock_before = snapshot(source), snapshot(stock)
        archive = builder.build_complete_mech(
            source, self.root / "good", native_runtime=runtime, stock_root=stock
        )
        second = builder.build_complete_mech(
            source, self.root / "repeat", native_runtime=runtime, stock_root=stock
        )
        self.assertEqual(archive.read_bytes(), second.read_bytes())
        self.assertEqual(snapshot(source), before)
        self.assertEqual(snapshot(stock), stock_before)
        with zipfile.ZipFile(archive) as packed:
            self.assertNotIn("mech-source.json", packed.namelist())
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


if __name__ == "__main__":
    unittest.main()
