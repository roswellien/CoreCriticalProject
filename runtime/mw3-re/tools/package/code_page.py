"""Every program in a release's Windows packages carries the UTF-8 code page in its manifest (2026-11-29; the same
check as mech1-re's tools/build_package.py, copied as-is). Run on a release folder before old_names.py and sums.py:
each *-win64.zip's programs (the .exe files at the top of its folder: mw3.exe, mw3import.exe, mw3indeo.exe,
mw3pm.exe, mw1.exe) are read from the zip. A Setup.exe is Inno's own program, not checked: it carries the zip's files.

    python3 -I tools/package/code_page.py <folder>   exit 1, naming each program without it
"""
import re
import struct
import sys
import tempfile
import zipfile
from pathlib import Path


# The program's code page on Windows (2026-11-29). SDL gives every path as UTF-8 and the program reads those bytes in
# its ANSI code page; the manifest's activeCodePage makes that UTF-8 (Windows 10 1903 on). Without it a user or folder
# name outside the system's code page ("José" on some systems, any CJK name on most) is read wrong, and nothing else
# would notice: so every program in a Windows package must carry it, read from the PE's own manifest resource.
UTF8_CODE_PAGE = re.compile(rb"<activeCodePage\b[^>]*>\s*UTF-8\s*</activeCodePage>")


def pe_manifests(data):
    """The RT_MANIFEST resources (type 24) of a PE file's bytes, each as bytes; [] when it has none."""
    if data[:2] != b"MZ" or len(data) < 0x40:
        raise RuntimeError("Not a Windows program (no MZ header)")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise RuntimeError("Not a Windows program (no PE header)")
    sections, optional_size = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    directories = optional + (112 if magic == 0x20B else 96)
    rva = struct.unpack_from("<I", data, directories + 2 * 8)[0]  # the resource directory
    if not rva:
        return []
    table = optional + optional_size

    def offset(address):
        for i in range(sections):
            virtual_size, virtual, raw_size, raw = struct.unpack_from("<IIII", data, table + 40 * i + 8)
            if virtual <= address < virtual + max(virtual_size, raw_size):
                return raw + address - virtual
        raise RuntimeError("A resource outside the program's sections")

    base = offset(rva)

    def entries(at):
        named, ids = struct.unpack_from("<HH", data, base + at + 12)
        return [struct.unpack_from("<II", data, base + at + 16 + 8 * i) for i in range(named + ids)]

    found = []
    for kind, names in entries(0):
        if kind != 24 or not names & 0x80000000:
            continue
        for _, languages in entries(names & 0x7FFFFFFF):
            if not languages & 0x80000000:
                continue
            for _, leaf in entries(languages & 0x7FFFFFFF):
                if not leaf & 0x80000000:
                    address, size = struct.unpack_from("<II", data, base + leaf)
                    start = offset(address)
                    found.append(data[start:start + size])
    return found


def check_utf8_code_pages(folder):
    """Every program (.exe) in a Windows package's folder carries the UTF-8 code page in its manifest."""
    programs = sorted(f for f in Path(folder).iterdir() if f.suffix.lower() == ".exe")
    if not programs:
        raise RuntimeError(f"No program in {folder}")
    without = [p.name for p in programs if not any(UTF8_CODE_PAGE.search(m) for m in pe_manifests(p.read_bytes()))]
    if without:
        raise RuntimeError("No UTF-8 code page in the manifest of " + ", ".join(without) +
                           " (a user or folder name outside the system's code page would be read wrong)")
    print("UTF-8 code page: " + ", ".join(p.name for p in programs))


def check_release_folder(folder):
    """check_utf8_code_pages on each *-win64.zip in `folder`: its top folder's programs, read from the zip."""
    zips = sorted(Path(folder).glob("*-win64.zip"))
    if not zips:
        raise RuntimeError(f"No Windows package (*-win64.zip) in {folder}")
    for z in zips:
        with zipfile.ZipFile(z) as archive, tempfile.TemporaryDirectory() as out:
            for name in archive.namelist():
                parts = name.split("/")
                if len(parts) == 2 and parts[1].lower().endswith(".exe"):
                    (Path(out) / parts[1]).write_bytes(archive.read(name))
            print(z.name + ":")
            try:
                check_utf8_code_pages(out)
            except RuntimeError as e:
                raise RuntimeError(f"{z.name}: {e}") from None


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: code_page.py <release folder>")
    try:
        check_release_folder(sys.argv[1])
    except RuntimeError as e:
        sys.exit(str(e))
