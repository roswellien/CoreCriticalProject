"""Static binary .blend DNA dependency scanner without executing Blender.

Scans classic 12-byte and Blender 5.x 17-byte .blend headers (uncompressed or
gzip-compressed), parses the DNA1 SDNA structure table, and extracts external
file references from Library, Image, Sound, Text, VFont, MovieClip, CacheFile
and Volume data blocks. Nested linked .blend libraries are scanned recursively
with cycle detection and depth/count bounds.

Unsupported compression (for example zstd when no local decoder is present),
malformed headers, missing DNA1/ENDB blocks, path escapes, absolute external
paths, UNC/network paths, symlinks/reparse points and case collisions all fail
closed before Blender is ever launched. Script and driver execution safety
relies on launching Blender with `--disable-autoexec --factory-startup
--offline-mode`; the known-modifier/driver struct check below is additional
defense in depth.
"""

from __future__ import annotations

import dataclasses
import gzip
import os
import re
import stat
import struct
from pathlib import Path

from mech_model_converter.data import Budget, ConversionError

MAX_BLEND_FILE_BYTES = 512 * 1024 * 1024
MAX_DECOMPRESSED_BYTES = 512 * 1024 * 1024
MAX_LIBRARY_DEPTH = 16
MAX_DEPENDENCY_FILES = 4096
MAX_BLOCKS = 262_144
MAX_DNA_STRUCTS = 65_536
MAX_DNA_FIELDS = 16_384
MAX_DNA_TOTAL_FIELDS = 262_144

GZIP_MAGIC = b"\x1f\x8b"
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"
BLEND_MAGIC = b"BLENDER"

URL_SCHEME_RE = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*://")
WINDOWS_DRIVE_RE = re.compile(r"^[A-Za-z]:")
WINDOWS_RESERVED_DEVICE_NAMES = frozenset(
    {"CON", "PRN", "AUX", "NUL"}
    | {f"COM{index}" for index in range(1, 10)}
    | {f"LPT{index}" for index in range(1, 10)}
)

# Structs and their string fields that can reference external files on disk.
EXTERNAL_PATH_STRUCTS: dict[str, tuple[str, ...]] = {
    "Library": ("filepath", "name"),
    "Image": ("filepath", "name"),
    "Sound": ("filepath", "name"),
    "Text": ("filepath",),
    "VFont": ("filepath", "name"),
    "MovieClip": ("filepath", "name"),
    "CacheFile": ("filepath",),
    "Volume": ("filepath",),
}

BLOCK_CODE_TO_KIND: dict[bytes, str] = {
    b"LI": "library",
    b"IM": "image",
    b"SO": "sound",
    b"TX": "text",
    b"VF": "font",
    b"MC": "movieclip",
    b"CF": "cachefile",
    b"VO": "volume",
}


class BlendScanError(ValueError):
    """Raised when a .blend file or its dependency tree fails static security checks."""

    def __init__(self, context: str, message: str) -> None:
        super().__init__(f"{context}: {message}")
        self.context = context
        self.detail = message


@dataclasses.dataclass(frozen=True)
class BlendDependency:
    """One validated local file referenced by a .blend file or nested library."""

    source_path: Path
    relative_path: str
    kind: str
    owner_blend: Path


@dataclasses.dataclass(frozen=True)
class BlendScanResult:
    """Result of statically scanning a .blend file and its nested libraries."""

    blend_version: str
    compression: str
    root_path: Path
    dependencies: tuple[BlendDependency, ...]
    packed_image_count: int
    notes: tuple[str, ...]


@dataclasses.dataclass(frozen=True)
class _BlendHeader:
    pointer_size: int
    endian: str
    version: str
    header_size: int
    large_bhead: bool


@dataclasses.dataclass(frozen=True)
class _Block:
    code: bytes
    size: int
    old_ptr: int
    sdna_index: int
    count: int
    data_offset: int


@dataclasses.dataclass(frozen=True)
class _DnaField:
    name: str
    type_name: str
    offset: int
    byte_size: int
    is_pointer: bool
    array_len: int


def is_reparse_or_link(path: Path) -> bool:
    """Return True if path itself is a symlink or Windows reparse point/junction."""
    try:
        info = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(info.st_mode):
        return True
    file_attributes = getattr(info, "st_file_attributes", 0)
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400)
    return bool(file_attributes & reparse_flag)


def require_ordinary_local_file(path: Path, context: str) -> Path:
    """Verify path is an absolute local ordinary file with no links/reparse points."""
    text = str(path)
    normalized = text.replace("\\", "/")
    if not path.is_absolute() or normalized.startswith("//") or text.startswith("\\\\"):
        raise BlendScanError(context, f"Path must be an ordinary local path: {text}")
    if any(ord(ch) < 32 for ch in text):
        raise BlendScanError(context, "Path contains control characters.")

    # Walk every existing ancestor from the root to catch symlinks or junctions.
    current = Path(path.anchor)
    for part in path.parts[1:]:
        current = current / part
        if is_reparse_or_link(current):
            raise BlendScanError(context, f"Linked or reparse path refused: {current}")
    if not path.exists() or not path.is_file():
        raise BlendScanError(context, f"File not found or not a regular file: {path.name}")
    return path


def _read_blend_bytes(path: Path, context: str, budget: Budget) -> tuple[bytes, str]:
    """Read and, when supported, decompress a .blend file within strict byte limits."""
    size = path.stat().st_size
    if size > MAX_BLEND_FILE_BYTES:
        raise BlendScanError(context, f".blend exceeds {MAX_BLEND_FILE_BYTES} byte limit.")
    budget.allocate(size, context)
    raw = path.read_bytes()
    if len(raw) < 12:
        raise BlendScanError(context, "Truncated .blend file.")
    if raw.startswith(BLEND_MAGIC):
        return raw, "none"
    if raw.startswith(GZIP_MAGIC):
        try:
            with gzip.GzipFile(fileobj=_BytesView(raw), mode="rb") as stream:
                chunks: list[bytes] = []
                total = 0
                while True:
                    chunk = stream.read(1024 * 1024)
                    if not chunk:
                        break
                    total += len(chunk)
                    if total > MAX_DECOMPRESSED_BYTES:
                        raise BlendScanError(
                            context,
                            f"Decompressed .blend exceeds {MAX_DECOMPRESSED_BYTES} byte limit.",
                        )
                    budget.allocate(len(chunk) * 2, context)
                    chunks.append(chunk)
                return b"".join(chunks), "gzip"
        except BlendScanError:
            raise
        except (OSError, EOFError, ValueError) as error:
            raise BlendScanError(context, f"Malformed gzip-compressed .blend: {error}") from error
    if raw.startswith(ZSTD_MAGIC):
        # Fail closed unless a verified local zstd decoder is available.
        raise BlendScanError(
            context,
            "Unsupported zstd-compressed .blend file; save uncompressed or gzip-compressed.",
        )
    raise BlendScanError(context, "Unrecognized .blend magic header or unsupported compression.")


class _BytesView:
    """Minimal readable file-like object over bytes for gzip.GzipFile."""

    def __init__(self, data: bytes) -> None:
        self._data = memoryview(data)
        self._pos = 0

    def read(self, size: int = -1) -> bytes:
        if size is None or size < 0:
            chunk = self._data[self._pos :].tobytes()
            self._pos = len(self._data)
            return chunk
        end = min(len(self._data), self._pos + size)
        chunk = self._data[self._pos : end].tobytes()
        self._pos = end
        return chunk


def _parse_header(data: bytes, context: str) -> _BlendHeader:
    """Parse classic 12-byte or Blender 5.x 17-byte .blend header."""
    if not data.startswith(BLEND_MAGIC) or len(data) < 12:
        raise BlendScanError(context, "Invalid .blend magic header.")

    # Classic 12-byte header: BLENDER[_-][vV]VVV
    if data[7:8] in (b"_", b"-"):
        pointer_size = 4 if data[7:8] == b"_" else 8
        endian_byte = data[8:9]
        if endian_byte not in (b"v", b"V"):
            raise BlendScanError(context, "Invalid .blend endianness flag.")
        endian = "<" if endian_byte == b"v" else ">"
        version_bytes = data[9:12]
        if not version_bytes.isdigit():
            raise BlendScanError(context, "Invalid .blend version field.")
        if not 402 <= int(version_bytes) <= 502:
            raise BlendScanError(context, "Unsupported .blend file version.")
        return _BlendHeader(
            pointer_size=pointer_size,
            endian=endian,
            version=version_bytes.decode("ascii"),
            header_size=12,
            large_bhead=False,
        )

    # Blender 5.0+ extended header: BLENDER<2-digit header_size>-<2-digit fmt><v|V><4-digit ver>
    if len(data) >= 17 and data[7:9].isdigit():
        header_size = int(data[7:9].decode("ascii"))
        if header_size != 17 or len(data) < header_size:
            raise BlendScanError(
                context, f"Unsupported .blend extended header size: {header_size}."
            )
        if data[9:10] != b"-":
            raise BlendScanError(context, "Unsupported .blend extended pointer size.")
        format_version = data[10:12]
        if format_version != b"01":
            raise BlendScanError(context, f"Unsupported .blend format version: {format_version!r}.")
        endian_byte = data[12:13]
        if endian_byte not in (b"v", b"V"):
            raise BlendScanError(context, "Invalid .blend endianness flag.")
        endian = "<" if endian_byte == b"v" else ">"
        version_bytes = data[13:17]
        if not version_bytes.isdigit():
            raise BlendScanError(context, "Invalid .blend extended version field.")
        if not 500 <= int(version_bytes) <= 502:
            raise BlendScanError(context, "Unsupported .blend file version.")
        return _BlendHeader(
            pointer_size=8,
            endian=endian,
            version=version_bytes.decode("ascii"),
            header_size=header_size,
            large_bhead=True,
        )

    raise BlendScanError(context, "Unsupported .blend header layout or version.")


def _iter_blocks(data: bytes, header: _BlendHeader, context: str, budget: Budget) -> list[_Block]:
    """Iterate and validate every data block up to ENDB."""
    blocks: list[_Block] = []
    offset = header.header_size
    total_len = len(data)

    if header.large_bhead:
        bhead_fmt = f"{header.endian}4sIQQQ"
    elif header.pointer_size == 8:
        bhead_fmt = f"{header.endian}4sIQII"
    else:
        bhead_fmt = f"{header.endian}4sIIII"
    bhead_size = struct.calcsize(bhead_fmt)

    found_endb = False
    while offset < total_len:
        if len(blocks) >= MAX_BLOCKS:
            raise BlendScanError(context, "Block count exceeds safety limit.")
        if offset + bhead_size > total_len:
            raise BlendScanError(context, "Truncated .blend block header.")

        if header.large_bhead:
            code, sdna_index, old_ptr, size, count = struct.unpack_from(bhead_fmt, data, offset)
        else:
            code, size, old_ptr, sdna_index, count = struct.unpack_from(bhead_fmt, data, offset)

        data_offset = offset + bhead_size
        if size < 0 or data_offset + size > total_len:
            raise BlendScanError(context, f"Corrupt or truncated block {code!r} (size={size}).")

        budget.allocate(512, "blend block records")
        blocks.append(
            _Block(
                code=code,
                size=size,
                old_ptr=old_ptr,
                sdna_index=sdna_index,
                count=count,
                data_offset=data_offset,
            )
        )
        offset = data_offset + size
        if code == b"ENDB":
            found_endb = True
            break

    if not found_endb:
        raise BlendScanError(context, "Missing ENDB terminator in .blend file.")
    return blocks


def _align4(value: int) -> int:
    return (value + 3) & ~3


def _parse_field_decl(
    raw_name: str, type_size: int, pointer_size: int
) -> tuple[str, bool, int, int]:
    """Parse a C-style DNA field declaration like '*packedfile' or 'filepath[1024]'."""
    is_pointer = raw_name.startswith("*") or "(*" in raw_name
    cleaned = raw_name.lstrip("*")
    if "(" in cleaned and ")" in cleaned:
        # Function pointer declaration like (*func)()
        base = cleaned.split("(", 1)[1].split(")", 1)[0].lstrip("*")
        return base, True, 1, pointer_size

    array_len = 1
    if "[" in cleaned:
        base, rest = cleaned.split("[", 1)
        for dim_text in rest.split("["):
            dim_text = dim_text.rstrip("]")
            if dim_text.isdigit():
                array_len *= int(dim_text)
    else:
        base = cleaned

    elem_size = pointer_size if is_pointer else type_size
    return base, is_pointer, array_len, elem_size * array_len


def _parse_dna1(
    data: bytes, block: _Block, header: _BlendHeader, context: str, budget: Budget
) -> dict[int, tuple[str, dict[str, _DnaField]]]:
    """Parse the DNA1 SDNA table into {sdna_index: (struct_name, {field_name: _DnaField})}."""
    budget.allocate(block.size, "DNA1 bytes")
    buf = data[block.data_offset : block.data_offset + block.size]
    if len(buf) < 12 or buf[:4] != b"SDNA":
        raise BlendScanError(context, "Malformed DNA1 block (missing SDNA magic).")

    pos = 4
    endian = header.endian

    def read_u32() -> int:
        nonlocal pos
        if pos + 4 > len(buf):
            raise BlendScanError(context, "Truncated DNA1 table.")
        value = struct.unpack_from(f"{endian}I", buf, pos)[0]
        pos += 4
        return value

    def read_tag(expected: bytes) -> None:
        nonlocal pos
        pos = _align4(pos)
        if pos + 4 > len(buf) or buf[pos : pos + 4] != expected:
            raise BlendScanError(context, f"Malformed DNA1 section (expected {expected!r}).")
        pos += 4

    def read_cstrings(count: int) -> list[str]:
        nonlocal pos
        if count > MAX_DNA_STRUCTS:
            raise BlendScanError(context, "DNA1 entry count exceeds safety limit.")
        items: list[str] = []
        for _ in range(count):
            nul = buf.find(b"\x00", pos)
            if nul < 0:
                raise BlendScanError(context, "Unterminated string in DNA1 table.")
            budget.allocate(256 + (nul - pos) * 4, "DNA1 strings")
            items.append(buf[pos:nul].decode("latin-1"))
            pos = nul + 1
        return items

    read_tag(b"NAME")
    names = read_cstrings(read_u32())

    read_tag(b"TYPE")
    types = read_cstrings(read_u32())

    read_tag(b"TLEN")
    if pos + 2 * len(types) > len(buf):
        raise BlendScanError(context, "Truncated DNA1 TLEN section.")
    type_lengths = list(struct.unpack_from(f"{endian}{len(types)}H", buf, pos))
    pos += 2 * len(types)

    read_tag(b"STRC")
    struct_count = read_u32()
    if struct_count > MAX_DNA_STRUCTS:
        raise BlendScanError(context, "DNA1 struct count exceeds safety limit.")

    structs: dict[int, tuple[str, dict[str, _DnaField]]] = {}
    total_fields = 0
    for sdna_index in range(struct_count):
        if pos + 4 > len(buf):
            raise BlendScanError(context, "Truncated DNA1 STRC header.")
        type_idx, field_count = struct.unpack_from(f"{endian}HH", buf, pos)
        pos += 4
        if type_idx >= len(types) or field_count > MAX_DNA_FIELDS:
            raise BlendScanError(context, "Corrupt DNA1 struct entry.")
        struct_name = types[type_idx]
        total_fields += field_count
        if total_fields > MAX_DNA_TOTAL_FIELDS:
            raise BlendScanError(context, "DNA1 total field budget exceeded.")
        budget.allocate(512 + field_count * 768, "DNA1 fields")
        if pos + 4 * field_count > len(buf):
            raise BlendScanError(context, "Truncated DNA1 struct fields.")
        field_map: dict[str, _DnaField] = {}
        field_offset = 0
        for _ in range(field_count):
            f_type_idx, f_name_idx = struct.unpack_from(f"{endian}HH", buf, pos)
            pos += 4
            if f_type_idx >= len(types) or f_name_idx >= len(names):
                raise BlendScanError(context, "Out-of-range DNA1 field index.")
            f_type = types[f_type_idx]
            f_tlen = type_lengths[f_type_idx]
            base_name, is_ptr, arr_len, byte_size = _parse_field_decl(
                names[f_name_idx], f_tlen, header.pointer_size
            )
            if field_offset + byte_size > type_lengths[type_idx]:
                raise BlendScanError(context, "Unsupported DNA1 field layout exceeds its struct.")
            field_map[base_name] = _DnaField(
                name=base_name,
                type_name=f_type,
                offset=field_offset,
                byte_size=byte_size,
                is_pointer=is_ptr,
                array_len=arr_len,
            )
            field_offset += byte_size
        structs[sdna_index] = (struct_name, field_map)
    return structs


def _extract_cstring(data: bytes, start: int, length: int) -> str:
    raw = data[start : start + length]
    nul = raw.find(b"\x00")
    if nul >= 0:
        raw = raw[:nul]
    return raw.decode("utf-8", errors="surrogateescape")


def _extract_pointer(data: bytes, start: int, header: _BlendHeader) -> int:
    fmt = f"{header.endian}Q" if header.pointer_size == 8 else f"{header.endian}I"
    return struct.unpack_from(fmt, data, start)[0]


def _resolve_approved_reference(
    raw_ref: str,
    owner_blend: Path,
    approved_root: Path,
    context: str,
) -> tuple[Path, str]:
    """Validate an external .blend reference and resolve it under approved_root.

    Only Blender-relative paths (`//sub/file.ext`) staying strictly inside
    `approved_root` without traversal, links, drive letters or network prefixes
    are accepted.
    """
    if not raw_ref or any(ord(ch) < 32 for ch in raw_ref):
        raise BlendScanError(context, "External reference contains empty or control characters.")
    if URL_SCHEME_RE.match(raw_ref):
        raise BlendScanError(context, f"Network URL reference refused: {raw_ref}")
    if raw_ref.startswith("\\\\") or raw_ref.startswith("//\\"):
        raise BlendScanError(context, f"UNC or network path refused: {raw_ref}")
    if not raw_ref.startswith("//"):
        raise BlendScanError(
            context,
            f"Absolute or unanchored external reference refused: {raw_ref}",
        )

    rel_part = raw_ref[2:]
    if not rel_part or rel_part.startswith(("/", "\\")) or WINDOWS_DRIVE_RE.match(rel_part):
        raise BlendScanError(context, f"Escaping or network reference refused: {raw_ref}")
    if ":" in rel_part:
        raise BlendScanError(context, f"Drive or alternate-stream reference refused: {raw_ref}")

    normalized = rel_part.replace("\\", "/")
    segments = normalized.split("/")
    if any(seg in ("", ".", "..") for seg in segments):
        raise BlendScanError(context, f"Path traversal refused in .blend reference: {raw_ref}")
    for seg in segments:
        if (
            seg.endswith((".", " "))
            or seg.split(".", 1)[0].upper() in WINDOWS_RESERVED_DEVICE_NAMES
        ):
            raise BlendScanError(
                context, f"Unsafe or reserved Windows path segment refused: {raw_ref}"
            )

    candidate = owner_blend.parent.joinpath(*segments)
    require_ordinary_local_file(candidate, context)

    resolved_root = approved_root.resolve()
    resolved_candidate = candidate.resolve()
    try:
        resolved_candidate.relative_to(resolved_root)
    except ValueError as error:
        raise BlendScanError(
            context,
            f"Referenced dependency escapes approved source directory: {raw_ref}",
        ) from error

    # Preserve the referenced segment casing relative to approved_root so
    # case-collision checks trigger reliably on case-insensitive filesystems.
    owner_rel = owner_blend.parent.resolve().relative_to(resolved_root)
    logical_rel = (owner_rel.joinpath(*segments)).as_posix()
    return resolved_candidate, logical_rel


def scan_blend_dependencies(blend_path: Path) -> BlendScanResult:
    """Statically scan `blend_path` and all nested linked .blend libraries."""
    root_path = require_ordinary_local_file(Path(blend_path), "blend_scan")
    approved_root = root_path.parent.resolve()

    dependencies: list[BlendDependency] = []
    seen_casefold: dict[str, str] = {}
    visited_blends: set[Path] = set()
    active_stack: set[Path] = set()
    notes: list[str] = []
    packed_image_count = 0
    root_version = ""
    root_compression = ""
    budget = Budget()

    def scan_one(current_path: Path, depth: int) -> None:
        nonlocal packed_image_count, root_version, root_compression
        if depth > MAX_LIBRARY_DEPTH:
            raise BlendScanError(
                current_path.name,
                f"Linked library nesting exceeds limit ({MAX_LIBRARY_DEPTH}).",
            )
        canonical = current_path.resolve()
        if canonical in active_stack:
            raise BlendScanError(current_path.name, "Cyclic linked .blend library detected.")
        if canonical in visited_blends:
            return
        active_stack.add(canonical)
        try:
            context = current_path.name
            data, compression = _read_blend_bytes(current_path, context, budget)
            header = _parse_header(data, context)
            if depth == 0:
                root_version = header.version
                root_compression = compression

            blocks = _iter_blocks(data, header, context, budget)
            dna_block = next((blk for blk in blocks if blk.code == b"DNA1"), None)
            if dna_block is None:
                raise BlendScanError(context, "Missing DNA1 schema block in .blend file.")
            structs = _parse_dna1(data, dna_block, header, context, budget)
            data_blocks_by_ptr: dict[int, _Block] = {
                blk.old_ptr: blk for blk in blocks if blk.code == b"DATA" and blk.old_ptr != 0
            }

            def verify_packed_file_block(ptr: int) -> None:
                pf_blk = data_blocks_by_ptr.get(ptr)
                if pf_blk is None or pf_blk.count < 1:
                    raise BlendScanError(context, "Dangling or invalid PackedFile pointer.")
                pf_info = structs.get(pf_blk.sdna_index)
                if pf_info is None or pf_info[0] != "PackedFile":
                    raise BlendScanError(
                        context, "PackedFile pointer does not target a PackedFile block."
                    )
                pf_fields = pf_info[1]
                data_field = pf_fields.get("data")
                if data_field is None:
                    raise BlendScanError(context, "PackedFile.data field is missing.")
                if (
                    not data_field.is_pointer
                    or data_field.offset + header.pointer_size > pf_blk.size
                ):
                    raise BlendScanError(context, "Malformed PackedFile.data field.")
                data_ptr = _extract_pointer(data, pf_blk.data_offset + data_field.offset, header)
                if data_ptr == 0 or data_ptr not in data_blocks_by_ptr:
                    raise BlendScanError(context, "PackedFile.data pointer is null or dangling.")

            def is_valid_packed_image(blk: _Block, field_map: dict[str, _DnaField]) -> bool:
                legacy_ptr = 0
                packed_field = field_map.get("packedfile")
                if packed_field is not None:
                    if (
                        not packed_field.is_pointer
                        or packed_field.offset + header.pointer_size > blk.size
                    ):
                        raise BlendScanError(context, "Malformed Image.packedfile field.")
                    legacy_ptr = _extract_pointer(
                        data, blk.data_offset + packed_field.offset, header
                    )
                    if legacy_ptr != 0:
                        verify_packed_file_block(legacy_ptr)

                has_modern_packed = False
                packedfiles_field = field_map.get("packedfiles")
                if packedfiles_field is not None:
                    if (
                        packedfiles_field.is_pointer
                        or packedfiles_field.byte_size < 2 * header.pointer_size
                        or packedfiles_field.offset + 2 * header.pointer_size > blk.size
                    ):
                        raise BlendScanError(context, "Malformed Image.packedfiles ListBase field.")
                    first_ptr = _extract_pointer(
                        data, blk.data_offset + packedfiles_field.offset, header
                    )
                    last_ptr = _extract_pointer(
                        data,
                        blk.data_offset + packedfiles_field.offset + header.pointer_size,
                        header,
                    )
                    if (first_ptr == 0) != (last_ptr == 0):
                        raise BlendScanError(
                            context, "Corrupt Image.packedfiles ListBase pointers."
                        )
                    if first_ptr != 0:
                        visited_nodes: set[int] = set()
                        cur_ptr = first_ptr
                        last_seen = 0
                        while cur_ptr != 0:
                            if cur_ptr in visited_nodes or len(visited_nodes) >= 1024:
                                raise BlendScanError(
                                    context, "Cyclic or oversized Image.packedfiles list."
                                )
                            visited_nodes.add(cur_ptr)
                            ipf_blk = data_blocks_by_ptr.get(cur_ptr)
                            if ipf_blk is None or ipf_blk.count != 1:
                                raise BlendScanError(
                                    context, "Dangling Image.packedfiles entry pointer."
                                )
                            ipf_info = structs.get(ipf_blk.sdna_index)
                            if ipf_info is None or ipf_info[0] != "ImagePackedFile":
                                raise BlendScanError(
                                    context, "Image.packedfiles entry is not ImagePackedFile."
                                )
                            ipf_fields = ipf_info[1]
                            ipf_pf = ipf_fields.get("packedfile")
                            if (
                                ipf_pf is None
                                or not ipf_pf.is_pointer
                                or ipf_pf.offset + header.pointer_size > ipf_blk.size
                            ):
                                raise BlendScanError(
                                    context, "ImagePackedFile missing packedfile pointer."
                                )
                            ipf_pf_ptr = _extract_pointer(
                                data, ipf_blk.data_offset + ipf_pf.offset, header
                            )
                            if ipf_pf_ptr == 0:
                                raise BlendScanError(
                                    context, "ImagePackedFile has null packedfile pointer."
                                )
                            verify_packed_file_block(ipf_pf_ptr)
                            last_seen = cur_ptr
                            next_field = ipf_fields.get("next")
                            if next_field is not None:
                                if (
                                    not next_field.is_pointer
                                    or next_field.offset + header.pointer_size > ipf_blk.size
                                ):
                                    raise BlendScanError(
                                        context, "Malformed ImagePackedFile.next pointer."
                                    )
                                cur_ptr = _extract_pointer(
                                    data, ipf_blk.data_offset + next_field.offset, header
                                )
                            else:
                                cur_ptr = 0
                        if last_seen != last_ptr:
                            raise BlendScanError(
                                context, "Image.packedfiles ListBase last pointer mismatch."
                            )
                        has_modern_packed = True

                return legacy_ptr != 0 or has_modern_packed

            for blk in blocks:
                if blk.code in (b"DNA1", b"ENDB", b"REND", b"TEST", b"GLOB"):
                    continue
                struct_info = structs.get(blk.sdna_index)
                if struct_info is None:
                    continue
                struct_name, field_map = struct_info
                if struct_name in {
                    "NodesModifierData",
                    "MeshCacheModifierData",
                    "MeshSeqCacheModifierData",
                    "FluidModifierData",
                    "ClothModifierData",
                    "ParticleSystemModifierData",
                    "ChannelDriver",
                    "bPythonConstraint",
                }:
                    raise BlendScanError(
                        context, f"Unsupported file/cache-capable modifier: {struct_name}."
                    )
                # Raw untyped payloads (sdna_index=0) and sub-allocations (PackedFile, etc.)
                # use DATA blocks; external file references live only on top-level ID blocks.
                if blk.code == b"DATA":
                    continue
                path_fields = EXTERNAL_PATH_STRUCTS.get(struct_name)
                if path_fields is None:
                    continue
                if blk.count != 1:
                    raise BlendScanError(context, "Unsupported dependency block array.")

                # Verify packed image pointers resolve to real PackedFile data blocks.
                if struct_name == "Image" and is_valid_packed_image(blk, field_map):
                    packed_image_count += 1
                    continue

                raw_ref = ""
                for fname in path_fields:
                    field = field_map.get(fname)
                    if field is None:
                        continue
                    if field.offset + field.byte_size > blk.size:
                        raise BlendScanError(context, "Truncated dependency field.")
                    if field.is_pointer:
                        if _extract_pointer(data, blk.data_offset + field.offset, header) != 0:
                            raise BlendScanError(
                                context, "Unsupported pointer-based dependency path."
                            )
                        continue
                    if field.type_name != "char":
                        raise BlendScanError(context, "Unsupported dependency path field type.")
                    end_pos = blk.data_offset + field.offset + field.byte_size
                    if end_pos > blk.data_offset + blk.size:
                        raise BlendScanError(context, "Truncated dependency field.")
                    candidate_text = _extract_cstring(
                        data, blk.data_offset + field.offset, field.byte_size
                    )
                    if candidate_text:
                        raw_ref = candidate_text
                        break

                if not raw_ref or raw_ref in ("<builtin>", "Render Result", "Viewer Node"):
                    continue

                dep_path, rel_path = _resolve_approved_reference(
                    raw_ref, current_path, approved_root, f"{context} ({struct_name})"
                )
                folded = rel_path.casefold()
                existing = seen_casefold.get(folded)
                if existing is not None and existing != rel_path:
                    raise BlendScanError(
                        context,
                        f"Case collision between dependencies '{existing}' and '{rel_path}'.",
                    )
                if existing is None:
                    if len(dependencies) >= MAX_DEPENDENCY_FILES:
                        raise BlendScanError(
                            context,
                            f"Dependency count exceeds limit ({MAX_DEPENDENCY_FILES}).",
                        )
                    seen_casefold[folded] = rel_path
                    kind = BLOCK_CODE_TO_KIND.get(blk.code[:2], struct_name.lower())
                    dependencies.append(
                        BlendDependency(
                            source_path=dep_path,
                            relative_path=rel_path,
                            kind=kind,
                            owner_blend=current_path,
                        )
                    )
                if struct_name == "Library" or dep_path.suffix.lower() == ".blend":
                    scan_one(dep_path, depth + 1)
            visited_blends.add(canonical)
        finally:
            active_stack.discard(canonical)

    try:
        scan_one(root_path, 0)
    except ConversionError as error:
        raise BlendScanError("blend_scan", str(error)) from error
    if packed_image_count:
        notes.append(f"Detected {packed_image_count} packed image block(s) inside .blend.")
    return BlendScanResult(
        blend_version=root_version,
        compression=root_compression,
        root_path=root_path,
        dependencies=tuple(dependencies),
        packed_image_count=packed_image_count,
        notes=tuple(notes),
    )
