import hashlib
import json
import os
import subprocess
import sys
import unittest
import tempfile
import zipfile
from pathlib import Path
from unittest import mock

from editor.config import (
    is_game_installed,
    game_directory,
    tool_directory,
    detect_game_directory,
)
import package_studio as packager
from package_studio import package_studio

MECH3AX_FILES = (
    "unzbd.exe", "rezbd.exe", "LICENSE", "README.md", "source.zip", "LIBRARY-NOTICES.txt",
)


def authored_mech3ax(root):
    """A complete Mech3AX folder of authored stand-ins, and pins that match it."""
    folder = root / "mech3ax"
    folder.mkdir()
    for name in MECH3AX_FILES:
        (folder / name).write_bytes(f"authored {name}".encode())
    (folder / "NOTICE.txt").write_bytes(packager.mech3ax_package.NOTICE.read_bytes())
    digests = {name: hashlib.sha256((folder / name).read_bytes()).hexdigest()
               for name in MECH3AX_FILES}
    pins = json.loads(packager.mech3ax_package.PINS.read_text(encoding="utf-8"))
    for entry in pins["files"]:
        entry["sha256"] = digests[entry["name"]]
    for key, name in (("source_zip", "source.zip"), ("library_notices", "LIBRARY-NOTICES.txt")):
        pins[key] = {"name": name, "sha256": digests[name]}
    pins_path = root / "mech3ax.json"
    pins_path.write_text(json.dumps(pins), encoding="utf-8")
    return folder, pins_path


class TestPackager(unittest.TestCase):
    def test_config_paths(self):
        # Tool directory should exist and have unzbd.exe
        tdir = tool_directory()
        self.assertTrue((tdir / "unzbd.exe").is_file(), f"unzbd.exe missing in {tdir}")
        self.assertTrue((tdir / "rezbd.exe").is_file(), f"rezbd.exe missing in {tdir}")

        # Game directory check
        gdir = game_directory()
        self.assertTrue(gdir.is_dir())
        self.assertTrue(is_game_installed())

    def test_package_studio_lightweight(self):
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td) / "out"
            tools, pins = authored_mech3ax(Path(td))
            with mock.patch.object(packager, "tool_directory", return_value=tools):
                zip_path = package_studio(mode="lightweight", version="9.9.9", output_dir=out_dir,
                                          mech3ax_pins=pins)
            self.assertTrue(zip_path.is_file())

            # Check contents of the zip
            with zipfile.ZipFile(zip_path, "r") as z:
                names = z.namelist()
                self.assertTrue(any("Launch-Mod-Studio.cmd" in n for n in names))
                self.assertTrue(any("run_studio.py" in n for n in names))
                for tool_file in (*MECH3AX_FILES, "NOTICE.txt"):
                    self.assertTrue(any(n.endswith("bin/" + tool_file) for n in names), tool_file)
                self.assertTrue(any("editor/web/index.html" in n for n in names))
                self.assertTrue(any("README.txt" in n for n in names))

    def test_extracted_package_finds_its_own_programs(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td).resolve()
            tools, pins = authored_mech3ax(root)
            with mock.patch.object(packager, "tool_directory", return_value=tools):
                zip_path = package_studio(mode="lightweight", version="9.9.9",
                                          output_dir=root / "out", mech3ax_pins=pins)
            with zipfile.ZipFile(zip_path) as package:
                package.extractall(root / "extracted")
            (extracted,) = (root / "extracted").iterdir()
            environment = {**os.environ, "MW34_MOD_TOOLS_CONFIG": str(root / "no-settings.json")}
            found = subprocess.run(
                [sys.executable, "-B", "-c",
                 "from editor.config import tool_directory; print(tool_directory())"],
                cwd=extracted, env=environment, capture_output=True, text=True, check=True)
            self.assertEqual(Path(found.stdout.strip()), extracted / "bin")

    def test_programs_without_licence_notices_or_source_are_refused(self):
        for missing in ("LICENSE", "NOTICE.txt", "LIBRARY-NOTICES.txt", "source.zip"):
            with self.subTest(missing=missing), tempfile.TemporaryDirectory() as td:
                out_dir = Path(td) / "out"
                tools, pins = authored_mech3ax(Path(td))
                (tools / missing).unlink()
                with mock.patch.object(packager, "tool_directory", return_value=tools):
                    with self.assertRaisesRegex(ValueError, "licence, notices and source"):
                        package_studio(mode="lightweight", version="9.9.9", output_dir=out_dir,
                                       mech3ax_pins=pins)
                self.assertFalse(out_dir.exists())


if __name__ == "__main__":
    unittest.main()
