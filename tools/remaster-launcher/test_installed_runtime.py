"""Exercise installed preparation without game bytes, replacement packs or Pillow."""
import tempfile
import unittest
import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path
from unittest.mock import PropertyMock, patch

import native_assets
import prepared_environment_packs
import refresh_content_runtime
import stage_native_runtime
import test_prepared_environment_packs as environment_fixtures


class InstalledPreparationTests(unittest.TestCase):
    def test_generated_stock_headlights_are_in_metadata_and_runtime_pins(self):
        import stage_mw3_re_runtime as producer

        catalog = b"MWHDLT1\0authored-fixture"
        generated = (("resources/stock-headlights.bin", catalog),)
        components = [dict(name="fixture", version="1", source="authored",
                           notices=["LICENSE.txt"])]
        metadata, _ = producer._metadata([], components, "a" * 40, "fixture", "b" * 64,
                                         generated_files=generated)
        witness = json.loads(dict(metadata)["metadata/build-observation.json"])
        pin = producer._pins([], generated)["resources/stock-headlights.bin"]
        self.assertEqual(witness["artifacts"]["resources/stock-headlights.bin"], pin)
        descriptor = json.loads(producer._descriptor(
            producer._pins([], generated), "a" * 40, "fixture", "build"))
        self.assertEqual(descriptor["files"]["resources/stock-headlights.bin"], pin)
        self.assertIn("resources/stock-headlights.bin", descriptor["dependencies"])
        self.assertEqual(descriptor["capabilities"], {"controller-profile": [1], "input-bindings": [1], "vsync": [1]})

    def _synthetic_mw3h(self, width, height, *, magic=b"MW3H", uvs=(0.0, 0.0, 1.0, 1.0), fill=b"\x10\x20\x30\xff"):
        header = struct.pack("<4sII4f", magic, width, height, *uvs)
        return header + fill * (width * height)

    def _synthetic_mwfx1(self, records, *, magic=b"MWFX1\0\0\0", declared_count=None):
        count = len(records) if declared_count is None else declared_count
        body = b"".join(struct.pack("<4IQ6f", *record) for record in records)
        return struct.pack("<8sI", magic, count) + body

    def _synthetic_explosion_bundle(self, root):
        import explosion_resources

        sheet_dir = root / "blast-sheets"
        sheet_dir.mkdir(parents=True, exist_ok=True)
        pins = []
        for index, pin in enumerate(explosion_resources.EXPECTED_PINS):
            if pin.is_sheet:
                width, height = 8, pin.rows
                pixel = bytes((index + 1, 0x20, 0x30, 0xff))
                data = self._synthetic_mw3h(width, height, fill=pixel)
                (root / pin.relative).write_bytes(data)
                pins.append(explosion_resources.ResourcePin(
                    relative=pin.relative, bytes=len(data),
                    sha256=hashlib.sha256(data).hexdigest(),
                    width=width, height=height, rows=pin.rows))
            else:
                data = self._synthetic_mwfx1([
                    (64, 64, 1, 6, 0x1001, 28.0, 2.5, 0.5, 1.0, 0.6, 0.2),
                    (64, 64, 1, 6, 0x1002, 45.0, 4.0, 0.5, 1.0, 0.8, 0.3),
                ])
                (root / pin.relative).write_bytes(data)
                pins.append(explosion_resources.ResourcePin(
                    relative=pin.relative, bytes=len(data),
                    sha256=hashlib.sha256(data).hexdigest()))
        return tuple(pins)

    def test_mwfx1_minimum_lifetime(self):
        import explosion_resources
        def catalog(lifetime):
            return self._synthetic_mwfx1([
                (64,64,1,6,0x1001,28.0,2.5,lifetime,1.0,0.6,0.2),
                (64,64,1,6,0x1002,45.0,4.0,0.5,1.0,0.8,0.3),
            ])
        assert explosion_resources.validate_mwfx1(catalog(0.01)) is None
        with self.assertRaises(ValueError):
            explosion_resources.validate_mwfx1(catalog(0.009))

    def test_explosion_resources_reviewed_pin_table_contract(self):
        import explosion_resources

        self.assertEqual(len(explosion_resources.EXPECTED_PINS), 8)
        sheets = [pin for pin in explosion_resources.EXPECTED_PINS if pin.is_sheet]
        catalogs = [pin for pin in explosion_resources.EXPECTED_PINS if not pin.is_sheet]
        self.assertEqual(len(sheets), 7)
        self.assertEqual(len(catalogs), 1)
        self.assertEqual(catalogs[0].relative, "stock-effect-lights.bin")
        self.assertEqual(catalogs[0].bytes, 41724)
        self.assertEqual(sum(1 for pin in sheets if (pin.width, pin.height, pin.bytes) == (2048, 2048, 16777244)), 6)
        self.assertEqual(sum(1 for pin in sheets if (pin.width, pin.height, pin.bytes) == (2048, 1024, 8388636)), 1)
        for pin in explosion_resources.EXPECTED_PINS:
            self.assertRegex(pin.sha256, r"\A[0-9a-f]{64}\Z")
            self.assertTrue(pin.staged_relative.startswith("resources/"))
            if pin.is_sheet:
                self.assertTrue(pin.relative.startswith("blast-sheets/"))

    def test_explosion_resources_synthetic_validation_and_drift(self):
        import explosion_resources

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "explosions"
            pins = self._synthetic_explosion_bundle(root)
            inputs, staged = explosion_resources.collect_explosion_resources(root, pins=pins)
            self.assertEqual(len(inputs), 8)
            self.assertEqual(len(staged), 8)
            self.assertEqual({name for name, _ in staged}, explosion_resources.STAGED_PATHS)

            # Unexpected member in root or blast-sheets is rejected.
            extra_root = root / "unexpected.txt"
            extra_root.write_text("extra\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "must contain only"):
                explosion_resources.collect_explosion_resources(root, pins=pins)
            extra_root.unlink()

            extra_sheet = root / "blast-sheets/extra.mw3h"
            extra_sheet.write_bytes(b"extra")
            with self.assertRaisesRegex(ValueError, "missing or unexpected"):
                explosion_resources.collect_explosion_resources(root, pins=pins)
            extra_sheet.unlink()

            # Missing sheet is rejected.
            dust = root / "blast-sheets/dust_burst.mw3h"
            saved_dust = dust.read_bytes()
            dust.unlink()
            with self.assertRaisesRegex(ValueError, "missing or unexpected"):
                explosion_resources.collect_explosion_resources(root, pins=pins)

            # Wrong size is rejected before reading file bytes.
            dust.write_bytes(saved_dust + b"\x00")
            with patch.object(Path, "open", side_effect=AssertionError("read before size check")), \
                 self.assertRaisesRegex(ValueError, "size mismatch"):
                explosion_resources.collect_explosion_resources(root, pins=pins)

            # Wrong SHA-256 hash with matching size is rejected.
            tampered = bytearray(saved_dust)
            tampered[-1] ^= 0x01
            dust.write_bytes(bytes(tampered))
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                explosion_resources.collect_explosion_resources(root, pins=pins)
            dust.write_bytes(saved_dust)

            # Identity drift during read is rejected.
            original_identity = explosion_resources._identity
            calls = {"count": 0}
            def drifting_identity(path):
                value = original_identity(path)
                if path == dust:
                    calls["count"] += 1
                    if calls["count"] > 1:
                        return (value[0], value[1], value[2], value[3] + 1)
                return value
            with patch.object(explosion_resources, "_identity", side_effect=drifting_identity), \
                 self.assertRaisesRegex(ValueError, "changed during read"):
                explosion_resources.collect_explosion_resources(root, pins=pins)

            # Duplicate file alias (hardlink) is rejected.
            wisp = root / "blast-sheets/smoke_wisp.mw3h"
            saved_wisp = wisp.read_bytes()
            wisp.unlink()
            os.link(dust, wisp)
            try:
                with self.assertRaisesRegex(ValueError, "duplicate file alias"):
                    explosion_resources.collect_explosion_resources(root, pins=pins)
            finally:
                wisp.unlink()
                wisp.write_bytes(saved_wisp)

            # Corrupt MW3H and MWFX1 payloads fail contract checks even with matching pins.
            bad_magic = self._synthetic_mw3h(8, 8, magic=b"NOPE")
            bad_uvs = self._synthetic_mw3h(8, 8, uvs=(0.0, 0.0, 0.5, 1.0))
            for payload in (bad_magic, bad_uvs, b"short"):
                with self.subTest(mw3h=payload[:4]), self.assertRaises(ValueError):
                    explosion_resources.validate_mw3h(payload, 8, 8, 8)
            no_blast = self._synthetic_mwfx1([(64, 64, 1, 6, 0x1001, 28.0, 2.5, 0.5, 1.0, 0.6, 0.2)])
            dup_key = self._synthetic_mwfx1([
                (64, 64, 1, 6, 0x1001, 45.0, 4.0, 0.5, 1.0, 0.8, 0.3),
                (64, 64, 1, 6, 0x1001, 45.0, 4.0, 0.5, 1.0, 0.8, 0.3),
            ])
            bad_fx_magic = self._synthetic_mwfx1(
                [(64, 64, 1, 6, 0x1001, 45.0, 4.0, 0.5, 1.0, 0.8, 0.3)], magic=b"MWFX2\0\0\0")
            for payload in (no_blast, dup_key, bad_fx_magic, no_blast[:-1], no_blast + b"\x00"):
                with self.assertRaises(ValueError):
                    explosion_resources.validate_mwfx1(payload)

    def test_enhanced_explosions_capability_metadata_and_version_pin(self):
        import explosion_resources
        import stage_mw3_re_runtime as producer

        self.assertEqual(producer._runtime_version("1.2.3"), "1.2.3")
        for bad in ("", "1.2", "1.2.3\n", "1.2.3-preview", "v1.2.3", "1.2.3 ", "\u0661.\u0662.\u0663",
                    "1.0.073", "2147483648.0.1"):
            with self.subTest(bad_version=bad), self.assertRaisesRegex(ValueError, "numeric runtime version"):
                producer._runtime_version(bad)

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bundle_dir = root / "explosions"
            pins = self._synthetic_explosion_bundle(bundle_dir)
            _, explosion_generated = explosion_resources.collect_explosion_resources(bundle_dir, pins=pins)
            generated = (
                ("resources/stock-headlights.bin", b"MWHDLT1\0fixture"),
                *explosion_generated,
                ("metadata/runtime-version.txt", b"1.2.3"),
            )
            capable_exe = root / "mw3.exe"
            capable_exe.write_bytes(b"MZ\0--cc-enhanced-explosions\0--cc-blast-sheets\0")
            older_exe = root / "mw3-old.exe"
            older_exe.write_bytes(b"MZ\0--cc-missile-exhaust\0")

            repo = Path(__file__).resolve().parents[2]
            caps = producer._source_capabilities(repo, executable=capable_exe, generated_files=generated)
            self.assertIn(("enhanced-explosions", (1,)), caps)
            # Older binary or incomplete bundle must not declare enhanced-explosions.
            self.assertNotIn(("enhanced-explosions", (1,)),
                             producer._source_capabilities(repo, executable=older_exe, generated_files=generated))
            self.assertNotIn(("enhanced-explosions", (1,)),
                             producer._source_capabilities(repo, executable=capable_exe, generated_files=generated[:-2]))

            # Removing any single source link drops enhanced-explosions.
            fake = root / "fake-source"
            source_files = {
                "runtime/mw3-re/src/frontend/sdl/mw3_main.cpp": (
                    '"--cc-enhanced-explosions"\na.cc_assets.enhanced_explosions_catalog =\n'
                    '"--cc-blast-sheets"\na.cc_assets.blast_sheets =\n'
                ),
                "runtime/mw3-re/src/frontend/core_critical/frame_renderer.cpp": (
                    "config.enhanced_explosions_catalog = assets.enhanced_explosions_catalog;\n"
                    "config.blast_sheets = assets.blast_sheets;\n"
                ),
                "runtime/mw3-re/src/frontend/core_critical/renderer/blast_sheet_images.hpp": (
                    "load_blast_sheet_images(\n"
                ),
                "runtime/mw3-re/src/platform/blast_sheets.h": "kBlastSheets[\n",
            }
            for relative, text in source_files.items():
                path = fake / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")
            self.assertIn(("enhanced-explosions", (1,)),
                          producer._source_capabilities(fake, executable=capable_exe, generated_files=generated))
            for relative, text in source_files.items():
                path = fake / relative
                for marker in text.splitlines():
                    with self.subTest(file=relative, missing=marker):
                        path.write_text(text.replace(marker, ""), encoding="utf-8")
                        self.assertNotIn(("enhanced-explosions", (1,)),
                                         producer._source_capabilities(fake, executable=capable_exe,
                                                                       generated_files=generated))
                        path.write_text(text, encoding="utf-8")

            # Metadata, pins and descriptor include all explosion resources and version pin.
            components = [dict(name="fixture", version="1", source="authored", notices=["LICENSE.txt"])]
            metadata, build_id = producer._metadata([], components, "a" * 40, "fixture", "b" * 64,
                                                    generated_files=generated)
            witness = json.loads(dict(metadata)["metadata/build-observation.json"])
            all_pins = producer._pins([], (*metadata, *generated))
            descriptor = json.loads(producer._descriptor(all_pins, "a" * 40, "fixture", build_id, capabilities=caps))
            self.assertEqual(descriptor["capabilities"]["enhanced-explosions"], [1])
            self.assertEqual(all_pins["metadata/runtime-version.txt"],
                             dict(bytes=5, sha256=hashlib.sha256(b"1.2.3").hexdigest()))
            for relative, data in generated:
                expected_pin = dict(bytes=len(data), sha256=hashlib.sha256(data).hexdigest())
                self.assertEqual(witness["artifacts"][relative], expected_pin)
                self.assertEqual(descriptor["files"][relative], expected_pin)
                self.assertIn(relative, descriptor["dependencies"])

    def test_weather_capabilities_require_parser_renderer_and_executable_support(self):
        import stage_mw3_re_runtime as producer

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            both_exe = root / "mw3-weather.exe"
            both_exe.write_bytes(b"MZ\0--cc-world-rain\0--cc-canopy-drops\0")
            rain_only_exe = root / "mw3-rain-only.exe"
            rain_only_exe.write_bytes(b"MZ\0--cc-world-rain\0")
            canopy_only_exe = root / "mw3-canopy-only.exe"
            canopy_only_exe.write_bytes(b"MZ\0--cc-canopy-drops\0")
            older_exe = root / "mw3-old.exe"
            older_exe.write_bytes(b"MZ\0--cc-missile-exhaust\0")

            repo = Path(__file__).resolve().parents[2]
            # Without an executable, weather capabilities are never declared.
            no_exe_caps = producer._source_capabilities(repo)
            self.assertNotIn(("world-rain", (1,)), no_exe_caps)
            self.assertNotIn(("canopy-drops", (1,)), no_exe_caps)

            # Supported executable against current source declares both v1 capabilities.
            full_caps = producer._source_capabilities(repo, executable=both_exe)
            self.assertIn(("world-rain", (1,)), full_caps)
            self.assertIn(("canopy-drops", (1,)), full_caps)

            # Partial executable support declares only the supported capability.
            rain_caps = producer._source_capabilities(repo, executable=rain_only_exe)
            self.assertIn(("world-rain", (1,)), rain_caps)
            self.assertNotIn(("canopy-drops", (1,)), rain_caps)

            canopy_caps = producer._source_capabilities(repo, executable=canopy_only_exe)
            self.assertNotIn(("world-rain", (1,)), canopy_caps)
            self.assertIn(("canopy-drops", (1,)), canopy_caps)

            old_caps = producer._source_capabilities(repo, executable=older_exe)
            self.assertNotIn(("world-rain", (1,)), old_caps)
            self.assertNotIn(("canopy-drops", (1,)), old_caps)

            # Removing any single parser or renderer marker drops only that capability.
            fake = root / "fake-weather-source"
            source_files = {
                "runtime/mw3-re/src/frontend/sdl/mw3_main.cpp": (
                    '"--cc-world-rain"\n'
                    "a.cc_assets.world_rain =\n"
                    '"--cc-canopy-drops"\n'
                    "a.cc_assets.canopy_drops =\n"
                ),
                "runtime/mw3-re/src/frontend/core_critical/frame_renderer.cpp": (
                    "config.world_rain = assets.world_rain_explicit && assets.world_rain;\n"
                    "config.canopy_drops = config.world_rain && assets.canopy_drops;\n"
                ),
            }
            for relative, text in source_files.items():
                path = fake / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")

            self.assertIn(("world-rain", (1,)),
                          producer._source_capabilities(fake, executable=both_exe))
            self.assertIn(("canopy-drops", (1,)),
                          producer._source_capabilities(fake, executable=both_exe))

            rain_markers = (
                ("runtime/mw3-re/src/frontend/sdl/mw3_main.cpp", '"--cc-world-rain"'),
                ("runtime/mw3-re/src/frontend/sdl/mw3_main.cpp", "a.cc_assets.world_rain ="),
                ("runtime/mw3-re/src/frontend/core_critical/frame_renderer.cpp",
                 "config.world_rain = assets.world_rain_explicit && assets.world_rain;"),
            )
            for relative, marker in rain_markers:
                path = fake / relative
                with self.subTest(capability="world-rain", file=relative, missing=marker):
                    path.write_text(source_files[relative].replace(marker, ""), encoding="utf-8")
                    caps = producer._source_capabilities(fake, executable=both_exe)
                    self.assertNotIn(("world-rain", (1,)), caps)
                    self.assertIn(("canopy-drops", (1,)), caps)
                    path.write_text(source_files[relative], encoding="utf-8")

            canopy_markers = (
                ("runtime/mw3-re/src/frontend/sdl/mw3_main.cpp", '"--cc-canopy-drops"'),
                ("runtime/mw3-re/src/frontend/sdl/mw3_main.cpp", "a.cc_assets.canopy_drops ="),
                ("runtime/mw3-re/src/frontend/core_critical/frame_renderer.cpp",
                 "config.canopy_drops = config.world_rain && assets.canopy_drops;"),
            )
            for relative, marker in canopy_markers:
                path = fake / relative
                with self.subTest(capability="canopy-drops", file=relative, missing=marker):
                    path.write_text(source_files[relative].replace(marker, ""), encoding="utf-8")
                    caps = producer._source_capabilities(fake, executable=both_exe)
                    self.assertIn(("world-rain", (1,)), caps)
                    self.assertNotIn(("canopy-drops", (1,)), caps)
                    path.write_text(source_files[relative], encoding="utf-8")

    def test_vendored_components_match_the_source_tree(self):
        import stage_mw3_re_runtime as producer

        native = Path(__file__).resolve().parents[2] / "runtime/mw3-re"
        with tempfile.TemporaryDirectory() as temporary:
            copy = Path(temporary) / "mw3-re"
            # The libraries kept in this repo are copied from the real tree, so their pinned versions are
            # checked against what is committed.
            for relative in ("third_party/pl_mpeg/README.md", "third_party/enet/LICENSE",
                             "third_party/enet/include/enet/enet.h", "third_party/miniupnpc/LICENSE",
                             "third_party/miniupnpc/VERSION", "third_party/imgui/LICENSE.txt",
                             "third_party/imgui/VERSION.txt", "third_party/rmlui/LICENSE.txt",
                             "third_party/rmlui/Include/RmlUi/Core/Containers/LICENSE.txt",
                             "third_party/rmlui/VERSION.txt"):
                (copy / relative).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(native / relative, copy / relative)
            # The setup kit is a submodule that CI does not check out, so its files are written here with the
            # version lines the staging script pins; a release run checks the real kit.
            kit_files = {
                "LICENSE": "MIT License\n",
                "THIRD-PARTY.md": "| Monocypher 4.0.2 | BSD-2-Clause or CC0 |\n",
                "assets/OFL.txt": "SIL Open Font License\n",
                "third_party/miniz/LICENSE": "MIT License\n",
                "third_party/miniz/README.md": "Copied from miniz tag 3.0.2.\n",
                "third_party/monocypher/LICENCE.md": "BSD-2-Clause or CC0\n",
                "third_party/stb/LICENSE": "MIT or public domain\n",
                "third_party/stb/stb_truetype.h": "// stb_truetype.h - v1.28 - public domain\n",
                "third_party/stb/stb_image.h": "/* stb_image - v2.34 - public domain\n",
            }
            for relative, text in kit_files.items():
                path = copy / "extern/re-kit" / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")

            components = producer._vendored_components(copy)
            names = [name for name, _, _ in components]
            # Everything mw3.exe compiles in from the tree, the setup kit and its libraries included (#766).
            self.assertEqual(names, ["pl_mpeg", "enet", "miniupnpc", "imgui", "rmlui", "re-kit", "miniz",
                                     "monocypher", "stb", "saira-condensed"])
            for name, _, files in components:
                for path in files.values():
                    with self.subTest(component=name, notice=path.name):
                        self.assertTrue(path.is_file())
            # miniz moved into the setup kit with the merge; the old copy must not be what gets staged.
            miniz = dict((name, files) for name, _, files in components)["miniz"]
            self.assertIn("extern/re-kit", miniz["LICENSE"].as_posix())

            # A different stb_truetype than the pinned one is refused.
            header = copy / "extern/re-kit/third_party/stb/stb_truetype.h"
            header.write_text("// stb_truetype.h - v1.29 - public domain\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "Unexpected vendored static component version"):
                producer._vendored_components(copy)

    def test_source_capabilities_for_current_repository(self):
        import stage_mw3_re_runtime as producer

        repo = Path(__file__).resolve().parents[2]
        repo_caps = producer._source_capabilities(repo)
        # This repo reads lancemate rows and wires the photo controller (#781).
        repo_defaults = tuple(
            (name, (1, 2, 3) if name == "input-bindings" else versions)
            for name, versions in producer._DEFAULT_CAPABILITIES)
        # Thor visual muzzle wiring lands across separate renderer and observer PRs; expect v1
        # only once both components' headers are present in the checkout.
        thor_renderer_present = (
            repo / "runtime/mw3-re/src/frontend/core_critical/thor_shot.hpp"
        ).is_file()
        thor_observer_present = (
            repo / "runtime/mw3-re/src/gamez/zweapon/zwep_presentation.h"
        ).is_file()
        expect_thor_visual_muzzle = thor_renderer_present and thor_observer_present
        expected_caps = repo_defaults + (
            ("prepared-mechs", (1,)), ("mesh-payload", (1, 2, 3, 4, 5, 6, 7)),
            ("normal-map", (1, 2, 3)), ("surface-materials", (1,)),
            ("mech-headlights", (2,)), ("environment-resources", (1,)),
            ("c1-height-stream", (1,)), ("hd-movie", (1,)),
            ("mech-normal-maps", (1,)), ("missile-exhaust", (1,)),
            ("performance-monitor", (1,)), ("night-visibility", (1,)),
            ("daytime-lighting", (1,)), ("ui-artwork", (1,)),
        )
        if expect_thor_visual_muzzle:
            expected_caps += (("thor-visual-muzzle", (1,)),)
        # The campaign parser reads the card keys and the report names the capability.
        expected_caps += (("campaign-card-keys", (1,)),)
        # The campaign parser reads next=/branch=/id= and the report names the capability (#1020).
        expected_caps += (("campaign-branches", (1,)),)
        self.assertEqual(repo_caps, expected_caps)

    def test_campaign_card_keys_capability_requires_parser_and_report_text(self):
        import stage_mw3_re_runtime as producer

        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            campaign = source / "runtime/mw3-re/src/mech3/mod_campaign.cpp"
            report = source / "runtime/mw3-re/src/upgrades/mods/content_report.cpp"
            campaign.parent.mkdir(parents=True)
            report.parent.mkdir(parents=True)
            parser_text = ('upgrades::reference::key_is(key, "description")\n'
                           'upgrades::reference::key_is(key, "picture")\n'
                           'upgrades::reference::key_is(key, "author")\n')
            report_text = '{"capabilities", {{"campaign-card-keys", Json::array({1})}}}'
            campaign.write_text(parser_text, encoding="utf-8")
            report.write_text(report_text, encoding="utf-8")
            self.assertIn(("campaign-card-keys", (1,)), producer._source_capabilities(source))
            # Absent when the parser lacks any one of the new keys.
            campaign.write_text(parser_text.replace('key_is(key, "picture")', ""), encoding="utf-8")
            self.assertNotIn(("campaign-card-keys", (1,)), producer._source_capabilities(source))
            campaign.write_text(parser_text, encoding="utf-8")
            # Absent when the content report does not name the capability.
            report.write_text("{}", encoding="utf-8")
            self.assertNotIn(("campaign-card-keys", (1,)), producer._source_capabilities(source))
            report.write_text(report_text, encoding="utf-8")
            # And absent when either file is missing entirely.
            campaign.unlink()
            self.assertNotIn(("campaign-card-keys", (1,)), producer._source_capabilities(source))

    def test_campaign_branches_capability_requires_parser_and_report_text(self):
        import stage_mw3_re_runtime as producer

        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            campaign = source / "runtime/mw3-re/src/mech3/mod_campaign.cpp"
            report = source / "runtime/mw3-re/src/upgrades/mods/content_report.cpp"
            campaign.parent.mkdir(parents=True)
            report.parent.mkdir(parents=True)
            parser_text = ('upgrades::reference::key_is(key, "next")\n'
                           'upgrades::reference::key_is(key, "branch")\n'
                           "take_id(words, &m.id, &why)\n")
            report_text = '{"capabilities", {{"campaign-branches", Json::array({1})}}}'
            campaign.write_text(parser_text, encoding="utf-8")
            report.write_text(report_text, encoding="utf-8")
            self.assertIn(("campaign-branches", (1,)), producer._source_capabilities(source))
            # Absent when the parser lacks any one of the branch markers (#1020).
            for marker in ('key_is(key, "next")', 'key_is(key, "branch")', "take_id(words"):
                with self.subTest(missing=marker):
                    campaign.write_text(parser_text.replace(marker, ""), encoding="utf-8")
                    self.assertNotIn(("campaign-branches", (1,)), producer._source_capabilities(source))
            campaign.write_text(parser_text, encoding="utf-8")
            # Absent when the content report does not name the capability.
            report.write_text("{}", encoding="utf-8")
            self.assertNotIn(("campaign-branches", (1,)), producer._source_capabilities(source))
            report.write_text(report_text, encoding="utf-8")
            # And absent when either file is missing entirely.
            campaign.unlink()
            self.assertNotIn(("campaign-branches", (1,)), producer._source_capabilities(source))

    def test_thor_visual_muzzle_capability_requires_all_six_source_files(self):
        import stage_mw3_re_runtime as producer

        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            files = {
                "runtime/mw3-re/src/frontend/sdl/mw3_main.cpp": (
                    '"--cc-thor-socket"\n'
                    "cc_mw3_re::thor_socket::parse_cli_option(\n"
                ),
                "runtime/mw3-re/src/frontend/core_critical/frame_renderer.cpp": (
                    '#include "thor_shot.hpp"\n'
                    "thor_shot_observer_.emplace(prepared_);\n"
                ),
                "runtime/mw3-re/src/frontend/core_critical/thor_shot.hpp": (
                    "class ThorShotObserver final : public mech3::shot_presentation::Observer\n"
                ),
                "runtime/mw3-re/src/frontend/core_critical/prepared_models.cpp": (
                    "PreparedModels::thor_muzzle(\n"
                    "validate_thor_lod_layout(\n"
                ),
                "runtime/mw3-re/src/gamez/zclass/camera.cpp": (
                    "mech3::shot_presentation::resolve_render_offset(\n"
                ),
                "runtime/mw3-re/src/mech3/weapon.cpp": (
                    "shot_presentation::ScopedFire\n"
                ),
            }
            for relative, text in files.items():
                path = source / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")

            self.assertIn(("thor-visual-muzzle", (1,)), producer._source_capabilities(source))
            for relative, text in files.items():
                path = source / relative
                for marker in text.splitlines():
                    with self.subTest(file=relative, missing=marker):
                        path.write_text(text.replace(marker, ""), encoding="utf-8")
                        self.assertNotIn(("thor-visual-muzzle", (1,)),
                                         producer._source_capabilities(source))
                        path.write_text(text, encoding="utf-8")
                with self.subTest(removed=relative):
                    path.unlink()
                    self.assertNotIn(("thor-visual-muzzle", (1,)),
                                     producer._source_capabilities(source))
                    path.write_text(text, encoding="utf-8")

    def test_headlight_capability_requires_all_three_markers(self):
        import stage_mw3_re_runtime as producer
        from pathlib import Path
        import tempfile

        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            core = source / "runtime/mw3-re/src/frontend/core_critical"
            renderer = core / "renderer"
            renderer.mkdir(parents=True)

            markers = {
                renderer / "headlight_catalog.hpp": br"MWHDLT2\0",
                renderer / "local_light_runtime.inc": b"prepared_.batch_headlight_socket(context, batch, ancestry)",
                core / "prepared_models.cpp": b"PreparedModels::batch_headlight_socket(",
            }

            for path, data in markers.items():
                path.write_bytes(data)

            self.assertIn(("mech-headlights", (2,)), producer._source_capabilities(source))

            for path, data in markers.items():
                with self.subTest(missing=path.name):
                    path.write_bytes(b"")
                    self.assertNotIn(("mech-headlights", (2,)), producer._source_capabilities(source))
                    path.write_bytes(data)

    def test_source_capabilities_omit_input_bindings_for_older_sources(self):
        import stage_mw3_re_runtime as producer

        with tempfile.TemporaryDirectory() as temporary:
            old_source = Path(temporary)
            (old_source / "runtime/mw3-re/src/frontend/sdl").mkdir(parents=True)
            (old_source / "runtime/mw3-re/src/platform").mkdir(parents=True)
            (old_source / "runtime/mw3-re/src/frontend/sdl/mw3_main.cpp").write_text("int main() {}", encoding="utf-8")
            (old_source / "runtime/mw3-re/src/platform/render3d.h").write_text("CC_MW3_HEADLIGHTS_V1\n", encoding="utf-8")
            old_caps = producer._source_capabilities(old_source)
            self.assertEqual(old_caps, (("controller-profile", (1,)),))
            descriptor = json.loads(producer._descriptor(producer._pins([], ()), "a" * 40, "fixture", "build", capabilities=old_caps))
            self.assertEqual(descriptor["capabilities"], {"controller-profile": [1]})
            (old_source / "runtime/mw3-re/src/frontend/sdl/input_bindings.h").write_text("// ok\n", encoding="utf-8")
            self.assertEqual(producer._source_capabilities(old_source), (("controller-profile", (1,)),))
        with tempfile.TemporaryDirectory() as temporary:
            capable_source = Path(temporary)
            (capable_source / "runtime/mw3-re/src/frontend/sdl").mkdir(parents=True)
            (capable_source / "runtime/mw3-re/src/platform").mkdir(parents=True)
            main_source = capable_source / "runtime/mw3-re/src/frontend/sdl/mw3_main.cpp"
            (capable_source / "runtime/mw3-re/src/frontend/sdl/input_bindings.h").write_text("// ok\n", encoding="utf-8")
            (capable_source / "runtime/mw3-re/src/platform/render3d.h").write_text("CC_MW3_HEADLIGHTS_V2\n", encoding="utf-8")
            main_source.write_text("--cc-input\n", encoding="utf-8")
            # Header, CLI token and V2 magic without the SdlInput startup call stay controller-only.
            self.assertEqual(producer._source_capabilities(capable_source), (("controller-profile", (1,)),))
            main_source.write_text("--cc-input\ninput.set_input_bindings(a.input_bindings, &count);\n", encoding="utf-8")
            self.assertEqual(producer._source_capabilities(capable_source), (("controller-profile", (1,)), ("input-bindings", (1,))))
            # VSync requires both CLI parser assignment in main and bridge wiring in frame_renderer.cpp.
            main_source.write_text("--cc-input\ninput.set_input_bindings(a.input_bindings, &count);\n--cc-vsync\n", encoding="utf-8")
            self.assertEqual(producer._source_capabilities(capable_source), (("controller-profile", (1,)), ("input-bindings", (1,))))
            main_source.write_text("--cc-input\ninput.set_input_bindings(a.input_bindings, &count);\n--cc-vsync\na.cc_assets.vsync =\n", encoding="utf-8")
            self.assertEqual(producer._source_capabilities(capable_source), (("controller-profile", (1,)), ("input-bindings", (1,))))
            core_critical = capable_source / "runtime/mw3-re/src/frontend/core_critical"
            core_critical.mkdir(parents=True)
            (core_critical / "frame_renderer.cpp").write_text("config.vsync = assets.vsync;\n", encoding="utf-8")
            self.assertEqual(producer._source_capabilities(capable_source), producer._DEFAULT_CAPABILITIES)
            # HD movies need the option, its parser assignment and the decoder source.
            main_source.write_text(main_source.read_text(encoding="utf-8") + "--hd-movie\na.hd_movies[name] =\n",
                                   encoding="utf-8")
            self.assertEqual(producer._source_capabilities(capable_source), producer._DEFAULT_CAPABILITIES)
            (capable_source / "runtime/mw3-re/src/mech3").mkdir(parents=True)
            (capable_source / "runtime/mw3-re/src/mech3/hd_movie_mf.cpp").write_text("// decoder\n", encoding="utf-8")
            self.assertEqual(producer._source_capabilities(capable_source),
                             producer._DEFAULT_CAPABILITIES + (("hd-movie", (1,)),))
            # Input bindings v2 needs both the lancemate row parser and the SDL host's key read.
            sdl = capable_source / "runtime/mw3-re/src/frontend/sdl"
            (sdl / "input_bindings.h").write_text("void read_lancemate_binding(\n", encoding="utf-8")
            self.assertIn(("input-bindings", (1,)), producer._source_capabilities(capable_source))
            (sdl / "sdl_input.cpp").write_text("evaluate_lancemate_keys(\n", encoding="utf-8")
            self.assertIn(("input-bindings", (1, 2)), producer._source_capabilities(capable_source))
            # Mech normal maps need the option, its parser assignment and the prepared-draw flag (#771).
            main_source.write_text(main_source.read_text(encoding="utf-8")
                                   + "--cc-mech-normals\na.cc_assets.mech_normals =\n", encoding="utf-8")
            self.assertNotIn(("mech-normal-maps", (1,)), producer._source_capabilities(capable_source))
            (core_critical / "renderer").mkdir()
            (core_critical / "renderer/vk_scene.hpp").write_text("bool prepared_model{};\n", encoding="utf-8")
            self.assertIn(("mech-normal-maps", (1,)), producer._source_capabilities(capable_source))
            # Missile exhaust needs the option, its parser assignment and the renderer config copy (#895).
            main_source.write_text(main_source.read_text(encoding="utf-8")
                                   + "--cc-missile-exhaust\na.cc_assets.missile_exhaust =\n", encoding="utf-8")
            self.assertNotIn(("missile-exhaust", (1,)), producer._source_capabilities(capable_source))
            renderer = core_critical / "frame_renderer.cpp"
            renderer.write_text(renderer.read_text(encoding="utf-8")
                                + "config.missile_exhaust = true;\n", encoding="utf-8")
            self.assertIn(("missile-exhaust", (1,)), producer._source_capabilities(capable_source))
            # The performance monitor also needs the drawing step in the renderer (#1262).
            main_source.write_text(main_source.read_text(encoding="utf-8")
                                   + "--cc-performance-monitor\na.cc_assets.performance_monitor =\n",
                                   encoding="utf-8")
            renderer.write_text(renderer.read_text(encoding="utf-8")
                                + "config.performance_monitor = true;\n", encoding="utf-8")
            self.assertNotIn(("performance-monitor", (1,)), producer._source_capabilities(capable_source))
            scene = core_critical / "renderer/vk_scene.hpp"
            scene.write_text(scene.read_text(encoding="utf-8")
                             + "draw_performance_monitor(swap_target);\n", encoding="utf-8")
            self.assertIn(("performance-monitor", (1,)), producer._source_capabilities(capable_source))
            # Night Visibility likewise needs the option, the renderer copy and the pass (#1283).
            main_source.write_text(main_source.read_text(encoding="utf-8")
                                   + "--cc-night-visibility\na.cc_assets.night_visibility =\n",
                                   encoding="utf-8")
            renderer.write_text(renderer.read_text(encoding="utf-8")
                                + "config.night_visibility_gain = 1;\n", encoding="utf-8")
            self.assertNotIn(("night-visibility", (1,)), producer._source_capabilities(capable_source))
            scene.write_text(scene.read_text(encoding="utf-8")
                             + "apply_night_visibility();\n", encoding="utf-8")
            self.assertIn(("night-visibility", (1,)), producer._source_capabilities(capable_source))
            # Daytime Lighting needs the option, the renderer copy and its use (#1287).
            main_source.write_text(main_source.read_text(encoding="utf-8")
                                   + "--cc-daytime-lighting\na.cc_assets.daytime_lighting =\n",
                                   encoding="utf-8")
            renderer.write_text(renderer.read_text(encoding="utf-8")
                                + "config.daytime_lighting = 1;\n", encoding="utf-8")
            self.assertNotIn(("daytime-lighting", (1,)), producer._source_capabilities(capable_source))
            renderer.write_text(renderer.read_text(encoding="utf-8")
                                + "bridge_config_.daytime_lighting\n", encoding="utf-8")
            self.assertIn(("daytime-lighting", (1,)), producer._source_capabilities(capable_source))

    def test_fidelityfx_files_must_be_the_reviewed_ones(self):
        import fidelityfx_files

        with tempfile.TemporaryDirectory() as temporary:
            source, sdk = Path(temporary) / "source", Path(temporary) / "sdk"
            names = (*fidelityfx_files.DLL_SOURCES, fidelityfx_files.NOTICE_SOURCE)
            pins = {}
            for name in names:
                (sdk / name).parent.mkdir(parents=True, exist_ok=True)
                (sdk / name).write_bytes(name.encode())
                pins[name] = hashlib.sha256(name.encode()).hexdigest()
            pin_file = source / fidelityfx_files.PIN_FILE
            pin_file.parent.mkdir(parents=True)
            pin_file.write_text(json.dumps({"sdk_version": "1.2.3", "sdk_files": pins}),
                                encoding="utf-8")
            version, files = fidelityfx_files.checked_sdk(source, sdk)
            self.assertEqual((version, set(files)), ("1.2.3", set(names)))
            staged = fidelityfx_files.staged_dlls(files)
            self.assertEqual({name for name, _ in staged}, fidelityfx_files.STAGED_DLLS)
            self.assertTrue(fidelityfx_files.has_complete_bundle(staged))
            self.assertFalse(fidelityfx_files.has_complete_bundle(staged[:1]))
            (sdk / names[0]).write_bytes(b"another version")
            with self.assertRaisesRegex(ValueError, "not the reviewed version"):
                fidelityfx_files.checked_sdk(source, sdk)

    def test_game_and_recipe_pin_the_same_fidelityfx_dlls(self):
        import fidelityfx_files

        repository = Path(__file__).resolve().parents[2]
        pins = json.loads((repository / fidelityfx_files.PIN_FILE).read_text(encoding="utf-8"))
        upscaler = (repository / "runtime/mw3-re/src/frontend/core_critical/renderer"
                    / "fsr_upscaler.cpp").read_text(encoding="utf-8")
        for name in fidelityfx_files.DLL_SOURCES:
            self.assertIn(pins["sdk_files"][name], upscaler)

    def test_fsr_capability_needs_the_option_the_sdk_build_and_the_dlls(self):
        import fidelityfx_files
        import stage_mw3_re_runtime as producer

        capability = ("fsr-upscaling", (1,))
        dlls = tuple((name, b"dll") for name in fidelityfx_files.STAGED_DLLS)
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            frontend = source / "runtime/mw3-re/src/frontend"
            files = {
                frontend / "sdl/mw3_main.cpp": '"--cc-upscaler"\na.cc_assets.upscaler = value;\n',
                frontend / "core_critical/frame_renderer.cpp":
                    "configure_upscaler(config, assets);\n",
                source / "mw3.exe": "--cc-upscaler amd_fidelityfx_upscaler_vk.dll",
            }
            for path, text in files.items():
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")

            def declared(generated_files=dlls):
                return capability in producer._source_capabilities(
                    source, executable=source / "mw3.exe", generated_files=generated_files)

            self.assertTrue(declared())
            self.assertFalse(declared(dlls[:1]))
            for path, text in files.items():
                with self.subTest(missing=path.name):
                    path.write_text("", encoding="utf-8")
                    self.assertFalse(declared())
                    path.write_text(text, encoding="utf-8")
            # An executable built without AMD's SDK parses the option but cannot run FSR.
            (source / "mw3.exe").write_text("--cc-upscaler", encoding="utf-8")
            self.assertFalse(declared())

    def test_ui_artwork_capability_requires_every_hud_and_menu_link(self):
        import stage_mw3_re_runtime as producer

        # Ours (#936): "ui-artwork" v1 covers HUD sprite packs and menu background packs, so each
        # parse and load link of both must be present; removing any single one drops it.
        files = {
            "frontend/sdl/mw3_main.cpp": 'else if (s == "--cc-hud-artwork")\n'
                                         "a.hud.artwork.emplace_back(argv[++i]);\n"
                                         'else if (s == "--cc-menu-background")\n'
                                         "a.hud.menu_background = argv[++i];\n",
            "frontend/sdl/gpu_hud.cpp": "for (const auto& directory : options.artwork) {\n",
            "frontend/sdl/sdl_platform.cpp":
                "platform::load_menu_background(options.menu_background));\n",
        }
        markers = {
            "frontend/sdl/mw3_main.cpp": ['"--cc-hud-artwork"', "a.hud.artwork.emplace_back(",
                                          '"--cc-menu-background"', "a.hud.menu_background ="],
            "frontend/sdl/gpu_hud.cpp": ["for (const auto& directory : options.artwork)"],
            "frontend/sdl/sdl_platform.cpp":
                ["platform::load_menu_background(options.menu_background)"],
        }
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            runtime = root / "runtime/mw3-re/src"
            for name, text in files.items():
                path = runtime / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")
            self.assertIn(("ui-artwork", (1,)), producer._source_capabilities(root))
            for name, names_markers in markers.items():
                path = runtime / name
                for marker in names_markers:
                    with self.subTest(file=name, missing=marker):
                        path.write_text(files[name].replace(marker, ""), encoding="utf-8")
                        self.assertNotIn(("ui-artwork", (1,)), producer._source_capabilities(root))
                        path.write_text(files[name], encoding="utf-8")

    def test_photo_capability_requires_parser_and_live_controller_wiring(self):
        import stage_mw3_re_runtime as producer

        # Ours (#781): each missing integration link keeps the staged runtime at v2.
        files = {
            "frontend/sdl/input_bindings.h": 'if (kind == "HOTKEY")\nvoid read_photo_hotkey(\nvoid read_lancemate_binding(\n',
            "frontend/sdl/sdl_input.h": "photo_hotkeys() const\n",
            "frontend/sdl/sdl_input.cpp": "evaluate_lancemate_keys(\ninput_config_.photo_hotkeys()\n",
            "frontend/sdl/photo_mode_view.cpp": "input_.photo_hotkeys()\nPhotoModeView::pre_present()\n",
            "frontend/sdl/mw3_main.cpp": "--cc-input\ninput.set_input_bindings(\nstd::make_unique<sdlfe::PhotoModeView>\n"
                "return photo_view->handle(event);\nphoto_view->update();\nphoto_view->pre_present();\n",
            "platform/render3d.h": "CC_MW3_HEADLIGHTS_V2\n",
        }
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            runtime = root / "runtime/mw3-re"
            for name, text in files.items():
                path = runtime / "src" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")
            cmake = runtime / "CMakeLists.txt"
            cmake.write_text("src/frontend/sdl/photo_mode_view.cpp\n", encoding="utf-8")
            self.assertIn(("input-bindings", (1, 2, 3)), producer._source_capabilities(root))
            for name, text in files.items():
                path = runtime / "src" / name
                for marker in text.splitlines():
                    with self.subTest(file=name, missing=marker):
                        path.write_text(text.replace(marker, ""), encoding="utf-8")
                        self.assertNotIn(("input-bindings", (1, 2, 3)), producer._source_capabilities(root))
                        path.write_text(text, encoding="utf-8")
            cmake.write_text("", encoding="utf-8")
            self.assertIn(("input-bindings", (1, 2)), producer._source_capabilities(root))
            # Parser-only photo additions never advertise a working controller.
            (runtime / "src/frontend/sdl/photo_mode_view.cpp").unlink()
            self.assertIn(("input-bindings", (1, 2)), producer._source_capabilities(root))

    def test_sdl3_sound_recipe_pins_version_and_enables_selected_sdk(self):
        import stage_mw3_re_runtime as producer

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package = root / "sdl3-sound" / "cmake"
            package.mkdir(parents=True)
            version_file = package / "SDL3_soundConfigVersion.cmake"
            version_file.write_text('set(PACKAGE_VERSION "3.2.0")\n', encoding="utf-8")
            self.assertEqual(producer._distribution_version(package, "SDL3_sound"), "3.2.0")
            version_file.write_text('set(PACKAGE_VERSION "3.2.1")\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "pinned 3.2.0"):
                producer._distribution_version(package, "SDL3_sound")

            options = producer._native_cmake_options({
                "sdl3": root / "sdl3" / "cmake", "sdl3_ttf": root / "sdl3-ttf" / "cmake",
                "sdl3_sound": root / "sdl3-sound" / "cmake", "vulkan_headers": root / "vulkan",
                "glslang": root / "glslangValidator.exe", "dxc": root / "dxc.exe",
                "archive_prefix": root / "archive", "archive_lib": root / "archive.lib",
                "zlib_lib": root / "zlib.lib", "lzma_lib": root / "lzma.lib", "freetype": root / "freetype",
                "fidelityfx_sdk": root / "fidelityfx"})
            # Like SDL3 and SDL3_ttf, --sdl3-sound names the package's cmake directory.
            self.assertEqual(options["SDL3_sound_DIR"], root / "sdl3-sound" / "cmake")
            # --freetype is a static FreeType install prefix: mw3 links it through RmlUi.
            self.assertEqual(options["Freetype_ROOT"], root / "freetype")
            self.assertEqual(options["CMAKE_DISABLE_FIND_PACKAGE_SDL3_sound"], "FALSE")
            # Without AMD's SDK the packaged game would be built without FSR (#869).
            self.assertEqual(options["MW3_FIDELITYFX_SDK_DIR"], root / "fidelityfx")

    def test_staged_coordinator_prepares_without_the_development_checkout(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            fixture = root / 'authored-inputs'
            fixture.mkdir()
            host_file = fixture / 'host.bin'
            host_file.write_bytes(b'authored host fixture; never executed')
            snapshot = fixture / 'snapshot.json'
            snapshot.write_text('{}', encoding='utf-8')
            entry = fixture / 'reports/m4-crt-fdiv-entry-prefix/preparation-r2/candidate-O2.obj'
            entry.parent.mkdir(parents=True)
            entry.write_bytes(b'authored entry fixture; never executed')
            (fixture / 'decoder.bin').write_bytes(b'authored decoder fixture; never executed')
            music = fixture / 'local/remaster/music.json'
            music.parent.mkdir(parents=True)
            music.write_text(json.dumps({'decoder': 'decoder.bin'}), encoding='utf-8')
            profile = fixture / 'profile.json'
            native = dict(executable=str(host_file),
                          executable_sha256=hashlib.sha256(host_file.read_bytes()).hexdigest(),
                          source_snapshot=str(snapshot), original_support_versions=[1],
                          content_capabilities={'environment-resources': [1]},
                          runtime_environment={'MW34_SEED': 'host', 'MW34_STARTUP': 'loader'})
            profile.write_text(json.dumps(dict(native=native, graphics={})), encoding='utf-8')
            python_home = fixture / 'empty-python-home'
            python_home.mkdir()
            staged = root / 'initial-runtime'
            with patch.object(stage_native_runtime, 'ROOT', fixture):
                stage_native_runtime.stage(profile, staged, python_home)
            refreshed = root / 'updated-runtime'
            refresh_content_runtime.stage(staged, refreshed, 'fixture-update')
            pack = environment_fixtures.EnvironmentPackTests().fixture(root / 'pack', world_format='BWSNR3')
            # -I excludes PYTHONPATH and the current checkout. Only the packaged
            # coordinator can supply producers/imports, including the codec.
            script = '''
import json, sys
from pathlib import Path
coordinator = Path(sys.argv[1]).resolve()
sys.path.insert(0, str(coordinator))
from startup_cache import environment_resources
from prepared_environment_packs import select
from owned_emission import pack, read
bindings = [dict(owner='torso', material='Glass', width=1, height=1, hash=77,
                 bounds=((-1,1),(-1,1),(-1,1)))]
records = [dict(id='eyes', batch=0, strength=.35, regions=[(0,0,1,1)], anchors=[])]
assert read(pack(12, bindings, records), 12, bindings)[0]['id'] == 'eyes'
host = dict(content_capabilities={'environment-resources': [1]},
            executable_sha256='a' * 64, runtime_environment={})
for index, chosen in enumerate(({}, select([sys.argv[2]], host))):
    cache = Path(sys.argv[3]) / str(index)
    first = environment_resources(chosen, host, cache)
    assert environment_resources(chosen, host, cache) == first
    if chosen:
        assert Path(first['MW34_REMASTER_BANKS']).is_file()
for name, module in tuple(sys.modules.items()):
    if name in ('startup_cache', 'normal_materials', 'normal_codec', 'owned_emission'):
        assert Path(module.__file__).resolve().parent == coordinator
'''
            for runtime in (staged, refreshed):
                with self.subTest(runtime=runtime.name):
                    result = subprocess.run(
                        [sys.executable, '-I', '-B', '-c', script,
                         str(runtime / 'coordinator'), str(pack), str(root / runtime.name / 'cache')],
                        cwd=root, capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_no_optional_assets_leaves_native_original_archive_reader_enabled(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bindings = native_assets.prepare(root, [], output=root / "cache",
                                             allow_original_banks=True, use_development_banks=False)
            self.assertNotIn("MW34_REMASTER_BANKS", bindings)

    def test_empty_environment_selection_never_binds_invalid_zero_entry_index(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "environment"
            bindings = prepared_environment_packs.prepare({}, {"runtime_environment": {}}, output)
            self.assertNotIn("MW34_REMASTER_BANKS", bindings)
            self.assertFalse((output / "texture-banks.bin").exists())


class NativePathArgumentTests(unittest.TestCase):
    def test_rooted_volume_guid_when_pathlib_does_not_recognize_it(self):
        import stage_mw3_re_runtime as producer

        volume = r"\\?\Volume{01234567-89ab-cdef-0123-456789abcdef}"
        valid = (volume + "\\", volume + r"\payload", volume.upper() + r"\new\payload")
        invalid = (
            volume, volume + "payload", volume + "/payload",
            volume.replace("89ab", "89ag") + "\\",
            volume.replace("01234567-", "0123456-") + "\\",
            volume.replace("Volume{", "Volume") + "\\",
            volume[1:] + "\\", r"\payload", r"C:payload", "payload", "", None, 7,
            *(volume + "\\payload" + character for character in '\0\r\n;"'),
        )
        downstream = object()
        # Simulate the older pathlib lexical result without filesystem access.
        # Real Windows alias/overlap tests still exercise the physical checks.
        with patch.object(producer.Path, "is_absolute", return_value=False), \
             patch.object(producer, "_unlinked", return_value=downstream) as unlinked:
            for value in valid:
                with self.subTest(valid=value):
                    unlinked.reset_mock()
                    self.assertIs(producer._path_argument(value), downstream)
                    unlinked.assert_called_once_with(value)
            for value in invalid:
                with self.subTest(invalid=value):
                    unlinked.reset_mock()
                    with self.assertRaisesRegex(ValueError, "explicit absolute single paths"):
                        producer._path_argument(value)
                    unlinked.assert_not_called()


def volume_guid_alias(path):
    """Resolve the actual test drive's alternate spelling without creating a mount or link."""
    import ctypes
    from ctypes import wintypes
    path = Path(path).absolute()
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetVolumeNameForVolumeMountPointW.argtypes = (wintypes.LPCWSTR, wintypes.LPWSTR, wintypes.DWORD)
    kernel.GetVolumeNameForVolumeMountPointW.restype = wintypes.BOOL
    volume = ctypes.create_unicode_buffer(32768)
    if not kernel.GetVolumeNameForVolumeMountPointW(path.anchor, volume, len(volume)):
        raise OSError(ctypes.get_last_error(), "Cannot resolve the required volume-GUID test alias")
    return Path(volume.value) / path.relative_to(path.anchor)


def native_stage_tests(inputs):
    """Explicit Windows-only authored PE qualification; never substitutes for a native build."""
    import stage_mw3_re_runtime as producer

    class NativeStageTests(unittest.TestCase):
        def setUp(self):
            self.temporary = tempfile.TemporaryDirectory(prefix="mw34-native-stage-")
            self.addCleanup(self.temporary.cleanup)
            self.root = Path(self.temporary.name)
            self.release = self.root / "Release"
            self.release.mkdir()
            self.executable = self.release / "mw34_native_stage_fixture.exe"
            self.library = self.release / "mw34_normal_hash.dll"
            shutil.copyfile(inputs.native_stage_fixture_exe, self.executable)
            shutil.copyfile(inputs.native_stage_fixture_dll, self.library)
            self.notice = self.root / "LICENSE.txt"
            self.notice.write_text("Authored fixture notice; not a native-game distribution.\n",
                                   encoding="utf-8")
            self.output = self.root / "payload"
            self.environment = {
                key: os.environ[key] for key in ("SystemRoot", "WINDIR", "TEMP", "TMP")
                if key in os.environ
            }
            self.environment["PATH"] = str(Path(os.environ["SystemRoot"]) / "System32")
            self.environment["NoDefaultCurrentDirectoryInExePath"] = "1"
            self.components = [dict(name="authored-stage-fixture", version="1",
                                    source="project-authored-test", notices=["LICENSE.txt"])]

        def inventory(self, **changes):
            arguments = dict(executable=self.executable, release_roots=[self.release],
                             crt_root=Path(inputs.crt_root), dumpbin=Path(inputs.dumpbin),
                             notices={"LICENSE.txt": self.notice}, components=self.components,
                             source_commit="a" * 40, builder="authored-stage-fixture",
                             environment=self.environment)
            arguments.update(changes)
            return producer.make_inventory(**arguments)

        def assertIncomplete(self):
            self.assertFalse((self.output / "runtime.json").exists())
            self.assertTrue((self.output / ".incomplete").is_file())

        def test_real_pe_closure_and_production_planning(self):
            before = {path: producer.file_hash(path) for path in (self.executable, self.library, self.notice)}
            inventory = self.inventory()
            producer.stage_inventory(inventory, self.output)
            descriptor = json.loads((self.output / "runtime.json").read_text(encoding="utf-8"))
            self.assertEqual(descriptor["roles"], dict(executable="bin/mw3.exe", profile="profile.json"))
            self.assertEqual(descriptor["capabilities"], {"controller-profile": [1], "input-bindings": [1], "vsync": [1]})
            self.assertIn("bin/mw34_normal_hash.dll", descriptor["dependencies"])
            self.assertTrue(any(name.lower().startswith("bin/vcruntime") for name in descriptor["files"]))
            physical = {path.relative_to(self.output).as_posix() for path in self.output.rglob("*") if path.is_file()}
            self.assertEqual(physical, set(descriptor["files"]) | {"runtime.json"})
            self.assertEqual(set(descriptor["files"]), set(descriptor["roles"].values()) | set(descriptor["dependencies"]))
            for name, pin in descriptor["files"].items():
                member = self.output / name
                self.assertEqual(member.stat().st_size, pin["bytes"])
                self.assertEqual(producer.file_hash(member), pin["sha256"])
            witness = json.loads((self.output / "metadata/build-observation.json").read_text(encoding="utf-8"))
            self.assertEqual(witness["kind"], "local-build-staging-observation-v1")
            self.assertEqual(witness["assurance"], "observational-only-not-authenticated")
            self.assertEqual(witness["builder"], "authored-stage-fixture")
            self.assertNotIn("runtime.json", witness["artifacts"])
            self.assertNotIn("metadata/build-observation.json", witness["artifacts"])
            self.assertEqual(witness["external_prerequisites"], ["Windows x64", "Vulkan loader and driver"])
            game, data = self.root / "original game", self.root / "user data"
            command = [inputs.stage_plan_tool, "--mw3-re-stage-plan", str(self.output),
                       str(game), str(data), "fixture-a"]
            result = subprocess.run(command, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            planned = json.loads(result.stdout)
            expected_write = str(data / "mw3-re/profiles/fixture-a")
            self.assertEqual(planned, dict(ok=True, working_directory=str(self.output / "bin"),
                argv=[str(self.output / "bin/mw3.exe"), "--install", str(game), "--write-dir", expected_write,
                      "--cc-vulkan-wsi", "--window", "1280x720", "--windowed", "--cc-aa", "fxaa",
                      "--cc-af", "16", "--cc-render-thread", "1", "--cc-lighting", "off",
                      "--cc-vsync", "0"],
                skipped_features=[{
                    "feature": "Indeo movies",
                    "reason": "No original Ir50_32.dll passed the launcher's identity check; movie playback will use the existing imported-file fallback.",
                }], environment={"MW3_DISK_CACHE": "1"}))
            profile_path = self.output / "profile.json"
            profile = json.loads(profile_path.read_text(encoding="utf-8"))
            profile["options"]["aa"] = "8"
            profile_path.write_text(json.dumps(profile), encoding="utf-8")
            descriptor["files"]["profile.json"] = dict(bytes=profile_path.stat().st_size,
                                                       sha256=producer.file_hash(profile_path))
            (self.output / "runtime.json").write_text(json.dumps(descriptor), encoding="utf-8")
            blocked = subprocess.run(command, capture_output=True, text=True, timeout=30)
            self.assertEqual(blocked.returncode, 0, blocked.stdout + blocked.stderr)
            blocked_plan = json.loads(blocked.stdout)
            self.assertFalse(blocked_plan["ok"])
            self.assertNotIn("argv", blocked_plan)
            self.assertTrue(blocked_plan["reasons"])
            self.assertEqual(json.loads(profile_path.read_text())["options"]["aa"], "8")
            self.assertFalse(game.exists())
            self.assertFalse(data.exists())
            self.assertEqual(before, {path: producer.file_hash(path) for path in before})

        def test_missing_application_dll(self):
            self.library.unlink()
            with self.assertRaisesRegex(ValueError, "Missing application dependency"):
                self.inventory()
            self.assertFalse(self.output.exists())

        def test_missing_app_local_crt(self):
            empty = self.root / "empty-crt"
            empty.mkdir()
            with self.assertRaisesRegex(ValueError, "Missing app-local CRT"):
                self.inventory(crt_root=empty)

        def test_ambiguous_application_dll(self):
            other = self.root / "other-release"
            other.mkdir()
            shutil.copyfile(self.library, other / self.library.name)
            with self.assertRaisesRegex(ValueError, "Ambiguous application dependency"):
                self.inventory(release_roots=[self.release, other])

        def test_selected_dll_precedes_real_system32_collision(self):
            # A compiled authored DLL receives an OS basename only in this non-executing fixture.
            collision = self.release / "KERNEL32.dll"
            self.assertTrue((producer._system32() / collision.name).is_file())
            shutil.copyfile(self.library, collision)
            with patch.object(producer, "_inspect", wraps=producer._inspect) as inspected:
                inventory = self.inventory()
            members = {member.relative: member for member in inventory.members}
            self.assertIn("bin/KERNEL32.dll", members)
            self.assertIn(collision, [call.args[0] for call in inspected.call_args_list])
            self.assertEqual(members["bin/KERNEL32.dll"].sha256, producer.file_hash(collision))
            self.assertIn("bin/vcruntime140.dll", {name.lower() for name in members})
            producer.stage_inventory(inventory, self.output)
            self.assertEqual(producer.file_hash(self.output / "bin/KERNEL32.dll"), producer.file_hash(collision))
            other = self.root / "other-release"
            other.mkdir()
            shutil.copyfile(collision, other / collision.name)
            with self.assertRaisesRegex(ValueError, "Ambiguous application dependency"):
                self.inventory(release_roots=[self.release, other])

        def test_inspection_output_is_capped_while_child_runs(self):
            pid_path = self.root / "inspection-child.pid"
            completed = self.root / "inspection-output-completed"
            script = (
                "import os,sys,time; from pathlib import Path; "
                "Path(sys.argv[1]).write_text(str(os.getpid())); "
                "[(os.write(1,b'x'*8192),os.write(2,b'y'*8192)) for _ in range(1024)]; "
                "Path(sys.argv[2]).write_text('captured all 16MiB'); time.sleep(.1)"
            )
            before = time.monotonic()
            with self.assertRaisesRegex(ValueError, "Excessive dependency inspection output"):
                producer._capture_inspection([sys.executable, "-I", "-c", script, str(pid_path), str(completed)],
                                             self.environment, self.root)
            self.assertLess(time.monotonic() - before, 5)
            self.assertTrue(pid_path.is_file())
            self.assertFalse(completed.exists(), "Output was only capped after the child completed.")
            process_id = int(pid_path.read_text())
            # OpenProcess with SYNCHRONIZE: a returned handle must already be signaled.
            import ctypes
            kernel = ctypes.WinDLL("kernel32", use_last_error=True)
            kernel.OpenProcess.restype = ctypes.c_void_p
            handle = kernel.OpenProcess(0x00100000, False, process_id)
            if handle:
                try:
                    kernel.WaitForSingleObject.argtypes = (ctypes.c_void_p, ctypes.c_uint32)
                    self.assertEqual(kernel.WaitForSingleObject(handle, 0), 0)
                finally:
                    kernel.CloseHandle.argtypes = (ctypes.c_void_p,)
                    kernel.CloseHandle(handle)
            else:
                self.assertEqual(ctypes.get_last_error(), 87, "Cannot establish inspection-child exit.")

        def test_inspection_timeout_reaps_child(self):
            before = time.monotonic()
            with self.assertRaisesRegex(ValueError, "inspection timed out"):
                producer._capture_inspection([sys.executable, "-I", "-c", "import time; time.sleep(10)"],
                                             self.environment, self.root, timeout=.1)
            self.assertLess(time.monotonic() - before, 3)

        def test_api_and_ext_sets_are_recognized_inspection_names(self):
            text = ("Dump of file authored.exe\nFile Type: EXECUTABLE IMAGE\n"
                    "Image has the following dependencies:\n"
                    "api-ms-win-crt-runtime-l1-1-0.dll\next-ms-win-authored-l1-1-0.dll\nSummary\n")
            self.assertEqual(producer._parse_dependents(text),
                             ["api-ms-win-crt-runtime-l1-1-0.dll", "ext-ms-win-authored-l1-1-0.dll"])

        def test_required_notice_and_unsafe_member_names(self):
            self.notice.unlink()
            with self.assertRaises((ValueError, OSError)):
                self.inventory()
            self.notice.write_text("authored notice", encoding="utf-8")
            for name in ("../escape", "bin/CON.txt", "bin/file.", "bin//file", "bin\\file",
                         "runtime.json", "PROFILE.json", "profile.json"):
                with self.subTest(name=name), self.assertRaises(ValueError):
                    self.inventory(notices={"LICENSE.txt": self.notice, name: self.notice},
                                   components=[dict(self.components[0], notices=["LICENSE.txt", name])])
            valid = "licenses/fixture/LICENSE.txt"
            self.inventory(notices={"LICENSE.txt": self.notice, valid: self.notice},
                           components=[dict(self.components[0], notices=["LICENSE.txt", valid])])
            for first, second in (("licenses/same.txt", "licenses/SAME.txt"),
                                  ("licenses/file", "licenses/file/child")):
                with self.subTest(paths=(first, second)), self.assertRaisesRegex(ValueError, "alias"):
                    self.inventory(notices={"LICENSE.txt": self.notice, first: self.notice, second: self.notice},
                                   components=[dict(self.components[0], notices=["LICENSE.txt", first, second])])

        def test_existing_and_overlapping_destinations(self):
            inventory = self.inventory()
            self.output.mkdir()
            with self.assertRaisesRegex(ValueError, "already exists"):
                producer.stage_inventory(inventory, self.output)
            for output in (self.release / "payload", self.root):
                with self.subTest(output=output), self.assertRaises(ValueError):
                    producer.stage_inventory(inventory, output)

        def test_volume_alias_staging_overlap_precedes_any_mutation(self):
            from dataclasses import replace
            inventory = self.inventory()
            before = {path.relative_to(self.root).as_posix(): producer.file_hash(path)
                      for path in self.root.rglob("*") if path.is_file()}
            original_paths = {path.relative_to(self.root).as_posix() for path in self.root.rglob("*")}
            alias = volume_guid_alias(self.release)
            self.assertTrue(alias.is_dir())
            cases = ((inventory, alias / "missing-parent/payload"),
                     (replace(inventory, input_roots=(alias, Path(inputs.crt_root))),
                      self.release / "another-missing-parent/payload"))
            for candidate, output in cases:
                with self.subTest(output=output), self.assertRaisesRegex(ValueError, "overlaps"):
                    producer.stage_inventory(candidate, output)
                self.assertFalse(output.exists())
                self.assertEqual(original_paths, {path.relative_to(self.root).as_posix() for path in self.root.rglob("*")})
                self.assertEqual(before, {path.relative_to(self.root).as_posix(): producer.file_hash(path)
                                         for path in self.root.rglob("*") if path.is_file()})
            hardlink = self.root / "same-file-hardlink.dll"
            os.link(self.library, hardlink)
            self.assertTrue(producer._paths_overlap(self.library, hardlink))
            producer.stage_inventory(inventory, self.output)
            self.assertTrue((self.output / "runtime.json").is_file())

        def test_volume_root_stops_legacy_namespace_parent_traversal(self):
            alias = volume_guid_alias(self.release)
            volume_root = volume_guid_alias(Path(self.release.anchor))
            namespace = Path("\\\\?\\")
            valid_parents = tuple(parent for parent in alias.parents if parent != namespace)
            legacy_parents = (*valid_parents, namespace)
            observed = []
            original = os.stat
            def checked_stat(path, *args, **kwargs):
                observed.append(os.fspath(path))
                if Path(path) == namespace:
                    raise OSError(123, "Authored invalid namespace-only ancestor")
                return original(path, *args, **kwargs)
            # Python 3.11 includes the invalid namespace-only parent above the real volume root.
            with patch.object(Path, "parents", new_callable=PropertyMock, return_value=legacy_parents), \
                 patch.object(os, "stat", new=checked_stat), \
                 patch.object(os, "lstat", new=lambda path: checked_stat(path, follow_symlinks=False)):
                self.assertEqual(producer._unlinked(alias), alias)
            root_directory = str(volume_root).rstrip("\\") + "\\"
            self.assertEqual(observed, [str(alias), *map(str, valid_parents[:-1]), root_directory])
            self.assertNotIn(str(namespace), observed)

        def test_inventory_budget_precedes_source_hashing(self):
            with patch.object(producer, "MAX_CLOSURE_BYTES", 1), \
                 patch.object(producer, "file_hash", side_effect=AssertionError("premature hash")):
                with self.assertRaisesRegex(ValueError, "budget"):
                    self.inventory()
            self.assertFalse(self.output.exists())

        def test_changed_source_after_inventory(self):
            inventory = self.inventory()
            self.library.write_bytes(self.library.read_bytes() + b"changed")
            with self.assertRaisesRegex(ValueError, "Source changed"):
                producer.stage_inventory(inventory, self.output)
            self.assertIncomplete()

        def test_destination_hash_is_independent(self):
            inventory = self.inventory()
            original = producer._copy_member
            def corrupt(member, destination):
                original(member, destination)
                destination.write_bytes(b"x" * member.bytes)
            with patch.object(producer, "_copy_member", side_effect=corrupt):
                with self.assertRaisesRegex(ValueError, "Destination"):
                    producer.stage_inventory(inventory, self.output)
            self.assertIncomplete()

        def test_extra_physical_member_blocks_completion(self):
            inventory = self.inventory()
            original = producer._copy_member
            def extra(member, destination):
                original(member, destination)
                (self.output / "unexpected.txt").write_text("authored extra", encoding="utf-8")
            with patch.object(producer, "_copy_member", side_effect=extra):
                with self.assertRaisesRegex(ValueError, "physical inventory"):
                    producer.stage_inventory(inventory, self.output)
            self.assertIncomplete()

        def test_linked_input_ancestor(self):
            linked = self.root / "linked"
            result = subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", str(linked), str(self.release)],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.addCleanup(lambda: linked.rmdir())
            with self.assertRaisesRegex(ValueError, "link"):
                self.inventory(executable=linked / self.executable.name)
            with self.assertRaisesRegex(ValueError, "link"):
                self.inventory(executable=volume_guid_alias(linked / self.executable.name))

        def test_inspection_failure_and_false_empty_success(self):
            bad_outputs = ("", "unrecognized localized output", "Dump of file x\nFile Type: EXECUTABLE IMAGE\n",
                           "Dump of file x\nFile Type: EXECUTABLE IMAGE\n  Image has the following dependencies:\n    ../evil.dll\n  Summary\n")
            for text in bad_outputs:
                with self.subTest(output=text), self.assertRaises(ValueError):
                    producer._parse_dependents(text)
            with self.assertRaisesRegex(ValueError, "inspection failed"):
                producer._capture_inspection([sys.executable, "-I", "-c", "import sys; sys.exit(7)"],
                                             self.environment, self.root)

    return NativeStageTests


def native_recipe_tests(inputs):
    """Real selected-tool/environment controls; these remain authored builds, never MW3 positives."""
    import stage_mw3_re_runtime as producer

    class NativeRecipeTests(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.temporary = tempfile.TemporaryDirectory(prefix="mw34-native-recipe-")
            cls.addClassCleanup(cls.temporary.cleanup)
            cls.root = Path(cls.temporary.name)
            cls.paths = {name: Path(getattr(inputs, name)) for name in ("git", "cmake", "ninja", "clang_cl", "dumpbin", "crt_root")}
            cls.paths["source"] = Path(__file__).resolve().parents[2]
            cls.environment, cls.derived, cls.system = producer.build_environment(
                Path(inputs.vs), cls.paths, cls.root, source=cls.paths["source"])
            cls.tools = producer._tool_observations(
                {key: value for key, value in cls.paths.items() if key in producer._TOOL_NAMES},
                cls.environment, cls.root)
            print("Selected recipe tools: " + json.dumps(cls.tools, sort_keys=True))
            cls.fixture, cls.flags = producer.build_qualification_fixture(
                cls.paths, cls.derived, cls.environment, cls.root / "clean")

        def _authored_bootstrap(self, name, *, core_extra="", vc_extra=""):
            # These stand-ins test wrapper construction, never actual VS/native qualification.
            root = self.root / name
            core = root / "Common7/Tools/VsDevCmd.bat"
            vc = root / "Common7/Tools/vsdevcmd/ext/vcvars.bat"
            vc.parent.mkdir(parents=True)
            extension = root / "extension-sentinel"
            telemetry = root / "telemetry-sentinel"
            core.write_bytes((
                '@echo off\r\nif not "%1"=="-no_ext" (\r\n'
                f'> "{extension}" echo MW34_AUTHORED_EXTENSION\r\nexit /b 47\r\n)\r\n'
                'if not "%VSCMD_SKIP_SENDTELEMETRY%"=="1" (\r\n'
                f'> "{telemetry}" echo MW34_AUTHORED_TELEMETRY\r\nexit /b 48\r\n)\r\n'
                'set "VSCMD_ARG_HOST_ARCH=x64"\r\nset "VSCMD_ARG_TGT_ARCH=x64"\r\n'
                'set "VSCMD_ARG_APP_PLAT=Desktop"\r\nset "VSCMD_ARG_NO_EXT=1"\r\n'
                'set "INCLUDE=SDK_INCLUDE"\r\nset "EXTERNAL_INCLUDE=SDK_EXTERNAL"\r\n'
                + core_extra + '\r\nexit /b 0\r\n').encode("mbcs"))
            vc.write_bytes((
                '@echo off\r\nif not "%VSCMD_ARG_HOST_ARCH%"=="x64" exit /b 49\r\n'
                'if not "%VSCMD_ARG_TGT_ARCH%"=="x64" exit /b 49\r\n'
                'if not "%VSCMD_ARG_APP_PLAT%"=="Desktop" exit /b 49\r\n'
                'if defined __VSCMD_INTERNAL_INIT_STATE exit /b 49\r\n'
                'set "__VSCMD_VCVARS_INCLUDE=VC_INCLUDE;"\r\n'
                + vc_extra + '\r\nexit /b 0\r\n').encode("mbcs"))
            return root, {"Common7/Tools/VsDevCmd.bat": core,
                          "Common7/Tools/vsdevcmd/ext/vcvars.bat": vc}

        def test_native_bootstrap_command_order_and_include_prefix(self):
            root, members = self._authored_bootstrap("wrapper-order")
            environment, _ = producer._bootstrap_base(self.root)
            admitted = ("authored-wrapper-construction-control", members)
            with patch.object(producer, "_native_bootstrap_inputs", return_value=admitted):
                raw = producer._native_bootstrap(root, environment, self.root)
            values = dict(line.split("=", 1) for line in raw.decode("mbcs").splitlines()
                          if "=" in line and not line.startswith("="))
            self.assertEqual(values["INCLUDE"], "VC_INCLUDE;SDK_INCLUDE")
            self.assertEqual(values["EXTERNAL_INCLUDE"], "VC_INCLUDE;SDK_EXTERNAL")
            self.assertNotIn("__VSCMD_VCVARS_INCLUDE", values)
            self.assertFalse((root / "extension-sentinel").exists())
            self.assertFalse((root / "telemetry-sentinel").exists())
            for argument, changes, marker, sentinel in (
                    ("-no_logo", {}, "extension-sentinel", "MW34_AUTHORED_EXTENSION"),
                    ("-no_ext", {"VSCMD_SKIP_SENDTELEMETRY": "0"},
                     "telemetry-sentinel", "MW34_AUTHORED_TELEMETRY")):
                command = (subprocess.list2cmdline([environment["COMSPEC"]]) +
                           f' /d /s /c ""{members["Common7/Tools/VsDevCmd.bat"]}" {argument}"')
                with self.assertRaises(producer._CommandFailed):
                    producer._capture_inspection(command, dict(environment, **changes), self.root)
                self.assertEqual((root / marker).read_text().strip(), sentinel)
            actual_capture = producer._capture_inspection
            def omit_prefix(command, environment, directory, **options):
                wrapper = Path(directory) / "native.cmd"
                data = wrapper.read_bytes()
                line = b'set "INCLUDE=%__VSCMD_VCVARS_INCLUDE%%INCLUDE%"'
                self.assertIn(line, data)
                wrapper.write_bytes(data.replace(line, b"rem AUTHORED_OMITTED_VC_PREFIX", 1))
                return actual_capture(command, environment, directory, **options)
            with patch.object(producer, "_native_bootstrap_inputs", return_value=admitted), \
                 patch.object(producer, "_capture_inspection", side_effect=omit_prefix):
                unsafe = producer._native_bootstrap(root, environment, self.root)
            self.assertIn(b"INCLUDE=SDK_INCLUDE\r\n", unsafe)
            self.assertNotIn(b"INCLUDE=VC_INCLUDE;SDK_INCLUDE", unsafe)
            # The class's real C/C++ configure/build is a separate, required VS positive.
            first = Path(self.environment["INCLUDE"].split(";")[0])
            self.assertEqual(first, Path(self.environment["VCToolsInstallDir"]) / "include")

        def test_native_bootstrap_rejects_unknown_profile_before_child(self):
            profile, original = producer._native_bootstrap_inputs(Path(inputs.vs))
            other = next(item["name"] for item in producer._NATIVE_BOOTSTRAP_PROFILES
                         if item["name"] != profile)
            environment, _ = producer._bootstrap_base(self.root)
            before = set(self.root.iterdir())
            with patch.object(producer, "_native_bootstrap_inputs", return_value=(other, original)), \
                 patch.object(producer, "_capture_inspection", side_effect=AssertionError("Unexpected child")), \
                 self.assertRaisesRegex(ValueError, "profile changed before wrapper creation"):
                producer._native_bootstrap(Path(inputs.vs), environment, self.root,
                                           expected_profile=profile)
            self.assertEqual(set(self.root.iterdir()), before)
            copied = self.root / "copied-bootstrap-inputs"
            for relative, source in original.items():
                destination = copied / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, destination)
            self.assertEqual(producer._native_bootstrap_inputs(copied)[0], profile)
            unselected = copied / "Common7/Tools/vsdevcmd/ext/unselected.bat"
            unselected.write_text("@echo MW34_UNSELECTED_EXTENSION_MUST_NOT_RUN\n")
            self.assertNotIn(unselected, producer._native_bootstrap_inputs(copied)[1].values())
            environment, _ = producer._bootstrap_base(self.root)
            metadata = next(name for name in original if "VCToolsVersion.v" in name)
            cases = ((producer._NATIVE_BOOTSTRAP_FILES[0], b"@echo changed\r\n", "source profile"),
                     (metadata, b"14.0\r\n", "metadata"))
            for relative, replacement, oracle in cases:
                path = copied / relative
                saved = path.read_bytes()
                try:
                    path.write_bytes(replacement)
                    with patch.object(producer, "_capture_inspection", side_effect=AssertionError("Child started")), \
                         patch.object(producer.tempfile, "mkdtemp", side_effect=AssertionError("Wrapper created")), \
                         self.assertRaisesRegex(ValueError, oracle):
                        producer._native_bootstrap(copied, environment, self.root)
                finally:
                    path.write_bytes(saved)
            path = copied / metadata
            saved = path.read_bytes()
            path.unlink()
            try:
                with patch.object(producer, "_capture_inspection", side_effect=AssertionError("Child started")), \
                     patch.object(producer.tempfile, "mkdtemp", side_effect=AssertionError("Wrapper created")), \
                     self.assertRaises(FileNotFoundError):
                    producer._native_bootstrap(copied, environment, self.root)
            finally:
                path.write_bytes(saved)
            unsafe = self.root / "unsafe&bootstrap"
            unsafe.mkdir()
            linked = self.root / "linked-bootstrap"
            result = subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", str(linked), str(copied)],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.addCleanup(linked.rmdir)
            for candidate, oracle in ((unsafe, "Unsafe native bootstrap path"), (linked, "link")):
                with patch.object(producer, "_capture_inspection", side_effect=AssertionError("Child started")), \
                     patch.object(producer.tempfile, "mkdtemp", side_effect=AssertionError("Wrapper created")), \
                     self.assertRaisesRegex(ValueError, oracle):
                    producer._native_bootstrap(candidate, environment, self.root)

        def test_native_bootstrap_fixed_policy_and_privacy(self):
            import contextlib
            import io
            root, members = self._authored_bootstrap("wrapper-privacy")
            environment, _ = producer._bootstrap_base(self.root)
            secret = "MW34_AUTHORED_PRIVATE_ENVIRONMENT_SENTINEL"
            environment["AUTHORED_CREDENTIAL_SENTINEL"] = secret
            actual_capture = producer._capture_inspection
            phases = []
            def corrupt_phase(command, environment, directory, **options):
                data = actual_capture(command, environment, directory, **options)
                self.assertIn(secret.encode(), data)
                phase = Path(directory) / "phase.txt"
                phases.append(phase.read_bytes())
                phase.write_bytes(secret.encode() * 8)
                return data
            output = io.StringIO()
            before = set(self.root.iterdir())
            with patch.object(producer, "_native_bootstrap_inputs", return_value=("authored-control", members)), \
                 patch.object(producer, "_capture_inspection", side_effect=corrupt_phase), \
                 contextlib.redirect_stdout(output), contextlib.redirect_stderr(output), \
                 self.assertRaisesRegex(ValueError, "failed at phase unknown") as caught:
                producer._native_bootstrap(root, environment, self.root)
            self.assertEqual(set(self.root.iterdir()), before)
            self.assertEqual([value.strip() for value in phases], [b"collect"])
            self.assertNotIn(secret, str(caught.exception) + output.getvalue())
            for key in ("VSCMD_SKIP_SENDTELEMETRY", "NoDefaultCurrentDirectoryInExePath"):
                with patch.object(producer, "_native_bootstrap_inputs", return_value=("authored-control", members)), \
                     patch.object(producer.tempfile, "mkdtemp", side_effect=AssertionError("Wrapper created")), \
                     self.assertRaisesRegex(ValueError, "Missing fixed native bootstrap controls"):
                    producer._native_bootstrap(root, dict(environment, **{key: "0"}), self.root)
            self.assertEqual(self.environment["VSCMD_SKIP_SENDTELEMETRY"], "1")

        def test_native_bootstrap_timeout_phase_and_owned_cleanup(self):
            actual_capture = producer._capture_inspection
            actual_finish = producer._finish_child_job
            for phase in ("core", "vc"):
                with self.subTest(phase=phase):
                    pid_file = self.root / ("bootstrap-grandchild-" + phase)
                    sleeper = self.root / ("bootstrap-sleeper-" + phase + ".py")
                    sleeper.write_text("import pathlib,subprocess,sys,time\n"
                        "child=subprocess.Popen([sys.executable,'-I','-c','import time;time.sleep(60)'])\n"
                        "pathlib.Path(sys.argv[1]).write_text(str(child.pid))\ntime.sleep(60)\n")
                    stall = f'"{sys.executable}" -I -B "{sleeper}" "{pid_file}"'
                    root, members = self._authored_bootstrap("timeout-" + phase,
                        core_extra=stall if phase == "core" else "",
                        vc_extra=stall if phase == "vc" else "")
                    environment, _ = producer._bootstrap_base(self.root)
                    finished = []
                    def bounded_capture(*args, **options):
                        self.assertEqual(options["timeout"], 30)
                        return actual_capture(*args, **dict(options, timeout=2))
                    def observed_finish(*args):
                        state = actual_finish(*args)
                        finished.append(state)
                        return state
                    before = set(self.root.iterdir())
                    with patch.object(producer, "_native_bootstrap_inputs", return_value=("authored-control", members)), \
                         patch.object(producer, "_capture_inspection", side_effect=bounded_capture), \
                         patch.object(producer, "_finish_child_job", side_effect=observed_finish), \
                         self.assertRaisesRegex(ValueError, "timed out at phase " + phase):
                        producer._native_bootstrap(root, environment, self.root)
                    self.assertTrue(pid_file.is_file(), "Owned grandchild did not start")
                    self.assertEqual(set(self.root.iterdir()) - {pid_file}, before)
                    self.assertEqual(len(finished), 1)
                    self.assertEqual(finished[0]["active_processes"], 0)
                    self.assertGreaterEqual(finished[0]["total_processes"], 3)

        def test_selected_environment_strips_parent_controls(self):
            keys = ("CC", "CXX", "CFLAGS", "CXXFLAGS", "CL", "_CL_", "LINK", "_LINK_",
                    "CMAKE_TOOLCHAIN_FILE", "CMAKE_PREFIX_PATH", "VCPKG_ROOT",
                    "PKG_CONFIG_PATH", "GIT_EXEC_PATH", "AUTHORED_PACKAGE_ROOT", "HOME",
                    "USERPROFILE", "AUTHORED_CREDENTIAL_SENTINEL", "VSCMD_DEBUG", "VSCMD_TEST",
                    "__VSCMD_INTERNAL_INIT_STATE")
            parent = dict(os.environ)
            parent.update({key: "AUTHORED_PARENT_CONTROL" for key in keys})
            parent["NoDefaultCurrentDirectoryInExePath"] = "0"
            parent["VSCMD_SKIP_SENDTELEMETRY"] = "0"
            parent["VCToolsVersion"] = "AUTHORED_PARENT_CONTROL"
            script = "import json,os,sys; print(json.dumps({k:os.environ.get(k) for k in sys.argv[1:]}))"
            bootstrap, _ = producer._bootstrap_base(self.root, parent)
            initial = json.loads(producer._run([sys.executable, "-I", "-c", script, "VCToolsVersion"],
                                              bootstrap, self.root))
            self.assertIsNone(initial["VCToolsVersion"])
            environment, _, _ = producer.build_environment(Path(inputs.vs), self.paths, self.root,
                                                           source=self.paths["source"], parent=parent)
            received = json.loads(producer._run([sys.executable, "-I", "-c", script, *keys,
                                                "NoDefaultCurrentDirectoryInExePath", "VSCMD_SKIP_SENDTELEMETRY",
                                                "VCToolsVersion"],
                                               environment, self.root))
            self.assertEqual({key: received[key] for key in keys}, dict.fromkeys(keys))
            # This key is stripped initially, then supplied by the admitted VS initialization.
            self.assertEqual(received["VCToolsVersion"], self.environment["VCToolsVersion"])
            self.assertNotEqual(received["VCToolsVersion"], parent["VCToolsVersion"])
            self.assertEqual(received["NoDefaultCurrentDirectoryInExePath"], "1")
            self.assertEqual(received["VSCMD_SKIP_SENDTELEMETRY"], "1")
            # Reject vendor output that disagrees with the admitted selection,
            # before looking up or executing a compiler/linker child.
            for changed in ({"VCToolsVersion": "14.0.00000"},
                            {"VCToolsVersion": ""},
                            {"VCToolsInstallDir": str(Path(inputs.vs) / "VC/Tools/MSVC")}):
                vendor = dict(self.environment, **changed)
                raw = "\r\n".join(key + "=" + value for key, value in vendor.items()).encode("mbcs")
                with self.subTest(vendor_selection=changed), \
                     patch.object(producer, "_native_bootstrap", return_value=raw), \
                     patch.object(producer, "_capture_inspection", side_effect=AssertionError("Unexpected child")), \
                     self.assertRaisesRegex(ValueError, "different admitted toolset version"):
                    producer.build_environment(Path(inputs.vs), self.paths, self.root,
                                               source=self.paths["source"])
            selected = producer._native_bootstrap_selection(Path(inputs.vs))
            other = next(profile for profile in producer._NATIVE_BOOTSTRAP_PROFILES
                         if profile["name"] != selected["name"])
            with patch.object(producer, "_capture_inspection", side_effect=AssertionError("Unexpected child")), \
                 self.assertRaisesRegex(ValueError, "profile changed before initialization"):
                producer.build_environment(Path(inputs.vs), self.paths, self.root,
                                           bootstrap_profile=other["name"])
            self.assertEqual(Path(environment["PATH"].split(";")[0]), self.paths["git"].parent)
            _, flags = producer.build_qualification_fixture(self.paths, self.derived, environment,
                                                            self.root / "sanitized-parent-controls")
            self.assertEqual(flags, self.flags)

        def test_bootstrap_fetches_only_allowlisted_parent_values(self):
            from collections.abc import Mapping
            permitted = {name.swapcase(): os.environ[name] for name in producer._WINDOWS_KEYS if name in os.environ}
            class HostileParent(Mapping):
                def __iter__(self):
                    return iter([*permitted, "AUTHORED_VALUE_MUST_NOT_BE_READ",
                                 "NoDefaultCurrentDirectoryInExePath", "VSCMD_SKIP_SENDTELEMETRY"])
                def __len__(self):
                    return len(permitted) + 3
                def __getitem__(self, name):
                    if name not in permitted:
                        raise AssertionError("Non-allowlisted parent value was accessed.")
                    return permitted[name]
            environment, _ = producer._bootstrap_base(self.root, HostileParent())
            self.assertEqual(environment["NoDefaultCurrentDirectoryInExePath"], "1")
            self.assertEqual(environment["VSCMD_SKIP_SENDTELEMETRY"], "1")
            self.assertNotIn("AUTHORED_VALUE_MUST_NOT_BE_READ", environment)

        def test_real_cmake_git_guard_and_shadow_control(self):
            commit = producer._run([self.paths["git"], "-C", self.paths["source"], "rev-parse", "HEAD"],
                                   self.environment, self.root).decode().strip()
            guarded = producer.qualify_git_lookup(self.paths["source"], commit, self.paths,
                self.environment, self.fixture, self.root / "git-guarded")
            unsafe = producer.qualify_git_lookup(self.paths["source"], commit, self.paths,
                self.environment, self.fixture, self.root / "git-unsafe", unsafe_control=True)
            self.assertTrue(guarded["guarded"])
            self.assertFalse(unsafe["guarded"])
            self.assertEqual((self.root / "git-unsafe/result.txt").read_text().strip(), "MW34_AUTHORED_SHADOW_GIT")

        def test_actual_compiler_and_linker_parent_controls(self):
            controls = {"CXXFLAGS": "-DMW34_POISON_CXXFLAGS", "CFLAGS": "-DMW34_POISON_CFLAGS",
                        "CL": "/DMW34_POISON_CL", "_CL_": "/DMW34_POISON_UNDERSCORE_CL",
                        "LINK": "/INCLUDE:MW34_POISON_LINK"}
            for name, value in controls.items():
                with self.subTest(control=name):
                    injected = dict(os.environ, **{name: value})
                    sanitized, _, _ = producer.build_environment(Path(inputs.vs), self.paths, self.root,
                                                                  source=self.paths["source"], parent=injected)
                    self.assertNotIn(name, sanitized)
                    unsafe = dict(sanitized, **{name: value})
                    directory = self.root / ("unsafe-" + name)
                    with self.assertRaisesRegex(ValueError, "Selected external tool failed"):
                        producer.build_qualification_fixture(self.paths, self.derived, unsafe, directory)
                    diagnostics = "\n".join(path.read_text(errors="strict") for path in
                                           (directory / "configure.log", directory / "build.log") if path.exists())
                    if name == "_CL_":
                        # Clang21 appends _CL_ after CMake's "--"; retain that exact adverse oracle.
                        self.assertIn("clang-cl: error: no such file or directory: '/DMW34_POISON_UNDERSCORE_CL'",
                                      diagnostics)
                        direct = directory / "direct-compiler.log"
                        with self.assertRaisesRegex(ValueError, "Selected external tool failed"):
                            producer._run([self.paths["clang_cl"], "/nologo", "/c",
                                           "/Fo" + str(directory / "guard.obj"),
                                           self.root / "clean/source/guard.c"],
                                          unsafe, directory, log=direct)
                        self.assertIn("MW34_POISON_COMPILER_CONTROL", direct.read_text())
                        continue
                    expected = "MW34_POISON_LINK" if name == "LINK" else "MW34_POISON_COMPILER_CONTROL"
                    self.assertIn(expected, diagnostics)

        def test_toolchain_and_prefix_specific_oracles(self):
            toolchain = self.root / "poison-toolchain.cmake"
            marker = self.root / "toolchain-evaluated"
            toolchain.write_text("file(WRITE " + producer._cmake_literal(marker) +
                                 ' "evaluated")\nmessage(FATAL_ERROR "MW34_POISON_TOOLCHAIN")\n', encoding="utf-8")
            parent = dict(os.environ, CMAKE_TOOLCHAIN_FILE=str(toolchain))
            sanitized, _, _ = producer.build_environment(Path(inputs.vs), self.paths, self.root, parent=parent)
            self.assertNotIn("CMAKE_TOOLCHAIN_FILE", sanitized)
            with self.assertRaisesRegex(ValueError, "Selected external tool failed"):
                producer.build_qualification_fixture(self.paths, self.derived,
                    dict(sanitized, CMAKE_TOOLCHAIN_FILE=str(toolchain)), self.root / "unsafe-toolchain")
            self.assertTrue(marker.is_file())
            self.assertIn("MW34_POISON_TOOLCHAIN", (self.root / "unsafe-toolchain/configure.log").read_text())
            prefix = self.root / "poison-prefix"
            prefix.mkdir()
            prefix_marker = self.root / "prefix-evaluated"
            (prefix / "MW34MarkerConfig.cmake").write_text(
                "file(WRITE " + producer._cmake_literal(prefix_marker) + ' "found")\nset(MW34Marker_FOUND TRUE)\n', encoding="utf-8")
            configure_source = self.root / "clean/source"
            for restored, search_enabled in ((False, False), (True, False), (True, True)):
                directory = self.root / ("prefix-" + str(restored) + "-" + str(search_enabled))
                directory.mkdir()
                command, _ = producer.configure_arguments(self.paths, self.derived, configure_source, directory / "build")
                if search_enabled:
                    command.append("-DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=TRUE")
                environment = dict(sanitized)
                if restored:
                    environment["CMAKE_PREFIX_PATH"] = str(prefix)
                producer._run(command, environment, directory, timeout=180, log=directory / "configure.log")
                self.assertEqual(prefix_marker.exists(), restored and search_enabled)

        def test_configured_dependency_roots_and_escape(self):
            result = producer._validate_edges(self.paths, self.environment, self.system, self.fixture,
                                               target="mw34_native_stage_fixture")
            self.assertTrue(result["selected_root_checks"])
            reply = self.fixture / ".cmake/api/v1/reply"
            target = next(reply.glob("target-mw34_normal_hash-*.json"))
            original = target.read_bytes()
            modified = json.loads(original)
            outside = self.root / "outside-include"
            outside.mkdir()
            modified["compileGroups"][0].setdefault("includes", []).append(dict(path=str(outside)))
            target.write_text(json.dumps(modified), encoding="utf-8")
            try:
                with self.assertRaisesRegex(ValueError, "dependency escapes"):
                    producer._validate_edges(self.paths, self.environment, self.system, self.fixture,
                                              target="mw34_native_stage_fixture")
            finally:
                target.write_bytes(original)

        def test_bad_cache_controls_stop_before_native_build(self):
            cache = producer._cache(self.fixture / "CMakeCache.txt")
            _, expected = producer.configure_arguments(self.paths, self.derived, self.root / "clean/source", self.fixture)
            sound_package = self.root / "pinned-sdl3-sound" / "cmake"
            sound_package.mkdir(parents=True)
            native = dict(MW3_PACKAGE="ON", MW3_CORE_CRITICAL_VULKAN="ON",
                          CMAKE_DISABLE_FIND_PACKAGE_SDL3_sound="FALSE")
            cache.update(native)
            expected.update(native)
            cache["SDL3_sound_DIR"] = str(sound_package)
            expected["SDL3_sound_DIR"] = sound_package
            cases = (("CMAKE_CXX_COMPILER", str(self.root / "other.exe"), "selected path mismatch"),
                     ("CMAKE_BUILD_TYPE", "Debug", "recipe option mismatch"),
                     ("MW3_PACKAGE", "OFF", "recipe option mismatch"),
                     ("MW3_CORE_CRITICAL_VULKAN", "OFF", "recipe option mismatch"),
                     ("CMAKE_DISABLE_FIND_PACKAGE_SDL3_sound", "TRUE", "recipe option mismatch"),
                     ("SDL3_sound_DIR", str(self.root / "other-sound"), "selected path mismatch"),
                     ("CMAKE_TOOLCHAIN_FILE", "poison", "Unexpected configured toolchain"),
                     ("CMAKE_CXX_FLAGS_RELEASE", "/DMW34_POISON", "non-clean recipe flags"))
            for name, value, error in cases:
                with self.subTest(field=name), self.assertRaisesRegex(ValueError, error):
                    producer._validate_configured(self.paths, self.derived, dict(cache, **{name: value}),
                                                   expected, self.flags, self.fixture, {})

        def test_actual_pe_architecture_and_kind_are_required(self):
            original = Path(inputs.native_stage_fixture_exe).read_bytes()
            offset = int.from_bytes(original[60:64], "little")
            for name, position, value in (("wrong-machine", offset + 4, b"\x4c\x01"),
                                           ("dll-as-exe", offset + 22,
                                            (int.from_bytes(original[offset + 22:offset + 24], "little") | 0x2000).to_bytes(2, "little"))):
                path = self.root / (name + ".exe")
                changed = bytearray(original)
                changed[position:position + 2] = value
                path.write_bytes(changed)
                with self.subTest(name=name), self.assertRaisesRegex(ValueError, "Expected an x64"):
                    producer._pe(path, library=False)

        def test_x86_helper_pe_is_distinct_from_the_x64_game_image(self):
            image = bytearray(90)
            image[:2] = b"MZ"
            image[60:64] = (64).to_bytes(4, "little")
            image[64:68] = b"PE\0\0"
            image[68:70] = (0x14c).to_bytes(2, "little")
            image[86:88] = (2).to_bytes(2, "little")
            image[88:90] = (0x10b).to_bytes(2, "little")
            helper = self.root / "mw3indeo.exe"
            helper.write_bytes(image)
            producer._pe(helper, library=False, architecture="x86")
            with self.assertRaisesRegex(ValueError, "Expected an x64"):
                producer._pe(helper, library=False)

        def test_x86_helper_closure_uses_only_the_windows_x86_system_directory(self):
            image = bytearray(90)
            image[:2] = b"MZ"
            image[60:64] = (64).to_bytes(4, "little")
            image[64:68] = b"PE\0\0"
            image[68:70] = (0x14c).to_bytes(2, "little")
            image[86:88] = (2).to_bytes(2, "little")
            image[88:90] = (0x10b).to_bytes(2, "little")
            helper = self.root / "mw3indeo.exe"
            helper.write_bytes(image)

            def inventory_with_helper():
                release = self.root / "x86-helper-release"
                release.mkdir(exist_ok=True)
                executable = release / "mw34_native_stage_fixture.exe"
                shutil.copyfile(inputs.native_stage_fixture_exe, executable)
                notice = self.root / "x86-helper-LICENSE.txt"
                notice.write_text("Authored fixture notice; not a native-game distribution.\n",
                                  encoding="utf-8")
                return producer.make_inventory(
                    executable=executable,
                    release_roots=[release],
                    crt_root=Path(inputs.crt_root),
                    dumpbin=Path(inputs.dumpbin),
                    notices={"LICENSE.txt": notice},
                    components=[dict(name="authored-stage-fixture", version="1",
                                     source="project-authored-test", notices=["LICENSE.txt"])],
                    source_commit="a" * 40,
                    builder="authored-stage-fixture",
                    environment=self.environment,
                    additional_images=((helper, "bin/mw3indeo.exe", "x86"),))

            def inspect(path, _dumpbin, _environment):
                return ["kernel32.dll"] if path == helper else []

            with patch.object(producer, "_inspect", side_effect=inspect):
                inventory = inventory_with_helper()
            paths = {member.relative: member.source for member in inventory.members}
            self.assertEqual(paths["bin/mw3indeo.exe"], helper)
            self.assertNotIn("bin/kernel32.dll", paths)

            def missing_x86_import(path, _dumpbin, _environment):
                return ["mw34_missing_x86.dll"] if path == helper else []

            with patch.object(producer, "_inspect", side_effect=missing_x86_import):
                with self.assertRaisesRegex(ValueError, "Missing application dependency"):
                    inventory_with_helper()

        def test_recipe_destinations_and_cpu_are_rejected_before_mutation(self):
            from argparse import Namespace
            arguments = dict(self.paths, vs=Path(inputs.vs), commit="a" * 40, jobs=1,
                             runtime_version="1.2.3",
                             build=self.root / "never-built", output=self.root / "never-staged")
            for name in ("sdl3", "sdl3_ttf", "sdl3_sound", "archive_prefix", "vulkan_headers", "ttf_notices",
                         "freetype", "explosion_resources", "fidelityfx_sdk"):
                directory = self.root / ("path-" + name)
                directory.mkdir()
                arguments[name] = directory
            for name in ("glslang", "dxc"):
                arguments[name] = self.root / producer._TOOL_NAMES[name]
                arguments[name].write_bytes(b"authored invalid tool; never executed")
            for name in ("archive_lib", "zlib_lib", "lzma_lib"):
                arguments[name] = self.root / (name + ".lib")
                arguments[name].write_bytes(b"authored invalid library; never linked")
            existing = self.root / "existing-destination"
            existing.mkdir()
            for changes, reason in ((dict(jobs=0), "CPU budget"), (dict(jobs=9), "CPU budget"),
                                    (dict(runtime_version="1.2.3\n"), "numeric runtime version"),
                                    (dict(runtime_version="1.2.3-preview"), "numeric runtime version"),
                                    (dict(explosion_resources=arguments["source"] / "runtime"), "outside the source"),
                                    (dict(build=existing), "already exists"),
                                    (dict(output=arguments["source"] / "owned-stage-must-not-exist"), "overlaps"),
                                    (dict(output=arguments["explosion_resources"] / "nested"), "overlaps"),
                                    (dict(output=arguments["build"] / "nested"), "overlap")):
                candidate = {key: str(value) if isinstance(value, Path) else value
                             for key, value in dict(arguments, **changes).items()}
                with self.subTest(changes=changes), self.assertRaisesRegex(ValueError, reason):
                    producer._recipe_paths(Namespace(**candidate))
            source_alias = volume_guid_alias(arguments["source"])
            root_alias = volume_guid_alias(self.root)
            for changes in (dict(build=source_alias / "owned-stage-must-not-exist"),
                            dict(output=source_alias / "owned-stage-must-not-exist"),
                            dict(source=source_alias, output=arguments["source"] / "owned-stage-must-not-exist"),
                            dict(output=root_alias / arguments["build"].name)):
                candidate = {key: str(value) if isinstance(value, Path) else value
                             for key, value in dict(arguments, **changes).items()}
                with self.subTest(alias_changes=changes), self.assertRaisesRegex(ValueError, "overlap"):
                    producer._recipe_paths(Namespace(**candidate))
                self.assertFalse(Path(candidate["build"]).exists())
                self.assertFalse(Path(candidate["output"]).exists())
            ordinary = {key: str(value) if isinstance(value, Path) else value for key, value in arguments.items()}
            normalized = producer._recipe_paths(Namespace(**ordinary))
            self.assertEqual(normalized["build"], arguments["build"])
            self.assertEqual(normalized["output"], arguments["output"])
            # A copied static source tree is a negative preflight control only;
            # its in-tree x64 CRT has an unselected version and is never run.
            copied = self.root / "copied-crt-selection-control"
            _, members = producer._native_bootstrap_inputs(Path(inputs.vs))
            for relative, source in members.items():
                destination = copied / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, destination)
            profile = producer._native_bootstrap_selection(copied)
            for version, family in (("14.0.00000", profile["crt"]),
                                    (profile["redist"], "Microsoft.VC999.CRT")):
                crt = copied / "VC/Redist/MSVC" / version / "x64" / family
                crt.mkdir(parents=True)
                candidate = dict(ordinary, vs=str(copied), crt_root=str(crt))
                with self.subTest(redist_version=version, crt_family=family), \
                     patch.object(producer, "_capture_inspection", side_effect=AssertionError("Unexpected child")), \
                     self.assertRaisesRegex(ValueError, "differs from the admitted redist version"):
                    producer._recipe_paths(Namespace(**candidate))
            other = next(item for item in producer._NATIVE_BOOTSTRAP_PROFILES
                         if item["name"] != profile["name"])
            with patch.object(producer, "_recipe_paths", return_value=normalized), \
                 patch.object(producer, "_native_bootstrap_inputs", return_value=(other["name"], {})), \
                 patch.object(producer, "_capture_inspection", side_effect=AssertionError("Unexpected child")), \
                 self.assertRaisesRegex(ValueError, "differs from the admitted redist version"):
                producer.produce(Namespace(**ordinary))
            self.assertFalse(arguments["build"].exists())
            self.assertFalse(arguments["output"].exists())

        def test_real_git_observation_rejects_stale_and_dirty_source(self):
            repository = self.root / "authored-repository"
            repository.mkdir()
            def git(*arguments):
                return producer._run([self.paths["git"], "-C", repository,
                    "-c", "core.hooksPath=NUL", "-c", "commit.gpgsign=false", *arguments],
                    self.environment, self.root).decode().strip()
            git("init")
            for name in ("CMakeLists.txt", "AGENTS.md", "runtime/mw3-re/CMakeLists.txt",
                         "tests/native_stage_fixture.cpp", "tools/remaster-launcher/normal_hash.cpp"):
                path = repository / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("authored Git observation control\n", encoding="utf-8")
            git("add", ".")
            git("-c", "user.name=Authored Fixture", "-c", "user.email=fixture@example.invalid", "commit", "-m", "Create authored Git fixture")
            commit = git("rev-parse", "HEAD")
            producer._source_identity(repository, self.paths["git"], self.environment, commit)
            with self.assertRaisesRegex(ValueError, "identity mismatch"):
                producer._source_identity(repository, self.paths["git"], self.environment, "a" * 40)
            (repository / "AGENTS.md").write_text("changed authored input\n")
            with self.assertRaisesRegex(ValueError, "Dirty tracked"):
                producer._source_identity(repository, self.paths["git"], self.environment, commit)

        def test_producer_ownership_conflict_is_visible(self):
            with producer._producer_ownership():
                with self.assertRaisesRegex(ValueError, "Another owned native producer"):
                    with producer._producer_ownership():
                        self.fail("A duplicate producer acquired ownership.")

        def test_timeout_stops_owned_grandchild(self):
            child_pid = self.root / "owned-child.pid"
            grandchild_pid = self.root / "owned-grandchild.pid"
            script = ("import os,sys,time,subprocess;from pathlib import Path;"
                      "Path(sys.argv[1]).write_text(str(os.getpid()));"
                      "subprocess.Popen([sys.executable,'-I','-c',"
                      "'import os,sys,time;from pathlib import Path;Path(sys.argv[1]).write_text(str(os.getpid()));time.sleep(20)',sys.argv[2]]);time.sleep(20)")
            with self.assertRaisesRegex(ValueError, "inspection timed out"):
                producer._capture_inspection([sys.executable, "-I", "-c", script, str(child_pid), str(grandchild_pid)],
                                             self.environment, self.root, timeout=1)
            import ctypes
            kernel = ctypes.WinDLL("kernel32", use_last_error=True)
            kernel.OpenProcess.argtypes = (ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32)
            kernel.OpenProcess.restype = ctypes.c_void_p
            kernel.WaitForSingleObject.argtypes = (ctypes.c_void_p, ctypes.c_uint32)
            kernel.CloseHandle.argtypes = (ctypes.c_void_p,)
            for path in (child_pid, grandchild_pid):
                self.assertTrue(path.is_file())
                handle = kernel.OpenProcess(0x00100000, False, int(path.read_text()))
                if handle:
                    try:
                        self.assertEqual(kernel.WaitForSingleObject(handle, 1000), 0)
                    finally:
                        kernel.CloseHandle(handle)
                else:
                    self.assertEqual(ctypes.get_last_error(), 87)

    return NativeRecipeTests


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("native-stage-fixture-exe", "native-stage-fixture-dll", "dumpbin", "crt-root", "stage-plan-tool"):
        parser.add_argument("--" + name)
    for name in ("vs", "git", "cmake", "ninja", "clang-cl"):
        parser.add_argument("--" + name)
    inputs, remaining = parser.parse_known_args()
    recipe_names = ("vs", "git", "cmake", "ninja", "clang_cl")
    supplied = {name: value for name, value in vars(inputs).items() if name not in recipe_names}
    if any(supplied.values()):
        if os.name != "nt" or not all(supplied.values()):
            parser.error("Explicit native staging requires Windows and all five fixture/tool inputs.")
        for name, value in supplied.items():
            path = Path(value)
            if not path.is_absolute() or not (path.is_dir() if name == "crt_root" else path.is_file()):
                parser.error("Missing or non-absolute fixture/tool input: " + name)
        NativeStageTests = native_stage_tests(inputs)
        selected = ["NativeStageTests"]
        recipe = {name: getattr(inputs, name) for name in recipe_names}
        if any(recipe.values()):
            if not all(recipe.values()):
                parser.error("Recipe qualification requires all five explicit selected tool inputs.")
            for name, value in recipe.items():
                path = Path(value)
                if not path.is_absolute() or not (path.is_dir() if name == "vs" else path.is_file()):
                    parser.error("Missing explicit recipe tool input: " + name)
            NativeRecipeTests = native_recipe_tests(inputs)
            selected.append("NativeRecipeTests")
        unittest.main(argv=[sys.argv[0], *remaining], defaultTest=selected)
    else:
        if any(getattr(inputs, name) for name in recipe_names):
            parser.error("Recipe tools also require the five explicit PE fixture inputs.")
        unittest.main(argv=[sys.argv[0], *remaining])
