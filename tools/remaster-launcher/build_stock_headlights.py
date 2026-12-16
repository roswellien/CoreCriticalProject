"""Compile owner-authored stock and replacement mech headlight mounts."""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import struct

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_PLACEMENTS = ROOT / "games/mw3/headlights/original-mounts.json"
DEFAULT_BINDING = (
    ROOT / "runtime/mw3-re/src/frontend/core_critical/renderer" / "headlight_original_binding.hpp"
)
STOCK_ORDER = (
    "annihilator",
    "avatar",
    "blackhawk",
    "bushwacker",
    "cauldron",
    "champion",
    "daishi",
    "elemental",
    "firefly",
    "madcat",
    "orion",
    "owens",
    "puma",
    "shadowcat",
    "strider",
    "sunder",
    "supernova",
    "thor",
    "vulture"
)
MAGIC = b"MWHDLT1\0"
PROFILE_LIMIT = 18
REPLACEMENT_PROFILE_LIMIT = 64
ELEMENTAL_STOCK_ID = 7
LAMP_LIMIT = 8


def _unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("Duplicate JSON property: " + key)
        result[key] = value
    return result


def _reject_constant(value):
    raise ValueError("Non-finite JSON number: " + value)


def read_bindings(source: str) -> dict[str, int]:
    """Read the launcher stock order from the runtime's authoritative binding table."""
    matches = re.findall(r'"(mech_[a-z0-9_]+\.flt)"', source)
    if matches != [f"mech_{name}.flt" for name in STOCK_ORDER]:
        raise ValueError("Mismatch in mech file order")
    expected_count = 19
    if len(matches) != expected_count or len(set(matches)) != expected_count:
        raise ValueError("Could not identify the 19 unique stock members")
    mapping = {}
    for stock_id, member in enumerate(matches):
        if stock_id == ELEMENTAL_STOCK_ID:
            continue
        chassis = member.removeprefix("mech_").removesuffix(".flt")
        mapping[chassis] = stock_id
    # The Elemental is skipped above; also refuse a table that names it as a mech under another id.
    elemental_listed_twice = "elemental" in mapping
    if len(mapping) != PROFILE_LIMIT or elemental_listed_twice:
        raise ValueError("Runtime binding table does not describe 18 non-Elemental stock mechs")
    return mapping


def _text(value, field: str, maximum: int, pattern: str | None = None) -> bytes:
    if not isinstance(value, str) or not value:
        raise ValueError(field + " must be a non-empty string")
    try:
        encoded = value.encode("ascii")
    except UnicodeEncodeError:
        raise ValueError(field + " must be ASCII") from None
    if len(encoded) > maximum or (pattern is not None and re.fullmatch(pattern, value) is None):
        raise ValueError(field + " exceeds the runtime string contract")
    return encoded


def _string(value: str, field: str, maximum: int, pattern: str | None = None) -> bytes:
    encoded = _text(value, field, maximum, pattern)
    return struct.pack("<I", len(encoded)) + encoded


def _number(value, field: str, minimum: float, maximum: float) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(field + " must be a number")
    number = float(value)
    if not math.isfinite(number) or not minimum <= number <= maximum:
        raise ValueError(field + " is outside the runtime numeric range")
    try:
        packed = struct.pack("<f", number)
    except (OverflowError, struct.error):
        raise ValueError(field + " cannot be represented as float32") from None
    converted = struct.unpack("<f", packed)[0]
    if not math.isfinite(converted) or not minimum <= converted <= maximum:
        raise ValueError(field + " is outside the runtime float32 range")
    return converted


def _vector(value, field: str, minimum: float, maximum: float) -> tuple[float, float, float]:
    if not isinstance(value, list) or len(value) != 3:
        raise ValueError(field + " must contain exactly three numbers")
    return tuple(_number(component, field, minimum, maximum) for component in value)


def _lamp(lamp: object, profile_name: str, replacement: bool = False) -> bytes:
    required = {"id", "space", "attachment", "position", "direction", "color",
                "intensity", "range", "inner_angle", "outer_angle"}
    if not isinstance(lamp, dict) or set(lamp) != required:
        raise ValueError(profile_name + " lamp fields do not match the source schema")
    result = bytearray()
    light_id = lamp["id"]
    result.extend(_string(light_id, "lamp id", 31, r"[a-z0-9_-]+"))
    spaces = ("donor_bone", "mesh_batch") if replacement else ("guest_node",)
    if lamp["space"] not in spaces:
        raise ValueError(profile_name + " lamp uses the wrong attachment space")
    if lamp["space"] == "mesh_batch":
        _text(lamp["attachment"], "mesh batch", 3, r"[0-9]{1,3}")
    result.extend(_string(lamp["space"], "lamp space", 10))
    result.extend(_string(lamp["attachment"], "lamp attachment", 31, r"[A-Za-z0-9._-]+"))

    position = _vector(lamp["position"], "lamp position", -100, 100)
    direction = _vector(lamp["direction"], "lamp direction", -1, 1)
    direction_length = math.hypot(*direction)
    if abs(direction_length - 1.0) > 0.00001:
        raise ValueError(profile_name + " lamp direction is not unit length")
    direction = tuple(component / direction_length for component in direction)
    color = _vector(lamp["color"], "lamp color", 0, 1)
    scalars = (
        _number(lamp["intensity"], "lamp intensity", 0, 8),
        _number(lamp["range"], "lamp range", 1, 256 if replacement else 315),
        _number(lamp["inner_angle"], "lamp inner angle", 0, 89),
        _number(lamp["outer_angle"], "lamp outer angle", 0, 89),
    )
    if scalars[2] >= scalars[3]:
        raise ValueError(profile_name + " lamp inner angle must be less than outer angle")
    for vector in (position, direction, color):
        result.extend(struct.pack("<3f", *vector))
    result.extend(struct.pack("<4f", *scalars))
    return bytes(result)


def _compile_replacements(replacements: object, stock_ids: dict[str, int], placements: dict) -> list[bytes]:
    if not isinstance(replacements, list) or len(replacements) > REPLACEMENT_PROFILE_LIMIT:
        raise ValueError("Invalid replacements list or exceeds limit")

    unique_entries = set()
    compiled_rows = []

    for replacement in replacements:
        if not isinstance(replacement, dict) or set(replacement) != {"chassis", "mesh_sha256", "lamps"}:
            raise ValueError("Replacement profile fields do not match the source schema")
        chassis = replacement.get("chassis")
        mesh_sha256 = replacement.get("mesh_sha256")
        lamps = replacement.get("lamps")

        if not chassis or not isinstance(chassis, str) or chassis not in stock_ids:
            raise ValueError("Invalid chassis in replacements")

        if not mesh_sha256 or not isinstance(mesh_sha256, str) or re.fullmatch(r"[0-9a-f]{64}", mesh_sha256) is None or not any(bytes.fromhex(mesh_sha256)):
            raise ValueError("Invalid mesh SHA-256 in replacements")

        if (chassis, mesh_sha256) in unique_entries:
            raise ValueError("Duplicate entry for chassis and mesh SHA-256")

        unique_entries.add((chassis, mesh_sha256))

        if not isinstance(lamps, list) or not 1 <= len(lamps) <= LAMP_LIMIT:
            raise ValueError("Invalid number of lamps in replacements")

        lamp_ids = set()
        for lamp in lamps:
            lamp_id = lamp.get("id") if isinstance(lamp, dict) else None
            if not lamp_id or not isinstance(lamp_id, str) or lamp_id in lamp_ids:
                raise ValueError("Invalid or duplicate lamp ID in replacements")
            lamp_ids.add(lamp_id)

        row = [
            struct.pack("<II", stock_ids[chassis], 1),
            _string(placements[chassis]["original"]["model_sha256"], "original model hash", 64),
            _string(mesh_sha256, "replacement model hash", 64),
            struct.pack("<I", 0),
            bytes.fromhex(mesh_sha256),
            struct.pack("<I", len(lamps))
        ]

        for lamp in lamps:
            row.append(_lamp(lamp, chassis, replacement=True))

        compiled_rows.append((stock_ids[chassis], mesh_sha256, b"".join(row)))

    return [row for _, _, row in sorted(compiled_rows)]


def compile_catalog(placements: object, binding_source: str,
                    replacements: object = ()) -> bytes:
    if not isinstance(placements, dict) or len(placements) != PROFILE_LIMIT:
        raise ValueError("Expected exactly 18 original mech placement profiles")
    stock_ids = read_bindings(binding_source)
    if set(placements) != set(stock_ids):
        missing = sorted(set(stock_ids) - set(placements))
        unknown = sorted(set(placements) - set(stock_ids))
        raise ValueError(f"Placement chassis mismatch; missing={missing}, unknown={unknown}")

    profiles = []
    for chassis, stock_id in sorted(stock_ids.items(), key=lambda item: item[1]):
        wrapper = placements[chassis]
        if not isinstance(wrapper, dict) or set(wrapper) != {"original"}:
            raise ValueError(chassis + " must contain exactly one original profile")
        profile = wrapper["original"]
        if not isinstance(profile, dict) or set(profile) != {"model_sha256", "lamps"}:
            raise ValueError(chassis + " original profile fields do not match the source schema")
        model_hash = profile["model_sha256"]
        if not isinstance(model_hash, str) or re.fullmatch(r"[0-9a-f]{64}", model_hash) is None:
            raise ValueError(chassis + " model_sha256 must be 64 lowercase hexadecimal characters")
        lamps = profile["lamps"]
        if not isinstance(lamps, list) or not 1 <= len(lamps) <= LAMP_LIMIT:
            raise ValueError(chassis + " must have between one and eight lamps")
        lamp_ids = [lamp.get("id") if isinstance(lamp, dict) else None for lamp in lamps]
        valid_ids = all(isinstance(value, str) for value in lamp_ids)
        if not valid_ids or len(set(lamp_ids)) != len(lamp_ids):
            raise ValueError(chassis + " lamp ids must be unique strings")

        # The runtime requires a nonzero 32-byte identity. Raw SHA-256 digest bytes
        # bind that identity to the same original model hash used for profile matching.
        identity = bytes.fromhex(model_hash)
        if len(identity) != 32 or not any(identity):
            raise ValueError(chassis + " model identity must be a nonzero 32-byte digest")
        row = bytearray(struct.pack("<II", stock_id, 0))
        row.extend(_string(model_hash, "model hash", 64))
        row.extend(struct.pack("<I", 0))
        row.extend(struct.pack("<I", 0))
        row.extend(identity)
        row.extend(struct.pack("<I", len(lamps)))
        for lamp in lamps:
            row.extend(_lamp(lamp, chassis))
        profiles.append(bytes(row))
    if replacements != ():
        profiles.extend(_compile_replacements(replacements, stock_ids, placements))
    magic = b"MWHDLT2\0" if len(profiles) > PROFILE_LIMIT else MAGIC
    return magic + struct.pack("<I", len(profiles)) + b"".join(profiles)


class InvalidStockCatalog(ValueError):
    """The stock bytes cannot supply the base for a replacement catalog."""


def append_replacement_profiles(stock_catalog: bytes, replacements: list) -> bytes:
    if len(stock_catalog) < 12 or stock_catalog[:8] != MAGIC:
        raise InvalidStockCatalog("malformed stock headlight header")
    (declared,) = struct.unpack_from("<I", stock_catalog, 8)
    if declared != PROFILE_LIMIT:
        raise InvalidStockCatalog("stock headlight profile count must be 18")

    wire_ids = {name: wire_id for wire_id, name in enumerate(STOCK_ORDER) if wire_id != ELEMENTAL_STOCK_ID}
    id_to_chassis = {wire_id: name for name, wire_id in wire_ids.items()}
    expected_ids = list(wire_ids.values())

    pos = 12

    def take(size):
        nonlocal pos
        end = pos + size
        if end > len(stock_catalog):
            raise InvalidStockCatalog("truncated stock headlight catalog")
        chunk = stock_catalog[pos:end]
        pos = end
        return chunk

    def read_u32():
        return struct.unpack("<I", take(4))[0]

    def read_text(limit=None):
        length = read_u32()
        if limit is not None and length > limit:
            raise InvalidStockCatalog("stock headlight text field too long")
        return take(length)

    stock_ids = {}
    placements = {}
    seen = set()
    for index in range(declared):
        chassis_id = read_u32()
        if chassis_id != expected_ids[index] or chassis_id in seen:
            raise InvalidStockCatalog("stock headlight rows out of order or duplicated")
        seen.add(chassis_id)
        chassis = id_to_chassis[chassis_id]
        if read_u32() != 0:
            raise InvalidStockCatalog("unsupported stock headlight row kind")
        original = read_text()
        if len(original) != 64 or re.fullmatch(rb"[0-9a-f]{64}", original) is None:
            raise InvalidStockCatalog("invalid stock original model hash")
        mesh_a = read_text()
        mesh_b = read_text()
        if mesh_a or mesh_b:
            raise InvalidStockCatalog("stock mesh strings must be empty")
        take(32)
        lamp_count = read_u32()
        if lamp_count > LAMP_LIMIT:
            raise InvalidStockCatalog("stock headlight lamp count out of range")
        for _ in range(lamp_count):
            read_text(31)
            read_text(10)
            read_text(31)
            take(52)
        stock_ids[chassis] = chassis_id
        placements[chassis] = {"original": {"model_sha256": original.decode("ascii")}}

    if pos != len(stock_catalog):
        raise InvalidStockCatalog("trailing stock headlight data")
    if not replacements:
        return stock_catalog
    rows = _compile_replacements(replacements, stock_ids, placements)
    return b"MWHDLT2\0" + struct.pack("<I", PROFILE_LIMIT + len(rows)) + stock_catalog[12:] + b"".join(rows)


def build_catalog(placements_path: Path = DEFAULT_PLACEMENTS,
                  binding_path: Path = DEFAULT_BINDING,
                  replacements_path: Path | None = None) -> bytes:
    replacements_path = replacements_path or placements_path.with_name("replacement-mounts.json")
    try:
        placements = json.loads(placements_path.read_text(encoding="utf-8"),
                                object_pairs_hook=_unique_object, parse_constant=_reject_constant)
        binding_source = binding_path.read_text(encoding="utf-8")
        replacements = []
        if replacements_path.exists():
            replacements = json.loads(replacements_path.read_text(encoding="utf-8"),
                                      object_pairs_hook=_unique_object, parse_constant=_reject_constant)
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        message = "Cannot read stock headlight inputs: " + str(error)
        raise ValueError(message) from None
    return compile_catalog(placements, binding_source, replacements)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--placements", type=Path, default=DEFAULT_PLACEMENTS)
    parser.add_argument("--binding", type=Path, default=DEFAULT_BINDING)
    parser.add_argument("--output", type=Path, required=True)
    arguments = parser.parse_args(argv)
    arguments.output.parent.mkdir(parents=True, exist_ok=True)
    arguments.output.write_bytes(build_catalog(arguments.placements, arguments.binding))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
