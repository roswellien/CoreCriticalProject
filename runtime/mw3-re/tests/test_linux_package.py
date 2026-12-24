"""Exercise AppImage staging without game media, a compiler or network access."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


RUNTIME = Path(__file__).resolve().parents[1]


class LinuxPackage(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.env = {key: value for key, value in os.environ.items() if not key.startswith("MW3_PKG_")}
        self.env["PATH"] = f"{self.root / 'bin'}:{self.env['PATH']}"
        for name in ("make-appimage.sh", "mw3.desktop", "corecritical.desktop"):
            self.file(f"tools/linux/{name}", (RUNTIME / "tools/linux" / name).read_text())
        for name in (
            "tools/linux/mw3.png", "tools/linux/README.txt", "tools/linux/appimage-runtime/NOTICE",
            "tools/windows/dist/THIRD-PARTY.txt", "assets/launcher/ui/image",
            "assets/launcher/badge_mw3.png", "assets/launcher/font.ttf", "assets/launcher/font_body.ttf",
            "assets/launcher/font-OFL.txt", "assets/launcher/click.wav", "assets/launcher/hover.wav",
            "assets/fonts/font.ttf", "assets/fonts/Liberation-OFL.txt", "assets/fonts/Anton-OFL.txt",
            "assets/setup-kit-settings.json", "third_party/rmlui/LICENSE.txt",
            "third_party/rmlui/Include/RmlUi/Core/Containers/LICENSE.txt",
        ):
            self.file(name, "authored fixture\n")
        for name in ("libavformat", "libavcodec", "libswscale", "libavutil"):
            self.file(f"prefix/lib/pkgconfig/{name}.pc")
        self.file("tools/linux/get_appimage_tools.sh", "touch tools-called\n")
        self.file("tools/deps/check_paths.py")
        self.file("extern/re-setup-kit/tools/files_manifest.py",
                  "import pathlib, sys\n"
                  "(pathlib.Path(sys.argv[1]) / 'rebuild-files.sha256').write_text("
                  "'  setup-kit-settings.json\\n  badge_mw3.png\\n')\n")
        self.file("bin/cmake", """#!/bin/sh
set -e
echo "$*" >> cmake.log
case "$1" in
  --build) dir=$2; shift 3; for exe do touch "$dir/$exe"; chmod +x "$dir/$exe"; done ;;
  *) while [ "$1" != -B ]; do shift; done; mkdir -p "$2" ;;
esac
""", executable=True)
        self.file("bin/git", "#!/bin/sh\necho test-revision\n", executable=True)
        self.file("deps/appimage-tools/linuxdeploy-x86_64.AppImage", """#!/bin/sh
set -e
app=$2; shift 2
while [ "$1" != -d ]; do shift; done
cp "$2" "$app"
""", executable=True)
        self.file("deps/appimage-tools/appimagetool-x86_64.AppImage",
                  "#!/bin/sh\nprintf 'fake image' > \"$4\"\n", executable=True)

    def file(self, name, content="", *, executable=False):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
        if executable:
            path.chmod(0o755)

    def package(self, **options):
        return subprocess.run(
            ["sh", "tools/linux/make-appimage.sh", "prefix", "deps"],
            cwd=self.root, env=self.env | options, text=True, capture_output=True, check=False,
        )

    def verify_staging(self, build_dir, expected_programs, desktop, entry):
        folder = self.root / build_dir / "AppDir"
        bin_dir = folder / "usr/bin"
        self.assertEqual({path.name for path in bin_dir.iterdir() if path.is_file()}, expected_programs)
        self.assertIn(f"Exec={entry}", (folder / desktop).read_text().splitlines())

    def test_corecritical_uses_native_entry_even_with_an_upstream_stem(self):
        self.file("build-linux-pkg/keep")
        result = self.package(MW3_PKG_CORECRITICAL="1", MW3_PKG_STEM="MW3-Rebuild")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue((self.root / "build-linux-pkg/keep").is_file())
        self.verify_staging("build-linux-corecritical-pkg", {"mw3", "mw3import"}, "corecritical.desktop", "mw3")
        commands = (self.root / "cmake.log").read_text()
        self.assertIn("-DMW3_PACKAGE=ON", commands)
        self.assertIn("-DMW3_CORE_CRITICAL_LINUX_PREVIEW=ON", commands)
        self.assertIn("-DMW3_CORE_CRITICAL_VULKAN=OFF", commands)
        self.assertIn("-DMW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES=ON", commands)
        self.assertNotIn("mw3launcher", commands)
        dist = self.root / "build-linux-corecritical-pkg/dist"
        image = dist / "CoreCritical.AppImage"
        expected = hashlib.sha256(image.read_bytes()).hexdigest()
        self.assertEqual((dist / "CoreCritical.AppImage.sha256").read_text(), f"{expected}  {image.name}\n")

    def test_upstream_default_and_standalone_entry_are_unchanged(self):
        for stem, entry, programs in (
            ("", "mw3launcher", {"mw3", "mw3import", "mw3launcher"}),
            ("Mech3", "mw3", {"mw3", "mw3import"}),
            ("MW3-alone", "mw3", {"mw3", "mw3import"}),
        ):
            with self.subTest(stem=stem):
                result = self.package(MW3_PKG_STEM=stem)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.verify_staging("build-linux-pkg", programs, "mw3.desktop", entry)
        self.assertNotIn("-DMW3_CORE_CRITICAL_LINUX_PREVIEW", (self.root / "cmake.log").read_text())

    def test_incompatible_modes_fail_before_download_or_build(self):
        for option in (
            "MW3_PKG_LAUNCHER_ONLY", "MW3_PKG_PM_BIN", "MW3_PKG_MW1_DIR", "MW3_PKG_NO_IMPORT",
            "MW3_PKG_KEEP_BUILD",
        ):
            with self.subTest(option=option):
                result = self.package(MW3_PKG_CORECRITICAL="1", **{option: "1"})
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("fresh standalone build", result.stderr)
        self.assertFalse((self.root / "tools-called").exists())
        self.assertFalse((self.root / "cmake.log").exists())


if __name__ == "__main__":
    unittest.main()
