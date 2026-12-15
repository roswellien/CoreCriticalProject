"""Reviewed pins and validators for staged MW3-RE enhanced-explosion resources.

The seven project-authored flipbook sheets and the stock effect-light catalog
live in a dedicated external directory outside Git. This module enforces the
exact directory layout, link/alias rules, MW3H-v1 grid contract and MWFX1
catalog contract before staging copies them into a runtime payload.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import math
import os
from pathlib import Path
import re
import stat
import struct

BLAST_SHEET_DIR = "blast-sheets"
EFFECT_LIGHT_CATALOG = "stock-effect-lights.bin"
STAGED_PREFIX = "resources/"

_MW3H_HEADER = struct.Struct("<4sII4f")
_MW3H_MAGIC = b"MW3H"
_MW3H_COLUMNS = 8
_MW3H_MAX_DIMENSION = 8192

_MWFX1_MAGIC = b"MWFX1\0\0\0"
_MWFX1_HEADER = struct.Struct("<8sI")
_MWFX1_RECORD = struct.Struct("<4IQ6f")
_MWFX1_MAX_ENTRIES = 8192
_MWFX1_FIRE_KIND = 6
_MWFX1_BURNING_FIRE_MAX_RADIUS = 36.0


@dataclass(frozen=True)
class ResourcePin:
    relative: str
    bytes: int
    sha256: str
    width: int = 0
    height: int = 0
    rows: int = 0

    @property
    def staged_relative(self) -> str:
        return STAGED_PREFIX + self.relative

    @property
    def is_sheet(self) -> bool:
        return self.relative.startswith(BLAST_SHEET_DIR + "/")


# Reviewed constants for the seven project-authored blast sheets (six 2048x2048
# and one 2048x1024) and the 41,724-byte stock effect-light catalog.
EXPECTED_PINS: tuple[ResourcePin, ...] = (
    ResourcePin(
        relative="blast-sheets/dust_burst.mw3h",
        bytes=16777244,
        sha256="789634ea5e1e0b3e041af23e6c48cf156c2131514bb1c2b2ed523cef4c488569",
        width=2048,
        height=2048,
        rows=8,
    ),
    ResourcePin(
        relative="blast-sheets/fireball_dome.mw3h",
        bytes=16777244,
        sha256="5f57274cec994bf02deb3f170460309ba2585d25e325fa585806539de63f8289",
        width=2048,
        height=2048,
        rows=8,
    ),
    ResourcePin(
        relative="blast-sheets/fireball_radial.mw3h",
        bytes=16777244,
        sha256="351fa4f746a137a91c743d34b2fae9c0220e0ee1bc1f51561856a7271515f147",
        width=2048,
        height=2048,
        rows=8,
    ),
    ResourcePin(
        relative="blast-sheets/flames_burning.mw3h",
        bytes=8388636,
        sha256="77e629bf5c231c7408981b84d89fe418689a4d6d4b882aea2507c6f1b15ecf9b",
        width=2048,
        height=1024,
        rows=4,
    ),
    ResourcePin(
        relative="blast-sheets/reactor_mushroom.mw3h",
        bytes=16777244,
        sha256="1200689fa992f6cdf70a5e6efcff4c309f004766851f514b548c6ec1218e8cd8",
        width=2048,
        height=2048,
        rows=8,
    ),
    ResourcePin(
        relative="blast-sheets/smoke_billow.mw3h",
        bytes=16777244,
        sha256="c8b39ef4185ce42085d2f8280731a5643afac0a96cbb1def24f52ca3ebe0b673",
        width=2048,
        height=2048,
        rows=8,
    ),
    ResourcePin(
        relative="blast-sheets/smoke_wisp.mw3h",
        bytes=16777244,
        sha256="b13b2e2745bdc214066d260b2154a1c4a2f4a462e0e41fc9d58e0d10157ee497",
        width=2048,
        height=2048,
        rows=8,
    ),
    ResourcePin(
        relative="stock-effect-lights.bin",
        bytes=41724,
        sha256="05c9e638da1a37d670a14122ce6a425ff4c9920b883948fea715c31b7597bdc6",
    ),
)

STAGED_PATHS: frozenset[str] = frozenset(pin.staged_relative for pin in EXPECTED_PINS)


def _unlinked(path: Path) -> Path:
    path = Path(os.path.abspath(path))
    volume_root = re.match(
        r"\\\\\?\\Volume\{[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\}(?=\\|$)",
        str(path),
        re.IGNORECASE,
    )
    for ancestor in (path, *path.parents):
        is_volume_root = (
            volume_root is not None
            and str(ancestor).rstrip("\\").casefold() == volume_root[0].casefold()
        )
        try:
            attributes = (
                os.stat(volume_root[0] + "\\", follow_symlinks=False)
                if is_volume_root
                else ancestor.lstat()
            )
        except FileNotFoundError:
            attributes = None
        if attributes is not None and (
            stat.S_ISLNK(attributes.st_mode)
            or getattr(attributes, "st_file_attributes", 0) & 0x400
        ):
            raise ValueError("Explosion resource path contains a link")
        if is_volume_root:
            break
    return path


def _directory(path: Path) -> Path:
    path = _unlinked(path)
    if not path.is_dir():
        raise ValueError("Explosion resource root must be an existing directory")
    return path


def _regular(path: Path) -> Path:
    path = _unlinked(path)
    if not stat.S_ISREG(path.stat().st_mode):
        raise ValueError("Explosion resource must be a regular file")
    return path


def _identity(path: Path) -> tuple[int, int, int, int]:
    observed = _regular(path).stat()
    return observed.st_dev, observed.st_ino, observed.st_size, observed.st_mtime_ns


def validate_mw3h(data: bytes, expected_width: int, expected_height: int, expected_rows: int) -> None:
    """Verify the MW3H-v1 header, grid shape, UVs and exact RGBA payload byte count."""
    if len(data) < _MW3H_HEADER.size:
        raise ValueError("Explosion blast sheet is truncated")
    magic, width, height, u0, v0, u1, v1 = _MW3H_HEADER.unpack_from(data, 0)
    if magic != _MW3H_MAGIC:
        raise ValueError("Explosion blast sheet does not start with MW3H magic")
    if (
        not 1 <= width <= _MW3H_MAX_DIMENSION
        or not 1 <= height <= _MW3H_MAX_DIMENSION
        or width != expected_width
        or height != expected_height
    ):
        raise ValueError("Explosion blast sheet dimensions do not match its reviewed pin")
    if expected_rows <= 0 or width % _MW3H_COLUMNS != 0 or height != (width // _MW3H_COLUMNS) * expected_rows:
        raise ValueError("Explosion blast sheet does not match the 8-column square-frame grid")
    if (u0, v0, u1, v1) != (0.0, 0.0, 1.0, 1.0):
        raise ValueError("Explosion blast sheet UVs must cover 0..1")
    expected_bytes = _MW3H_HEADER.size + width * height * 4
    if len(data) != expected_bytes:
        raise ValueError("Explosion blast sheet byte length does not match its header")


def validate_mwfx1(data: bytes) -> None:
    """Verify the MWFX1 header, 48-byte emitter records, unique keys and blast entries."""
    if len(data) < _MWFX1_HEADER.size:
        raise ValueError("Stock effect-light catalog is truncated")
    magic, count = _MWFX1_HEADER.unpack_from(data, 0)
    if magic != _MWFX1_MAGIC or not 1 <= count <= _MWFX1_MAX_ENTRIES:
        raise ValueError("Invalid MWFX1 effect-light catalog header")
    if len(data) != _MWFX1_HEADER.size + count * _MWFX1_RECORD.size:
        raise ValueError("MWFX1 effect-light catalog byte length does not match its entry count")
    seen_keys: set[tuple[int, int, int, int]] = set()
    blast_entries = 0
    for index in range(count):
        offset = _MWFX1_HEADER.size + index * _MWFX1_RECORD.size
        width, height, fmt, kind, surface_hash, radius, intensity, lifetime, r, g, b = (
            _MWFX1_RECORD.unpack_from(data, offset)
        )
        if not 1 <= width <= 4096 or not 1 <= height <= 4096 or not 1 <= fmt <= 3 or not 1 <= kind <= 6:
            raise ValueError("Invalid MWFX1 effect-light record key or kind")
        if (
            not (math.isfinite(radius) and 0.25 <= radius <= 128.0)
            or not (math.isfinite(intensity) and 0.0 <= intensity <= 8.0)
            or not (math.isfinite(lifetime) and 0.01 <= lifetime <= 1.0)
            or any(not (math.isfinite(channel) and 0.0 <= channel <= 4.0) for channel in (r, g, b))
            or max(r, g, b) <= 0.0
        ):
            raise ValueError("Invalid MWFX1 effect-light record values")
        key = (width, height, fmt, surface_hash)
        if key in seen_keys:
            raise ValueError("Duplicate MWFX1 effect-light catalog surface key")
        seen_keys.add(key)
        # Explosion flashes use fire_kind (6) with radius above burning_fire_max_radius (36).
        if kind == _MWFX1_FIRE_KIND and radius > _MWFX1_BURNING_FIRE_MAX_RADIUS:
            blast_entries += 1
    if blast_entries == 0:
        raise ValueError("Stock effect-light catalog contains no blast entries")


def verify_directory_layout(root: Path, *, pins: tuple[ResourcePin, ...] = EXPECTED_PINS) -> dict[str, Path]:
    """Require the exact dedicated root: blast-sheets/ and stock-effect-lights.bin, no extras or links."""
    root = _directory(root)
    expected_sheets = {
        pin.relative.split("/", 1)[1] for pin in pins if pin.is_sheet
    }
    expected_root_files = {pin.relative for pin in pins if not pin.is_sheet}
    if expected_root_files != {EFFECT_LIGHT_CATALOG} or not expected_sheets:
        raise ValueError("Incomplete explosion resource pin table")

    root_entries = list(root.iterdir())
    root_names = [entry.name for entry in root_entries]
    if (
        len(root_names) != 2
        or set(root_names) != {BLAST_SHEET_DIR, EFFECT_LIGHT_CATALOG}
        or len({name.casefold() for name in root_names}) != 2
    ):
        raise ValueError("Explosion resource root must contain only blast-sheets and stock-effect-lights.bin")

    sheet_dir = _directory(root / BLAST_SHEET_DIR)
    sheet_entries = list(sheet_dir.iterdir())
    sheet_names = [entry.name for entry in sheet_entries]
    if (
        len(sheet_names) != len(expected_sheets)
        or set(sheet_names) != expected_sheets
        or len({name.casefold() for name in sheet_names}) != len(expected_sheets)
    ):
        raise ValueError("Explosion blast-sheets folder has missing or unexpected members")

    resolved: dict[str, Path] = {}
    seen_file_ids: set[tuple[int, int]] = set()
    for pin in pins:
        path = _regular(root / pin.relative)
        observed = path.stat()
        if observed.st_ino != 0:
            file_id = (observed.st_dev, observed.st_ino)
            if file_id in seen_file_ids:
                raise ValueError("Explosion resource inputs contain a duplicate file alias")
            seen_file_ids.add(file_id)
        resolved[pin.relative] = path
    return resolved


def collect_explosion_resources(
    root: Path, *, pins: tuple[ResourcePin, ...] = EXPECTED_PINS
) -> tuple[dict[str, Path], tuple[tuple[str, bytes], ...]]:
    """Validate layout, sizes, hashes and binary contracts; return observed inputs and staged bytes."""
    resolved = verify_directory_layout(root, pins=pins)
    # Check exact sizes and identities before reading any file bytes.
    identities: dict[str, tuple[int, int, int, int]] = {}
    for pin in pins:
        path = resolved[pin.relative]
        before = _identity(path)
        if before[2] != pin.bytes or pin.bytes <= 0:
            raise ValueError("Explosion resource size mismatch: " + pin.relative)
        identities[pin.relative] = before

    inputs: dict[str, Path] = {}
    staged: list[tuple[str, bytes]] = []
    for pin in sorted(pins, key=lambda item: item.relative):
        path = resolved[pin.relative]
        before = identities[pin.relative]
        with path.open("rb") as stream:
            data = stream.read(pin.bytes + 1)
        if len(data) != pin.bytes or _identity(path) != before:
            raise ValueError("Explosion resource changed during read: " + pin.relative)
        digest = hashlib.sha256(data).hexdigest()
        if digest != pin.sha256:
            raise ValueError("Explosion resource SHA-256 mismatch: " + pin.relative)
        if pin.is_sheet:
            validate_mw3h(data, pin.width, pin.height, pin.rows)
        else:
            validate_mwfx1(data)
        inputs["explosion-resources/" + pin.relative] = path
        staged.append((pin.staged_relative, data))
    return inputs, tuple(staged)


def has_complete_bundle(generated_files, *, pins: tuple[ResourcePin, ...] = EXPECTED_PINS) -> bool:
    """Return True only when every pinned explosion resource is present in generated_files."""
    expected = {pin.staged_relative for pin in pins}
    present = {relative for relative, data in generated_files if isinstance(data, bytes) and data}
    return expected.issubset(present)
