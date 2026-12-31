"""Unit tests for static binary .blend DNA dependency scanning (no Blender execution)."""

from __future__ import annotations

import gzip
import os
import struct
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

MOD_TOOLS = Path(__file__).resolve().parents[1]
if str(MOD_TOOLS) not in sys.path:
    sys.path.insert(0, str(MOD_TOOLS))

from donor_blend_scan import BlendScanError, ZSTD_MAGIC, scan_blend_dependencies


def _pad4(buf: bytearray) -> None:
    while len(buf) % 4 != 0:
        buf.append(0)


def _build_sdna(endian: str = "<") -> bytes:
    """Build a minimal valid DNA1 block defining Library and Image structs."""
    names = [b"filepath[256]", b"*packedfile"]
    types = [b"char", b"void", b"Library", b"Image"]
    tlen = [1, 8, 256, 264]
    # Struct 0: Library { char filepath[256]; }
    # Struct 1: Image { char filepath[256]; void *packedfile; }
    out = bytearray(b"SDNA")
    out.extend(b"NAME")
    out.extend(struct.pack(f"{endian}I", len(names)))
    for name in names:
        out.extend(name + b"\x00")
    _pad4(out)
    out.extend(b"TYPE")
    out.extend(struct.pack(f"{endian}I", len(types)))
    for typ in types:
        out.extend(typ + b"\x00")
    _pad4(out)
    out.extend(b"TLEN")
    out.extend(struct.pack(f"{endian}{len(tlen)}H", *tlen))
    _pad4(out)
    out.extend(b"STRC")
    out.extend(struct.pack(f"{endian}I", 2))
    # Library: type_idx=2, 1 field: (char=0, filepath[256]=0)
    out.extend(struct.pack(f"{endian}HHHH", 2, 1, 0, 0))
    # Image: type_idx=3, 2 fields: (char=0, filepath[256]=0), (void=1, *packedfile=1)
    out.extend(struct.pack(f"{endian}HHHHHH", 3, 2, 0, 0, 1, 1))
    return bytes(out)


def _build_blend_bytes(
    *,
    libraries: list[str] = (),
    images: list[tuple[str, bool]] = (),
    large_header: bool = False,
    version: str = "402",
) -> bytes:
    """Construct an authored synthetic .blend binary with classic or 5.x header."""
    endian = "<"
    out = bytearray()
    if large_header:
        ver4 = version.rjust(4, "0")[:4].encode("ascii")
        out.extend(b"BLENDER17-01v" + ver4)
    else:
        ver3 = version.rjust(3, "0")[:3].encode("ascii")
        out.extend(b"BLENDER-v" + ver3)

    def add_block(code: bytes, sdna_index: int, payload: bytes, count: int = 1) -> None:
        if large_header:
            out.extend(struct.pack(f"{endian}4sIQQQ", code, sdna_index, 0x1000, len(payload), count))
        else:
            out.extend(struct.pack(f"{endian}4sIQII", code, len(payload), 0x1000, sdna_index, count))
        out.extend(payload)

    for lib_path in libraries:
        raw = lib_path.encode("utf-8")[:255].ljust(256, b"\x00")
        add_block(b"LI\x00\x00", 0, raw)

    for img_path, is_packed in images:
        raw_path = img_path.encode("utf-8")[:255].ljust(256, b"\x00")
        packed_ptr = struct.pack(f"{endian}Q", 0xDEADBEEF if is_packed else 0)
        add_block(b"IM\x00\x00", 1, raw_path + packed_ptr)

    add_block(b"DNA1", 0, _build_sdna(endian))
    add_block(b"ENDB", 0, b"", count=0)
    return bytes(out)


class DonorBlendScanTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_scans_classic_and_blender5_headers_with_nested_libraries_and_textures(self) -> None:
        tex = self.root / "textures" / "armor.png"
        tex.parent.mkdir()
        tex.write_bytes(b"PNG-placeholder")

        sub_blend = self.root / "parts" / "arm.blend"
        sub_blend.parent.mkdir()
        sub_blend.write_bytes(_build_blend_bytes(images=[("//../textures/armor.png", False)]))

        # Direct relative inside approved root: nested library references its own subdir texture.
        nested_tex = self.root / "parts" / "arm_albedo.png"
        nested_tex.write_bytes(b"PNG-arm")
        sub_blend.write_bytes(_build_blend_bytes(images=[("//arm_albedo.png", False)]))

        for large in (False, True):
            with self.subTest(large_header=large):
                main_blend = self.root / ("mech5.blend" if large else "mech4.blend")
                main_blend.write_bytes(
                    _build_blend_bytes(
                        libraries=["//parts/arm.blend"],
                        images=[("//textures/armor.png", False), ("//packed.png", True)],
                        large_header=large,
                        version="0502" if large else "402",
                    )
                )
                result = scan_blend_dependencies(main_blend)
                rels = sorted(dep.relative_path for dep in result.dependencies)
                self.assertEqual(rels, ["parts/arm.blend", "parts/arm_albedo.png", "textures/armor.png"])
                self.assertEqual(result.packed_image_count, 1)
                self.assertEqual(result.compression, "none")

    def test_scans_gzip_compressed_blend(self) -> None:
        tex = self.root / "paint.png"
        tex.write_bytes(b"PNG-data")
        blend = self.root / "compressed.blend"
        blend.write_bytes(gzip.compress(_build_blend_bytes(images=[("//paint.png", False)])))
        result = scan_blend_dependencies(blend)
        self.assertEqual(result.compression, "gzip")
        self.assertEqual([d.relative_path for d in result.dependencies], ["paint.png"])

    def test_fails_closed_on_zstd_and_malformed_headers(self) -> None:
        zstd_blend = self.root / "zstd.blend"
        zstd_blend.write_bytes(ZSTD_MAGIC + b"\x00" * 32)
        with self.assertRaisesRegex(BlendScanError, "zstd"):
            scan_blend_dependencies(zstd_blend)

        bad_magic = self.root / "bad.blend"
        bad_magic.write_bytes(b"NOTABLEND0000000")
        with self.assertRaisesRegex(BlendScanError, "Unrecognized"):
            scan_blend_dependencies(bad_magic)

        truncated = self.root / "trunc.blend"
        truncated.write_bytes(b"BLENDER-v402" + b"DATA")
        with self.assertRaisesRegex(BlendScanError, "Truncated"):
            scan_blend_dependencies(truncated)

        no_dna = self.root / "nodna.blend"
        no_dna.write_bytes(b"BLENDER-v402" + struct.pack("<4sIQII", b"ENDB", 0, 0, 0, 0))
        with self.assertRaisesRegex(BlendScanError, "DNA1"):
            scan_blend_dependencies(no_dna)

    def test_refuses_traversal_absolute_unc_and_cycles(self) -> None:
        outside = self.root / "outside.png"
        outside.write_bytes(b"secret")
        sub = self.root / "sub"
        sub.mkdir()

        cases = [
            ("traversal", "//../outside.png", "traversal"),
            ("absolute_win", "C:/Windows/win.ini", "Absolute"),
            ("absolute_posix", "/etc/passwd", "Absolute"),
            ("unc", r"\\server\share\tex.png", "UNC"),
            ("url", "https://example.com/tex.png", "Network"),
        ]
        for name, ref, pattern in cases:
            with self.subTest(case=name):
                blend = sub / f"{name}.blend"
                blend.write_bytes(_build_blend_bytes(images=[(ref, False)]))
                with self.assertRaisesRegex(BlendScanError, pattern):
                    scan_blend_dependencies(blend)

        # Cycle detection between two linked libraries.
        a_blend = self.root / "a.blend"
        b_blend = self.root / "b.blend"
        a_blend.write_bytes(_build_blend_bytes(libraries=["//b.blend"]))
        b_blend.write_bytes(_build_blend_bytes(libraries=["//a.blend"]))
        with self.assertRaisesRegex(BlendScanError, "Cyclic"):
            scan_blend_dependencies(a_blend)

    def test_refuses_dependency_case_collision(self) -> None:
        tex_dir = self.root / "tex"
        tex_dir.mkdir()
        (tex_dir / "Armor.png").write_bytes(b"PNG-case")
        colliding_blend = self.root / "case_collide.blend"
        colliding_blend.write_bytes(
            _build_blend_bytes(
                images=[("//tex/Armor.png", False), ("//tex/armor.png", False)]
            )
        )
        with self.assertRaisesRegex(BlendScanError, "Case collision"):
            scan_blend_dependencies(colliding_blend)

    def test_dna_and_block_reservations_and_unknown_version(self):
        fixture = self.root / "bounded.blend"
        fixture.write_bytes(_build_blend_bytes())
        with mock.patch("donor_blend_scan.MAX_DNA_TOTAL_FIELDS", 1):
            with self.assertRaisesRegex(BlendScanError, "total field budget"):
                scan_blend_dependencies(fixture)
        with mock.patch("donor_blend_scan.MAX_BLOCKS", 1):
            with self.assertRaisesRegex(BlendScanError, "Block count"):
                scan_blend_dependencies(fixture)
        malformed_count = bytearray(_build_blend_bytes(libraries=["//missing.blend"]))
        struct.pack_into("<I", malformed_count, 12 + 20, 0)
        fixture.write_bytes(malformed_count)
        with self.assertRaisesRegex(BlendScanError, "dependency block array"):
            scan_blend_dependencies(fixture)
        fixture.write_bytes(_build_blend_bytes().replace(b"402", b"999", 1))
        with self.assertRaisesRegex(BlendScanError, "Unsupported.*version"):
            scan_blend_dependencies(fixture)


if __name__ == "__main__":
    unittest.main()
