"""Linux disc-to-1.2 checks with small authored CAB/InstallShield fixtures.

Requires a C++17 compiler and libarchive development headers (override with
CPPFLAGS/LDFLAGS). Never reads or downloads a game or runs a patch executable.
"""
import hashlib
import json
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import unittest


RUNTIME = Path(__file__).resolve().parents[1]
KIT = RUNTIME / "extern/re-kit"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def installshield(files):
    """Build a stored InstallShield 5 header/data pair."""
    header = bytearray(112)
    desc, table = 32, 112
    header[:4] = b"ISc("
    struct.pack_into("<I", header, 4, 0x01005000)
    struct.pack_into("<I", header, 12, desc)
    struct.pack_into("<I", header, desc + 12, table - desc)
    struct.pack_into("<I", header, desc + 28, 1)
    struct.pack_into("<I", header, desc + 40, len(files))
    header.extend(bytes(4 * (len(files) + 1)))
    cab = bytearray(b"fixture\0")
    directory = len(header) - table
    header.extend(b"zbd\0")
    struct.pack_into("<I", header, table, directory)
    for index, (name, data) in enumerate(files.items()):
        name_offset = len(header) - table
        header.extend(name.encode() + b"\0")
        descriptor = len(header)
        struct.pack_into("<I", header, table + 4 * (index + 1), descriptor - table)
        header.extend(bytes(58))
        struct.pack_into("<IIHII", header, descriptor, name_offset, 0, 0, len(data), len(data))
        struct.pack_into("<I", header, descriptor + 38, len(cab))
        header[descriptor + 42:descriptor + 58] = hashlib.md5(data, usedforsecurity=False).digest()
        cab.extend(data)
    return bytes(header), bytes(cab)


def microsoft_cabinet(files):
    """A single uncompressed Microsoft CAB folder with two small entries."""
    data = b"".join(files.values())
    entries = bytearray()
    offset = 0
    for name, content in files.items():
        entries.extend(struct.pack("<IIHHHH", len(content), offset, 0, 0, 0, 0x20))
        entries.extend(name.encode() + b"\0")
        offset += len(content)
    block = struct.pack("<IHH", 0, len(data), len(data)) + data
    folder_offset = 44 + len(entries)
    header = struct.pack("<4sIIIIIBBHHHHH", b"MSCF", 0, folder_offset + len(block), 0, 44, 0, 3, 1, 1, len(files), 0, 0, 0)
    return header + struct.pack("<IHH", folder_offset, 1, 0) + entries + block


def file_pin(component, name, data):
    return {"source": f"{component}/zbd/{name}", "target": f"zbd/{name}", "bytes": len(data), "sha256": sha(data)}


class LinuxRetail(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.root = Path(temp.name)
        base = {"reader.zbd": b"base reader", "soundsH.zbd": b"sound bank"}
        patch = {"reader.zbd": b"patched reader", "new.zbd": b"new mission data"}
        base_hdr, base_cab = installshield(base)
        patch_hdr, patch_cab = installshield(patch)
        wrapper = microsoft_cabinet({r"\Disk1\DATA1.HDR": patch_hdr, "Disk1\\DATA1.CAB": patch_cab})
        prefix = b"MZtest fixture; never an executable\0"
        official = prefix + wrapper
        profile = {
            "profile": "mw3-us-1-2-retail", "baseCabinet": sha(base_cab), "baseHeader": sha(base_hdr),
            "patchPackage": sha(official), "patchCabinet": sha(patch_cab), "patchHeader": sha(patch_hdr),
            "patchWrapperCabinet": sha(wrapper), "patchWrapperOffset": len(prefix), "patchWrapperBytes": len(wrapper),
            "baseFiles": [
                file_pin("Database_Files", "reader.zbd", base["reader.zbd"]),
                file_pin("Sound_High_Fidelity", "soundsH.zbd", base["soundsH.zbd"]),
            ],
            "patchFiles": [file_pin("Patch_Files", name, data) for name, data in patch.items()],
        }
        (cls.root / "linux_retail_manifest.inc").write_text(f'R"fixture({json.dumps(profile)})fixture"\n')
        cls.disc = cls.root / "disc"
        cls.disc.mkdir()
        (cls.disc / "DATA1.HDR").write_bytes(base_hdr)
        (cls.disc / "DATA1.CAB").write_bytes(base_cab)
        cls.patch = cls.root / "fixture-patch.exe"
        cls.patch.write_bytes(official)
        cls.binary = cls.root / "retail-check"
        harness = cls.root / "main.cpp"
        harness.write_text(r'''
#include <cstdio>
#include <string>
#include "mech3/disc_install.h"
#include "mech3/linux_retail.h"

int main(int argc, char** argv) {
  if (argc == 3 && std::string(argv[1]) == "verify") {
    std::string error;
    if (mech3::linux_retail::verify_install(argv[2], &error)) return 0;
    std::fprintf(stderr, "%s\n", error.c_str());
    return 1;
  }
  if (argc != 5) return 2;
  const auto r = mech3::install_from_disc(argv[1], argv[2], argv[3], {},
      [mode = std::string(argv[4])](const std::string& stage, double, const std::string&) { return stage != mode; });
  if (!r.ok) std::fprintf(stderr, "%s\n", r.error.c_str());
  return r.ok && r.version == "1.2" ? 0 : 1;
}
''')
        sources = [
            harness, RUNTIME / "src/mech3/linux_retail.cpp", RUNTIME / "src/mech3/disc_install.cpp",
            RUNTIME / "src/gamez/zutil/zutl_json.cpp", RUNTIME / "src/gamez/zutil/zutl_zar.cpp",
            RUNTIME / "src/upgrades/reference/reference.cpp",
            *(KIT / f"src/{unit}.cpp" for unit in ("disc", "cue_audio", "hash", "installshield", "zip", "cue", "nrg")),
        ]
        c_obj = cls.root / "tinfl.o"
        subprocess.run(
            [*shlex.split(os.environ.get("CC", "cc")), "-c", KIT / "third_party/miniz/miniz_tinfl.c", "-o", c_obj], check=True
        )
        subprocess.run([
            *shlex.split(os.environ.get("CXX", "c++")), "-std=c++17", "-DMW3_CORE_CRITICAL_LINUX_PREVIEW=1",
            "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", "-o", cls.binary,
            f"-I{RUNTIME / 'src'}", f"-I{KIT / 'include'}", f"-I{KIT / 'third_party'}", f"-I{cls.root}",
            *shlex.split(os.environ.get("CPPFLAGS", "")), *sources, c_obj,
            *shlex.split(os.environ.get("LDFLAGS", "-larchive")),
        ], check=True)

    def run_install(self, target, patch=None, stage="", disc=None):
        return subprocess.run(
            [self.binary, disc or self.disc, target, self.patch if patch is None else patch, stage],
            text=True, capture_output=True, check=False,
        )

    def test_install_and_adopt_stock_12(self):
        target = self.root / "valid"
        result = self.run_install(target)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((target / "zbd/reader.zbd").read_bytes(), b"patched reader")
        self.assertEqual((target / "zbd/new.zbd").read_bytes(), b"new mission data")
        self.assertFalse((target / self.patch.name).exists())
        accepted = subprocess.run([self.binary, "verify", target], check=False)
        self.assertEqual(accepted.returncode, 0)
        (target / "zbd/reader.zbd").write_bytes(b"base reader")
        self.assertNotEqual(subprocess.run([self.binary, "verify", target], capture_output=True, check=False).returncode, 0)

    def test_repeat_preserves_existing_install(self):
        target = self.root / "repeat"
        self.assertEqual(self.run_install(target).returncode, 0)
        (target / "keep.txt").write_text("existing user's file")
        result = self.run_install(target)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("already exists", result.stderr)
        self.assertEqual((target / "keep.txt").read_text(), "existing user's file")

    def test_missing_wrong_patch_or_cancel_does_not_publish(self):
        wrong = self.root / "wrong.exe"
        wrong.write_bytes(self.patch.read_bytes()[:-1] + b"X")
        target = self.root / "not-published"
        for patch, stage in (("", ""), (wrong, ""), (None, "Finishing")):
            result = self.run_install(target, patch, stage)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(target.exists())
            self.assertFalse(list(self.root.glob(".corecritical-install-*")))

    def test_wrong_disc_is_rejected_before_install(self):
        disc = self.root / "wrong-disc"
        disc.mkdir()
        (disc / "DATA1.HDR").write_bytes((self.disc / "DATA1.HDR").read_bytes())
        (disc / "DATA1.CAB").write_bytes((self.disc / "DATA1.CAB").read_bytes() + b"changed")
        target = self.root / "wrong-disc-install"
        result = self.run_install(target, disc=disc)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("disc cabinet does not match", result.stderr)
        self.assertFalse(target.exists())

    def test_two_installers_never_replace_each_other(self):
        target = self.root / "concurrent"
        command = [self.binary, self.disc, target, self.patch, ""]
        with subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as first:
            second = subprocess.run(command, capture_output=True, check=False)
            self.assertEqual(sorted((first.wait(), second.returncode)), [0, 1])
        self.assertEqual((target / "zbd/reader.zbd").read_bytes(), b"patched reader")


if __name__ == "__main__":
    unittest.main()
