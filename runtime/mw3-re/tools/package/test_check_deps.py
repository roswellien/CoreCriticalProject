"""Tests of tools/package/check_deps.py: a deps prefix that is writable and whose pkg-config files name it passes; a
read-only folder or file, a prefix moved after its build, or a .pc path outside it fails.

    python3 -I tools/package/test_check_deps.py
"""
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import check_deps  # noqa: E402


def make_prefix(path, named=None):
    """A small prefix at `path` as build_deps.sh leaves one: headers, a library, licenses and two .pc files naming
    `named` (default: `path` itself)."""
    named = str(named or path)
    for d in ("include/SDL3", "lib/pkgconfig", "share/pkgconfig", "share/licenses/SDL3"):
        (path / d).mkdir(parents=True, exist_ok=True)
    (path / "include/SDL3/SDL.h").write_text("/* */\n")
    (path / "lib/libSDL3.a").write_bytes(b"!<arch>\n")
    (path / "share/licenses/SDL3/LICENSE.txt").write_text("zlib\n")
    (path / "lib/pkgconfig/sdl3.pc").write_text(
        f"prefix={named}\nexec_prefix=${{prefix}}\nlibdir=${{exec_prefix}}/lib\nincludedir=${{prefix}}/include\n\n"
        "Name: sdl3\nVersion: 3.4.20\nLibs: -L${libdir} -lSDL3\nCflags: -I${includedir}\n")
    (path / "share/pkgconfig/zlib.pc").write_text(
        f"prefix={named}\nlibdir={named}/lib\nsharedlibdir={named}/lib\nincludedir={named}/include\n\n"
        "Name: zlib\nVersion: 1.3.1\nLibs: -L${libdir} -lz\n")
    return path


class CheckDeps(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())

    def tearDown(self):
        for top, dirs, files in os.walk(self.tmp):  # a test's read-only entries, writable again to remove them
            for p in [top] + [os.path.join(top, n) for n in dirs + files]:
                if not os.path.islink(p):
                    os.chmod(p, os.lstat(p).st_mode | stat.S_IWUSR)
        shutil.rmtree(self.tmp)

    def test_fresh_prefix_passes(self):
        self.assertEqual(check_deps.check(str(make_prefix(self.tmp / "prefix"))), [])

    def test_reached_through_a_link_passes(self):
        # build-deps linked into a worktree: the .pc files name the real folder, the build reads the link
        real = make_prefix(self.tmp / "real")
        (self.tmp / "link").symlink_to(real)
        self.assertEqual(check_deps.check(str(self.tmp / "link")), [])
        make_prefix(self.tmp / "real", named=self.tmp / "link")  # and the other way round
        self.assertEqual(check_deps.check(str(real)), [])

    def test_relocatable_pc_passes(self):
        p = make_prefix(self.tmp / "prefix")
        (p / "lib/pkgconfig/rel.pc").write_text("prefix=${pcfiledir}/../..\nlibdir=${prefix}/lib\n\nName: rel\n")
        self.assertEqual(check_deps.check(str(p)), [])

    def test_a_dangling_link_is_not_read_only(self):
        p = make_prefix(self.tmp / "prefix")
        (p / "lib/libgone.dylib").symlink_to("libgone.1.dylib")
        self.assertEqual(check_deps.check(str(p)), [])

    def test_read_only_folder_fails(self):
        p = make_prefix(self.tmp / "prefix")
        os.chmod(p / "share/licenses/SDL3", 0o555)  # as release-deps-182 was (dr-xr-xr-x)
        lines = check_deps.check(str(p))
        self.assertTrue(lines and "1 read-only" in lines[0], lines)
        self.assertIn("  share/licenses/SDL3", lines)

    def test_read_only_file_fails(self):
        p = make_prefix(self.tmp / "prefix")
        os.chmod(p / "share/licenses/SDL3/LICENSE.txt", 0o444)
        lines = check_deps.check(str(p))
        self.assertIn("  share/licenses/SDL3/LICENSE.txt", lines)

    def test_moved_prefix_fails(self):
        # built in one folder, then moved: the .pc files still name the first (deps182-restore -> release-deps-182)
        make_prefix(self.tmp / "built")
        os.rename(self.tmp / "built", self.tmp / "moved")
        lines = check_deps.check(str(self.tmp / "moved"))
        self.assertTrue(any("lib/pkgconfig/sdl3.pc: prefix=" in s and "not this folder" in s for s in lines), lines)
        self.assertTrue(any("share/pkgconfig/zlib.pc: prefix=" in s for s in lines), lines)
        self.assertTrue(any("zlib.pc: libdir=" in s and "outside" in s for s in lines), lines)
        # sdl3.pc's ${prefix}-relative lines follow its prefix= and aren't reported twice
        self.assertFalse(any("sdl3.pc: libdir" in s for s in lines), lines)

    def test_path_outside_fails(self):
        p = make_prefix(self.tmp / "prefix")
        (p / "lib/pkgconfig/brew.pc").write_text(f"prefix={p}\nlibdir=/opt/homebrew/lib\n\nName: brew\n")
        lines = check_deps.check(str(p))
        self.assertEqual([s for s in lines if s.startswith("  ")], ["  lib/pkgconfig/brew.pc: libdir=/opt/homebrew/lib "
                                                                    "is outside this folder"])

    def test_missing_prefix_fails(self):
        self.assertEqual(check_deps.check(str(self.tmp / "none")), [f"{self.tmp / 'none'}: no such folder"])

    def test_command_line(self):
        good = make_prefix(self.tmp / "good")
        make_prefix(self.tmp / "built")
        os.rename(self.tmp / "built", self.tmp / "bad")
        run = lambda *a: subprocess.run([sys.executable, "-I", str(HERE / "check_deps.py"), *map(str, a)],
                                        capture_output=True, text=True)
        r = run(good)
        self.assertEqual((r.returncode, r.stderr), (0, ""), r)
        self.assertIn("writable, pkg-config files name it", r.stdout)
        r = run(good, self.tmp / "bad")
        self.assertEqual(r.returncode, 1, r)
        self.assertIn("not this folder", r.stderr)
        self.assertEqual(run().returncode, 2)


if __name__ == "__main__":
    unittest.main()
