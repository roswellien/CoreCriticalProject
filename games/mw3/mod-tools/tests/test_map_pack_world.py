"""Call-time archive paths and transactional converter outputs, using authored ZIPs."""

import importlib
import json
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor import config
from editor.core import extract_assets_3d, formats


class ConversionPaths(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.tools = self.root / "converters"
        self.tools.mkdir()
        for executable in ("unzbd.exe", "rezbd.exe"):
            (self.tools / executable).write_bytes(b"authored converter placeholder")
        self.source = self.root / "input.zbd"
        self.source.write_bytes(b"authored archive placeholder")

    def convert(self, command, **kwargs):
        self.assertEqual(Path(command[0]).parent, self.tools)
        destination = Path(command[-1])
        if command[2] == "interp":
            destination.write_text('[{"name":"c1.gs","lines":["Quit"]}]')
        elif Path(command[0]).name == "rezbd.exe":
            destination.write_bytes(b"packed")
        else:
            with zipfile.ZipFile(destination, "w") as archive:
                filename = "recon.png" if command[2] == "textures" else "nodes.json"
                archive.writestr(filename, b"authored data")
        return subprocess.CompletedProcess(command, 0, "", "")

    def test_imports_do_not_read_settings(self):
        with mock.patch.object(config, "load_settings", side_effect=PermissionError("settings")):
            importlib.reload(formats)
            importlib.reload(extract_assets_3d)

    def test_every_conversion_uses_explicit_tools(self):
        with mock.patch.object(formats.subprocess, "run", side_effect=self.convert):
            for kind in ("reader", "gamez"):
                folder = self.root / kind
                unpack = getattr(formats, f"unpack_{kind}_zbd")
                pack = getattr(formats, f"pack_{kind}_zbd")
                unpack(self.source, folder, mech3ax_dir=self.tools)
                self.assertEqual((folder / "nodes.json").read_bytes(), b"authored data")
                output = self.root / f"{kind}.zbd"
                pack(folder, output, mech3ax_dir=self.tools)
                self.assertEqual(output.read_bytes(), b"packed")
            image = self.root / "recon.png"
            self.assertTrue(formats.extract_single_texture(
                self.source, "recon", image, mech3ax_dir=self.tools
            ))
            self.assertEqual(image.read_bytes(), b"authored data")

    def test_default_tools_are_resolved_again_for_each_call(self):
        with mock.patch.object(formats, "tool_directory", return_value=self.tools) as lookup:
            self.assertTrue(formats.verify_tools_available())
            (self.tools / "unzbd.exe").unlink()
            self.assertFalse(formats.verify_tools_available())
            self.assertEqual(lookup.call_count, 2)

    def test_missing_converter_names_executable_and_folder(self):
        for executable, function in (
            ("unzbd.exe", formats.unpack_reader_zbd),
            ("rezbd.exe", formats.pack_gamez_zbd),
        ):
            with self.subTest(executable=executable):
                (self.tools / executable).unlink()
                with self.assertRaises(FileNotFoundError) as caught:
                    function(self.source, self.root / "out", mech3ax_dir=self.tools)
                self.assertIn(executable, str(caught.exception))
                self.assertIn(str(self.tools), str(caught.exception))

    def test_interp_is_json_and_uses_mw_interp(self):
        output = self.root / "interp.json"
        with mock.patch.object(formats.subprocess, "run", side_effect=self.convert) as run:
            result = formats.unpack_interp_zbd(self.source, output, mech3ax_dir=self.tools)
        self.assertEqual(result, output)
        self.assertEqual(run.call_args.args[0][1:3], ["mw", "interp"])
        self.assertNotEqual(run.call_args.args[0][-1], str(output))
        self.assertEqual(json.loads(output.read_text())[0]["name"], "c1.gs")

    def test_failed_conversions_preserve_existing_outputs(self):
        def fail(command, **kwargs):
            Path(command[-1]).write_bytes(b"partial")
            return subprocess.CompletedProcess(command, 1, "", "authored failure")

        with mock.patch.object(formats.subprocess, "run", side_effect=fail):
            for kind in ("reader", "gamez"):
                unpack = getattr(formats, f"unpack_{kind}_zbd")
                pack = getattr(formats, f"pack_{kind}_zbd")
                folder = self.root / kind
                with self.assertRaises(RuntimeError):
                    unpack(self.source, folder, mech3ax_dir=self.tools)
                self.assertFalse(folder.exists())
                folder.mkdir()
                (folder / "own.txt").write_bytes(b"keep")
                with self.assertRaises(RuntimeError):
                    unpack(self.source, folder, mech3ax_dir=self.tools)
                self.assertEqual(list(folder.iterdir()), [folder / "own.txt"])
                output = self.root / f"{kind}.zbd"
                output.write_bytes(b"previous")
                with self.assertRaises(RuntimeError):
                    pack(folder, output, mech3ax_dir=self.tools)
                self.assertEqual(output.read_bytes(), b"previous")
            output = self.root / "interp.json"
            for existing in (False, True):
                if existing:
                    output.write_bytes(b"previous")
                with self.assertRaises(RuntimeError):
                    formats.unpack_interp_zbd(self.source, output, mech3ax_dir=self.tools)
                if existing:
                    self.assertEqual(output.read_bytes(), b"previous")
                else:
                    self.assertFalse(output.exists())

    def test_bad_zip_does_not_leave_partial_folder_or_overwrite_own_files(self):
        def broken_archive(command, **kwargs):
            with zipfile.ZipFile(command[-1], "w") as archive:
                archive.writestr("own.txt", "replacement")
                archive.writestr("../escape.txt", "escape")
            return subprocess.CompletedProcess(command, 0, "", "")

        folder = self.root / "extracted"
        folder.mkdir()
        (folder / "own.txt").write_text("original")
        with mock.patch.object(formats.subprocess, "run", side_effect=broken_archive):
            with self.assertRaises(ValueError):
                formats.unpack_gamez_zbd(self.source, folder, mech3ax_dir=self.tools)
        self.assertEqual((folder / "own.txt").read_text(), "original")
        self.assertFalse((self.root / "escape.txt").exists())


if __name__ == "__main__":
    unittest.main()
