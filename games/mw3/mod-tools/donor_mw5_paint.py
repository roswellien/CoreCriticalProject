"""Bake one plain albedo image per MW5 material from the donor's own parameters.

Issue #1410. The MW5 mech shader does not ship a finished albedo: each material
instance carries raw masks (RGB paint mask, MetalID, scratch/dirt/grime wear,
normals) plus scalar/vector/switch parameters, and the default skin asset
(.../Skins/<Chassis>_Default_SKN) retints material instances per slot. The C#
extractor carries those maps and parameters into the neutral inventory
(`material_parameters` + GLB material extras); this module bakes them into one
plain albedo PNG per material so an MW5 import is no longer flat 0.65 grey.

The bake approximates the MW5 shader and is recorded as such in each material's
import-report outcome. What the maps mean was
read from MW5's own Bushwacker:

- Paint mask: red is how much paint there is, with the camouflage pattern as lighter and
  darker red. Red alone is the primary colour, red with green the secondary and red with
  blue the tertiary. Black is bare metal.
- MetalID tells kinds of metal apart. It covers the whole mech, painted parts too, so it
  doesn't say where metal shows.
- Scratch/dirt/grime map: red is worn edges, green is dirt and blue is grime.
- Colour parameters are linear light; the PNG is sRGB, as glTF expects.

The maps don't say how bright each kind of metal is. METAL_BRIGHTNESS is our choice.

Glass materials are left alone (glass stays glass). Raw maps stay in the run
with role "other"; exactly one texture per material keeps role "normal" — the
one the GLB material's normalTexture uses. Every material gets a report entry
saying what was kept, approximated or left out; report keys are scene-qualified
so the cockpit's "Body" cannot overwrite the exterior's, and are made safe and
unique for the schema. Only consumed inputs are resolved. Missing required
colours keep the fallback; disabled wear layers and permitted defaults are
reported explicitly. Ambiguous used inputs keep the fallback and name every
competitor. Source-pixel decode work is bounded across both scenes. Each GLB
addition counts prospective JSON and padded chunks before extending the binary.
"""

from __future__ import annotations

import io
import json
import re
import struct
import unicodedata
from pathlib import Path
from typing import Any

from donor_file_import import (
    DonorFileImportError,
    _make_unique_id,
    _sanitize_stable_id,
    _sha256_file,
)
from mech_model_converter.data import ConversionError, fields, number

# NumPy/Pillow ship with the packaged mod tools (P08). Import them defensively so
# a bare checkout without them can still import donors that have nothing to bake;
# the bake reports the missing libraries by name instead of failing the import.
try:
    import numpy as np
    from PIL import Image

    HAVE_IMAGE_LIBS = True
except ImportError:  # pragma: no cover - depends on the installed bundle
    np = None  # type: ignore[assignment]
    Image = None  # type: ignore[assignment]
    HAVE_IMAGE_LIBS = False

# Bounds mirror the C# extractor (Mw5NeutralGlb) so both sides agree.
MAX_MATERIAL_PARAMETERS = 128
MAX_PARAMETER_MAGNITUDE = 1e6
MAX_MATERIALS_PER_SCENE = 256
MAX_TEXTURE_DIMENSION = 4096
# Cumulative source pixels across both scenes: 30 materials with three 4096-square
# maps use 1440 Mi pixels. Each source image is released after reduction.
MAX_DECODE_PIXELS = 1536 * 1024 * 1024
MAX_BAKED_PNG_BYTES = 64 * 1024 * 1024
# Budget of the rewritten GLB, checked before each baked PNG is appended, not
# only after all of them.
MAX_GLB_BYTES = 512 * 1024 * 1024
MAX_IMAGES = 256  # GLB images after baking
MAX_TEXTURES = 256  # donor-import.json texture manifest entries
# Schema bounds for report (omission) entries: stable-id keys, bounded texts.
MAX_REPORT_KEY_LEN = 128
MAX_REPORT_TEXT_LEN = 1024
MAX_OMISSIONS = 256

STABLE_ID_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.-]*$")

# Brightness of the metals that MetalID marks red, green and blue, before the material's
# own metal colour. Only the difference between them is known, so these are kept close.
METAL_BRIGHTNESS = (0.16, 0.24, 0.20)
# Paint below this share of the mask's red channel has worn through to the metal.
PAINT_EDGE = 0.25
# Each map is 4096 pixels wide; the baked image is made at half that size.
MAX_BAKED_DIMENSION = 2048

PAINT_MASK_RE = re.compile(r"paint.*(mask|rgb)|rgb.*paint", re.IGNORECASE)
# "ID" only counts as a word of its own ("MetalID", "ID_Metal"), not inside "MetalOxide".
METAL_ID_RE = re.compile(
    r"(?i:metal).*(?:ID|Id|(?<![A-Za-z])id)(?![a-z])|(?:ID|Id|(?<![A-Za-z])id)(?![a-z]).*(?i:metal)"
    r"|(?i:metal.*mask|mask.*metal)|^(?i:metalid)$"
)
# A finished colour map starts with "color"/"colour" and is not a mask, wear or
# paint map; such names are refused here even though they start with "color".
COLOUR_MAP_RE = re.compile(r"^colou?r", re.IGNORECASE)
COLOUR_MAP_EXCLUDED_RE = re.compile(
    r"mask|paint|wear|scratch|dirt|grime|grunge|camo|emissive|glow|rough|opacity|tint", re.IGNORECASE
)
WEAR_RE = re.compile(r"scratch|dirt|grime|wear|grunge", re.IGNORECASE)
COLOUR_NAME_RE = re.compile(r"colour|color", re.IGNORECASE)
# The colour of a glow is never the colour of paint, metal or dirt.
GLOW_COLOUR_RE = re.compile(r"emissive|glow", re.IGNORECASE)
GLASS_RE = re.compile(r"glass|window", re.IGNORECASE)
# The tint of MW5's cockpit glass as seen from outside, and the dark metal of its weapons.
GLASS_TINT_RE = re.compile(r"albedo.*outside", re.IGNORECASE)
PLAIN_METAL_RE = re.compile(r"^black metal colou?r$", re.IGNORECASE)

PARAMETER_KINDS = ("vector", "scalar", "switch")

# Exact MW5 parameter names: when several maps or colours match one purpose, the
# exact known name wins over merely similar ones.
KNOWN_MAP_NAMES = {
    "paint_mask": "RGBPaintMask",
    "metal_id": "MetalID",
    "wear": "(R)Scratch(R)(G)Dirt(G)(B)Grime(B)",
    "colour_map": "ColorAlphaMetallic",
}
KNOWN_COLOUR_NAMES = {
    "primary": "PaintColorPrimary",
    "secondary": "PaintColorSecondary",
    "tertiary": "PaintColorTertiary",
    "metal": "MetalColorMultiplier",
    "dirt": "DirtColor",
    "grime": "GrimeColor",
}


# ---------------------------------------------------------------------------
# Closed, bounded validation of the inventory's `material_parameters` object
# ---------------------------------------------------------------------------


def _validate_parameter_name(value: Any, context: str) -> str:
    if not isinstance(value, str):
        raise DonorFileImportError(context, f"Invalid material parameter name: {value!r}.")
    # One rule on both sides (the C# extractor's RequireParameterName does the
    # same): trim the name, then allow 1..128 UTF-16 units with no Unicode control
    # character. MW5's own names contain spaces and brackets, so anything else
    # readable passes.
    # Match Char.IsWhiteSpace / String.Trim and String.Length in the extractor.
    whitespace = "\t\n\v\f\r \u0085\u00a0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a\u2028\u2029\u202f\u205f\u3000"
    name = value.strip(whitespace)
    code_units = len(name.encode("utf-16-le", errors="surrogatepass")) // 2
    if not (1 <= code_units <= 128) or any(unicodedata.category(ch) == "Cc" for ch in name):
        raise DonorFileImportError(context, f"Invalid material parameter name: {value!r}.")
    return name


def _validate_parameter_value(value: Any, kind: str, context: str) -> list[Any]:
    expected = 4 if kind == "vector" else 1
    if not isinstance(value, list) or len(value) != expected:
        raise DonorFileImportError(
            context, f"{kind} parameter value must be a list of exactly {expected} number(s)."
        )
    validated: list[Any] = []
    for item in value:
        # number() rejects bools (type check) and non-finite values.
        try:
            numeric = number(item, context)
        except ConversionError as error:
            raise DonorFileImportError(context, str(error)) from error
        if abs(numeric) > MAX_PARAMETER_MAGNITUDE:
            raise DonorFileImportError(context, f"Parameter value exceeds +/-{MAX_PARAMETER_MAGNITUDE:g}.")
        validated.append(numeric)
    if kind == "switch" and validated[0] not in (0, 1):
        raise DonorFileImportError(context, "Switch parameter value must be 0 or 1.")
    return validated


def _validate_parameter_list(raw: Any, kind: str, context: str) -> dict[str, list[Any]]:
    if not isinstance(raw, list):
        raise DonorFileImportError(context, f"Expected a list of {kind} parameters.")
    if len(raw) > MAX_MATERIAL_PARAMETERS:
        raise DonorFileImportError(
            context, f"{kind} parameter count exceeds limit ({MAX_MATERIAL_PARAMETERS})."
        )
    validated: dict[str, list[Any]] = {}
    seen_folded: dict[str, str] = {}
    for index, entry in enumerate(raw):
        ctx = f"{context}[{index}]"
        try:
            fields(entry, ["name", "value"], [], ctx)
        except ConversionError as error:
            raise DonorFileImportError(ctx, str(error)) from error
        name = _validate_parameter_name(entry["name"], f"{ctx}.name")
        folded = name.casefold()
        if folded in seen_folded:
            if seen_folded[folded] == name:
                # Two entries with the same name in one list refuse; overriding
                # happens across the parent chain or the skin, not inside a list.
                raise DonorFileImportError(
                    ctx, f"Duplicate parameter name '{name}' in one {kind} parameter list."
                )
            raise DonorFileImportError(
                ctx, f"Case collision between parameter names '{seen_folded[folded]}' and '{name}'."
            )
        seen_folded[folded] = name
        validated[name] = _validate_parameter_value(entry["value"], kind, f"{ctx}.value")
    return validated


def _validate_material_entry(raw: Any, context: str) -> dict[str, dict[str, list[Any]]]:
    try:
        fields(raw, ["vector", "scalar", "switch"], [], context)
    except ConversionError as error:
        raise DonorFileImportError(context, str(error)) from error
    vector = _validate_parameter_list(raw["vector"], "vector", f"{context}.vector")
    scalar = _validate_parameter_list(raw["scalar"], "scalar", f"{context}.scalar")
    switch = _validate_parameter_list(raw["switch"], "switch", f"{context}.switch")
    if len(vector) + len(scalar) + len(switch) > MAX_MATERIAL_PARAMETERS:
        raise DonorFileImportError(
            context,
            f"Material carries {len(vector) + len(scalar) + len(switch)} parameters, "
            f"above the limit of {MAX_MATERIAL_PARAMETERS}.",
        )
    return {"vector": vector, "scalar": scalar, "switch": switch}


def validate_material_parameters(raw: Any, context: str = "material_parameters") -> dict[str, dict[str, Any]]:
    """Validate the closed inventory `material_parameters` object per scene.

    Shape: {"exterior": {material: {vector: [...], scalar: [...], switch: [...]}},
            "cockpit": {...}}. Both scene keys are optional; each material entry is
    closed, bounded and keyed by the same stable material name the GLB uses.
    """
    if not isinstance(raw, dict):
        raise DonorFileImportError(context, "Expected an object with optional 'exterior'/'cockpit' scenes.")
    unknown = sorted(set(raw) - {"exterior", "cockpit"})
    if unknown:
        raise DonorFileImportError(context, f"Unknown scene key(s): {', '.join(unknown)}.")
    validated: dict[str, dict[str, Any]] = {}
    for scene in ("exterior", "cockpit"):
        scene_raw = raw.get(scene)
        if scene_raw is None:
            continue
        if not isinstance(scene_raw, dict):
            raise DonorFileImportError(f"{context}.{scene}", "Expected an object keyed by material name.")
        if len(scene_raw) > MAX_MATERIALS_PER_SCENE:
            raise DonorFileImportError(
                f"{context}.{scene}", f"Material count exceeds limit ({MAX_MATERIALS_PER_SCENE})."
            )
        materials: dict[str, Any] = {}
        seen_folded: dict[str, str] = {}
        for material_name, entry in scene_raw.items():
            if (
                not isinstance(material_name, str)
                or not (1 <= len(material_name) <= 128)
                or STABLE_ID_RE.fullmatch(material_name) is None
            ):
                raise DonorFileImportError(f"{context}.{scene}", f"Invalid material name: {material_name!r}.")
            folded = material_name.casefold()
            if folded in seen_folded and seen_folded[folded] != material_name:
                raise DonorFileImportError(
                    f"{context}.{scene}",
                    f"Case collision between material names '{seen_folded[folded]}' and '{material_name}'.",
                )
            seen_folded[folded] = material_name
            materials[material_name] = _validate_material_entry(entry, f"{context}.{scene}.{material_name}")
        validated[scene] = materials
    return validated


# ---------------------------------------------------------------------------
# GLB image append / rewrite (pure stdlib, same layout as the P03 packer)
# ---------------------------------------------------------------------------


def _pad4(data: bytearray, pad: bytes = b"\x00") -> None:
    remainder = len(data) % 4
    if remainder:
        data.extend(pad * (4 - remainder))


def _read_glb_chunks(path: Path) -> tuple[dict[str, Any], bytearray]:
    data = path.read_bytes()
    if len(data) < 20:
        raise DonorFileImportError("glb", "Truncated GLB.")
    magic, version, size = struct.unpack_from("<4sII", data, 0)
    if (magic, version, size) != (b"glTF", 2, len(data)):
        raise DonorFileImportError("glb", "Invalid GLB 2 header.")
    json_size, json_kind = struct.unpack_from("<II", data, 12)
    if json_kind != 0x4E4F534A or 20 + json_size + 8 > len(data):
        raise DonorFileImportError("glb", "Invalid GLB JSON chunk.")
    try:
        doc = json.loads(
            bytes(data[20 : 20 + json_size]),
            parse_constant=lambda value: number(float(value), "glb"),
        )
    except (ValueError, ConversionError) as error:
        raise DonorFileImportError("glb", f"Malformed GLB JSON: {error}") from error
    if not isinstance(doc, dict) or not isinstance(doc.get("asset"), dict) or doc["asset"].get("version") != "2.0":
        raise DonorFileImportError("glb", "Unsupported GLB asset version.")
    bin_size, bin_kind = struct.unpack_from("<II", data, 20 + json_size)
    if bin_kind != 0x004E4942 or 20 + json_size + 8 + bin_size != len(data):
        raise DonorFileImportError("glb", "Invalid GLB BIN chunk.")
    return doc, bytearray(data[20 + json_size + 8 :])


def _write_glb_chunks(path: Path, doc: dict[str, Any], binary: bytearray) -> None:
    buffers = doc.get("buffers")
    if not isinstance(buffers, list) or not buffers or not isinstance(buffers[0], dict):
        raise DonorFileImportError("glb", "GLB has no buffer 0 entry to rewrite.")
    _pad4(binary)
    # Baked images were appended, and a reader refuses a buffer shorter than its data.
    buffers[0]["byteLength"] = len(binary)
    json_bytes = bytearray(json.dumps(doc, separators=(",", ":"), allow_nan=False).encode("utf-8"))
    _pad4(json_bytes, b" ")
    total = 12 + 8 + len(json_bytes) + 8 + len(binary)
    if total > MAX_GLB_BYTES:
        raise DonorFileImportError(
            "glb",
            f"Rewritten GLB of {total} bytes exceeds the GLB byte budget of {MAX_GLB_BYTES} bytes.",
        )
    out = bytearray()
    out.extend(struct.pack("<4sII", b"glTF", 2, total))
    out.extend(struct.pack("<II", len(json_bytes), 0x4E4F534A))
    out.extend(json_bytes)
    out.extend(struct.pack("<II", len(binary), 0x004E4942))
    out.extend(binary)
    path.write_bytes(out)


def _image_blob(doc: dict[str, Any], binary: bytearray, image_index: int, context: str) -> bytes:
    images = doc.get("images", [])
    if not isinstance(images, list) or not (type(image_index) is int and 0 <= image_index < len(images)):
        raise DonorFileImportError(context, f"Invalid image index {image_index}.")
    image = images[image_index]
    if not isinstance(image, dict) or "uri" in image or "bufferView" not in image:
        raise DonorFileImportError(context, "Only embedded GLB images are supported.")
    view_index = image["bufferView"]
    views = doc.get("bufferViews", [])
    if not isinstance(views, list) or not (type(view_index) is int and 0 <= view_index < len(views)):
        raise DonorFileImportError(
            context, f"Image {image_index} references invalid bufferView index {view_index!r}."
        )
    view = views[view_index]
    if not isinstance(view, dict):
        raise DonorFileImportError(context, f"Image {image_index} bufferView is not an object.")
    byte_offset = view.get("byteOffset", 0)
    byte_length = view.get("byteLength")
    if type(byte_offset) is not int or type(byte_length) is not int:
        raise DonorFileImportError(
            context, f"Image {image_index} bufferView has no integer byteOffset/byteLength."
        )
    start = byte_offset
    end = start + byte_length
    if not (0 <= start <= end <= len(binary)):
        raise DonorFileImportError(context, "Image bufferView out of bounds.")
    if type(view.get("buffer")) is not int or view["buffer"] != 0:
        raise DonorFileImportError(context, "Embedded image must reference buffer 0.")
    return bytes(binary[start:end])


class UnreadableMapError(DonorFileImportError):
    """One map's picture data is damaged. Only its own material loses its colours."""


def _decode_mask(blob: bytes, name: str, decode_budget: list[int]) -> "np.ndarray":
    try:
        with Image.open(io.BytesIO(blob)) as handle:
            if handle.width <= 0 or handle.height <= 0:
                raise DonorFileImportError("paint", f"Mask '{name}' has empty dimensions.")
            if handle.width > MAX_TEXTURE_DIMENSION or handle.height > MAX_TEXTURE_DIMENSION:
                raise DonorFileImportError(
                    "paint", f"Mask '{name}' exceeds {MAX_TEXTURE_DIMENSION}x{MAX_TEXTURE_DIMENSION}."
                )
            projected_pixels = decode_budget[0] + handle.width * handle.height
            if projected_pixels > MAX_DECODE_PIXELS:
                raise DonorFileImportError(
                    "paint",
                    f"Mask decode pixel budget for the whole bake exceeded: {projected_pixels} pixels "
                    f"decoded so far, limit {MAX_DECODE_PIXELS} pixels "
                    f"({MAX_DECODE_PIXELS // (1024 * 1024)} Mi).",
                )
            decode_budget[0] = projected_pixels
            rgb = handle.convert("RGB")
            longest = max(rgb.size)
            if longest > MAX_BAKED_DIMENSION:
                # Halve in whole steps, so that maps of one size stay the same size.
                step = -(-longest // MAX_BAKED_DIMENSION)
                reduced = rgb.reduce(step)
                rgb.close()
                rgb = reduced
            try:
                return np.asarray(rgb, dtype=np.float32) / 255.0
            finally:
                rgb.close()
    except DonorFileImportError:
        raise
    except Exception as error:  # Pillow raises several unrelated types on bad bytes
        raise UnreadableMapError("paint", f"Mask '{name}' is not a decodable image: {error}") from error


def _match_map_sizes(maps: "dict[str, np.ndarray | None]") -> "dict[str, np.ndarray | None]":
    """Scale smaller maps up to the largest one.

    MW5 stores a mask without detail as a small picture beside 4096 pixel maps. All
    maps of a material cover the same surface, so stretching one loses nothing.
    Maps that already have the largest size are returned as they are.
    """
    present = [pixels for pixels in maps.values() if pixels is not None]
    if not present:
        return maps
    height = max(pixels.shape[0] for pixels in present)
    width = max(pixels.shape[1] for pixels in present)
    matched: "dict[str, np.ndarray | None]" = {}
    for role, pixels in maps.items():
        if pixels is None or pixels.shape[:2] == (height, width):
            matched[role] = pixels
            continue
        channels = [
            np.asarray(Image.fromarray(pixels[..., channel]).resize((width, height), Image.Resampling.BILINEAR))
            for channel in range(3)
        ]
        matched[role] = np.clip(np.stack(channels, axis=2), 0.0, 1.0)
    return matched


# ---------------------------------------------------------------------------
# Per-material bake
# ---------------------------------------------------------------------------


def _parameter_extras(params: dict[str, dict[str, list[Any]]]) -> dict[str, list[dict[str, Any]]]:
    """Render validated parameters as GLB extras arrays (vector/scalar/switch)."""
    extras: dict[str, list[dict[str, Any]]] = {"vector": [], "scalar": [], "switch": []}
    for kind in PARAMETER_KINDS:
        for name in sorted(params.get(kind, {})):
            extras[kind].append({"name": name, "value": list(params[kind][name])})
    return extras


def _extras_parameters_equal(extras: dict[str, Any], params: dict[str, dict[str, list[Any]]]) -> bool:
    """True when GLB extras already carry exactly the validated inventory parameters."""
    for kind in PARAMETER_KINDS:
        entries = extras.get(f"{kind}Parameters")
        if not isinstance(entries, list):
            return False
        if len(entries) != len(params.get(kind, {})):
            return False
        by_name = {entry.get("name"): entry.get("value") for entry in entries if isinstance(entry, dict)}
        for name, value in params.get(kind, {}).items():
            if by_name.get(name) != value:
                return False
    return True


def _classify_texture_parameters(
    texture_parameters: Any,
) -> dict[str, list[tuple[str, int]]]:
    """Group a material's texture parameters into paint/metal/wear/normal roles."""
    groups: dict[str, list[tuple[str, int]]] = {
        "paint_mask": [],
        "metal_id": [],
        "wear": [],
        "normal": [],
        "colour_map": [],
        "other": [],
    }
    if not isinstance(texture_parameters, list):
        return groups
    for entry in texture_parameters:
        if not isinstance(entry, dict):
            continue
        name = entry.get("parameter", "")
        image = entry.get("image")
        role = entry.get("role", "other")
        if not isinstance(name, str) or type(image) is not int:
            continue
        if role == "normal" or name.lower().endswith(("normal", "normalmap")):
            groups["normal"].append((name, image))
        elif PAINT_MASK_RE.search(name):
            groups["paint_mask"].append((name, image))
        elif METAL_ID_RE.search(name):
            groups["metal_id"].append((name, image))
        elif role == "base-color" or (
            COLOUR_MAP_RE.match(name) and not COLOUR_MAP_EXCLUDED_RE.search(name)
        ):
            groups["colour_map"].append((name, image))
        elif WEAR_RE.search(name):
            groups["wear"].append((name, image))
        else:
            groups["other"].append((name, image))
    return groups


# ---------------------------------------------------------------------------
# Report entries: scene-qualified keys, safe and unique, texts within bounds
# ---------------------------------------------------------------------------


def _bounded_report_text(text: str) -> str:
    """Clamp a report text to the schema bound: no control characters, <= 1024 chars."""
    clean = "".join(ch for ch in text if ord(ch) >= 32).strip()
    if not clean:
        clean = "unspecified"
    return clean[:MAX_REPORT_TEXT_LEN]


def _add_report(
    omissions: dict[str, dict[str, str]],
    raw_key: str,
    reason: str,
    context: str,
) -> str:
    """Add one report entry with a safe, unique, schema-valid key.

    Material names can be longer than the schema's 128-character key bound or
    contain characters it refuses, so the shared helper makes the key safe and
    unique; the texts are limited to the schema's bound.
    """
    if len(omissions) >= MAX_OMISSIONS:
        raise DonorFileImportError("omissions", f"Report count would exceed limit ({MAX_OMISSIONS}).")
    key = _make_unique_id(raw_key, set(omissions), prefix="report")
    omissions[key] = {
        "reason": _bounded_report_text(reason),
        "context": _bounded_report_text(context),
    }
    return key


def _pop_material_fallback(
    omissions: dict[str, dict[str, str]], material_name: str, scene_label: str
) -> None:
    """Ownership is in the context; numeric key suffixes are not material identities."""
    for key, entry in omissions.items():
        if key.startswith("material_fallback_") and entry["context"] == f"{scene_label}.{material_name}":
            del omissions[key]
            return


# ---------------------------------------------------------------------------
# Unique matches for one purpose (map role or colour word)
# ---------------------------------------------------------------------------


def _resolve_map(
    entries: list[tuple[str, int]], role: str
) -> tuple[tuple[str, int] | None, list[str]]:
    """Pick the one map for a role: a unique match, or the exact known MW5 name.

    Returns (entry, competitors); with several matches and no exact winner the
    entry is None and every competing parameter name is returned for the report.
    """
    if len(entries) <= 1:
        return (entries[0] if entries else None), []
    exact = KNOWN_MAP_NAMES.get(role)
    if exact is not None:
        exact_entries = [entry for entry in entries if entry[0].casefold() == exact.casefold()]
        if len(exact_entries) == 1:
            return exact_entries[0], []
    return None, [name for name, _ in entries]


def _colour_candidates(params: dict[str, dict[str, list[Any]]], word: str) -> list[str]:
    return [
        name
        for name in sorted(params.get("vector", {}))
        if COLOUR_NAME_RE.search(name) and not GLOW_COLOUR_RE.search(name) and word in name.casefold()
    ]


def _find_colour(
    params: dict[str, dict[str, list[Any]]], word: str
) -> tuple[str | None, list[float] | None, list[str]]:
    """Resolve one colour parameter by word: (name, rgb, competitors).

    A unique match wins; the exact known MW5 name wins over similar names;
    otherwise competitors names every match and nothing is picked.
    """
    found = _colour_candidates(params, word)
    if len(found) > 1:
        exact = KNOWN_COLOUR_NAMES.get(word)
        if exact is not None:
            exact_found = [name for name in found if name.casefold() == exact.casefold()]
            if len(exact_found) == 1:
                found = exact_found
    if len(found) != 1:
        return None, None, found
    name = found[0]
    return name, [float(value) for value in params["vector"][name][:3]], found


def _find_plain_colour(
    params: dict[str, dict[str, list[Any]]], pattern: "re.Pattern[str]"
) -> tuple[tuple[str, list[float]] | None, list[str]]:
    """The colour of a material without masks: (entry, competitors)."""
    found = [name for name in sorted(params.get("vector", {})) if pattern.search(name)]
    if len(found) != 1:
        return None, found
    name = found[0]
    clamped = [min(1.0, max(0.0, float(value))) for value in params["vector"][name][:3]]
    return (name, clamped), []


def _scalar_name(params: dict[str, dict[str, list[Any]]], name: str) -> str | None:
    """The supplied spelling of a scalar parameter, or None when it isn't there."""
    return next((given for given in params.get("scalar", {}) if given.casefold() == name.casefold()), None)


def _share(params: dict[str, dict[str, list[Any]]], name: str, default: float) -> float:
    """A scalar parameter as a share between 0 and 1. Names ignore case, like everywhere else."""
    value = params.get("scalar", {}).get(_scalar_name(params, name))
    return min(1.0, max(0.0, float(value[0]))) if value else default


def _bake_albedo(
    mask: "np.ndarray | None",
    metal_id: "np.ndarray | None",
    wear: "np.ndarray | None",
    colours: list[list[float]],
    metal_rgb: list[float],
    dirt: tuple[list[float], float],
    grime: tuple[list[float], float],
) -> "np.ndarray":
    """Linear-light colour of every texel: metal, paint over it, then wear and dirt."""
    maps = [m for m in (mask, metal_id, wear) if m is not None]
    height, width = maps[0].shape[:2]
    if any(other.shape != maps[0].shape for other in maps):
        raise ValueError("Maps of one material must be matched in size before the bake.")

    brightness = np.full((height, width), METAL_BRIGHTNESS[0], dtype=np.float32)
    if metal_id is not None:
        total = metal_id.sum(axis=2)
        mixed = metal_id @ np.asarray(METAL_BRIGHTNESS, dtype=np.float32)
        brightness = np.where(total > 0, mixed / np.maximum(total, 1e-6), brightness)
    albedo = brightness[..., None] * np.asarray(metal_rgb, dtype=np.float32)

    if mask is not None:
        amount = mask[..., 0]
        share = np.clip(mask[..., 1:] / np.maximum(amount, 1e-6)[..., None], 0.0, 1.0)
        primary, secondary, tertiary = (np.asarray(colour, dtype=np.float32) for colour in colours)
        paint = primary + (secondary - primary) * share[..., :1]
        paint = paint + (tertiary - paint) * share[..., 1:]
        covered = np.clip(amount / PAINT_EDGE, 0.0, 1.0)
        if wear is not None:
            covered = covered * (1.0 - wear[..., 0])
        albedo = albedo + (paint * amount[..., None] - albedo) * covered[..., None]

    if wear is not None:
        for channel, (colour, strength) in ((1, dirt), (2, grime)):
            weight = (wear[..., channel] * strength)[..., None]
            albedo = albedo + (np.asarray(colour, dtype=np.float32) - albedo) * weight
    return np.clip(albedo, 0.0, 1.0)


def _to_srgb(linear: "np.ndarray") -> "np.ndarray":
    return np.where(linear <= 0.0031308, linear * 12.92, 1.055 * np.maximum(linear, 0.0031308) ** (1 / 2.4) - 0.055)


def _encode_png(rgb: "np.ndarray") -> bytes:
    pixels = (rgb * 255.0 + 0.5).astype(np.uint8)
    image = Image.fromarray(pixels, "RGB")
    buffer = io.BytesIO()
    image.save(buffer, format="PNG")
    payload = buffer.getvalue()
    if len(payload) > MAX_BAKED_PNG_BYTES:
        raise DonorFileImportError("paint", "Baked albedo PNG exceeds 64 MiB.")
    return payload


# ---------------------------------------------------------------------------
# Scene-level driver
# ---------------------------------------------------------------------------


def _report_parts(text: str) -> list[str]:
    clean = "".join(ch for ch in text if ord(ch) >= 32).strip()
    # Keep quoted parameter names intact, including spaces inside real names.
    tokens = re.findall(r'''(?:'(?:\\.|[^'\\])*'|"(?:\\.|[^"\\])*"|[^\s'"]+|['"])+''', clean)
    parts: list[str] = []
    line = ""
    for token in tokens:
        while len(token) > MAX_REPORT_TEXT_LEN:
            if line:
                parts.append(line)
                line = ""
            parts.append(token[:MAX_REPORT_TEXT_LEN])
            token = token[MAX_REPORT_TEXT_LEN:]
        if len(line) + len(token) + bool(line) > MAX_REPORT_TEXT_LEN:
            parts.append(line)
            line = ""
        line = f"{line} {token}" if line else token
    if line:
        parts.append(line)
    return parts


def _paint_requirements(mask, wear) -> tuple[tuple[bool, bool, bool], bool]:
    if mask is None:
        return (False, False, False), True
    amount = mask[..., 0]
    share = np.clip(mask[..., 1:] / np.maximum(amount, 1e-6)[..., None], 0.0, 1.0)
    covered = np.clip(amount / PAINT_EDGE, 0.0, 1.0)
    if wear is not None:
        covered = covered * (1.0 - wear[..., 0])
    active = (covered * amount) > 0
    needed = (
        bool((active & (share[..., 0] < 1) & (share[..., 1] < 1)).any()),
        bool((active & (share[..., 0] > 0) & (share[..., 1] < 1)).any()),
        bool((active & (share[..., 1] > 0)).any()),
    )
    return needed, bool((covered < 1).any())


def _resolve_wear_layers(params, wear, used, notes, errors):
    layers = []
    for channel, word in ((1, "dirt"), (2, "grime")):
        if wear is None or not wear[..., channel].any():
            layers.append(([0.0, 0.0, 0.0], 0.0))
            continue
        strength_name = f"{word.capitalize()}Strength"
        supplied_strength = _scalar_name(params, strength_name)
        strength = _share(params, strength_name, 1.0)
        if strength == 0:
            used.append(supplied_strength)
            notes.append(f"{strength_name}=0; {word} layer disabled.")
            layers.append(([0.0, 0.0, 0.0], 0.0))
            continue
        colour_name, rgb, competitors = _find_colour(params, word)
        if colour_name is None:
            if competitors:
                errors.append(f"Ambiguous {word} colour: {competitors}.")
            else:
                notes.append(f"Missing {KNOWN_COLOUR_NAMES[word]}; {word} layer switched off.")
            layers.append(([0.0, 0.0, 0.0], 0.0))
            continue
        used.append(colour_name)
        if supplied_strength is not None:
            used.append(supplied_strength)
        else:
            notes.append(f"Missing {strength_name}; strength assumed 1.0.")
        layers.append((rgb, strength))
    return layers


def _material_report(
    omissions: dict[str, dict[str, str]],
    key: str,
    context: str,
    outcome: str,
    notes: list[str],
    supplied: set[str],
    used: list[str],
    *,
    reserve: bool = False,
    replace_fallback: bool = False,
) -> None:
    unused = sorted(supplied - set(used))
    details = [outcome, *notes]
    if used:
        details.append("Used: " + ", ".join(repr(name) for name in sorted(set(used))) + ".")
    if unused:
        details.append("Left out of this albedo: " + ", ".join(repr(name) for name in unused) + ".")
    parts = _report_parts(" ".join(details))
    fallback_key = next((name for name, entry in omissions.items()
                         if name.startswith("material_fallback_") and entry["context"] == context), None)
    fallback_count = int(fallback_key is not None)
    if len(omissions) - fallback_count + len(parts) > MAX_OMISSIONS:
        raise DonorFileImportError("omissions", f"Report count would exceed limit ({MAX_OMISSIONS}).")
    if reserve:
        return
    if replace_fallback:
        scene_label, material_name = context.split(".", 1)
        _pop_material_fallback(omissions, material_name, scene_label)
    elif fallback_key is not None:
        omissions[fallback_key] = {"reason": parts[0], "context": context}
        parts = parts[1:]
    for part in parts:
        _add_report(omissions, key, part, context)


def _require_bake_capacity(doc: dict[str, Any], manifest: dict[str, Any]) -> None:
    for name in ("images", "bufferViews", "textures"):
        if name not in doc:
            doc[name] = []
        if not isinstance(doc[name], list):
            raise DonorFileImportError("glb", f"GLB '{name}' is not an array.")
    buffers = doc.get("buffers")
    if not isinstance(buffers, list) or not buffers or not isinstance(buffers[0], dict):
        raise DonorFileImportError("glb", "GLB has no buffer 0 entry to rewrite.")
    if len(doc["images"]) >= MAX_IMAGES:
        raise DonorFileImportError("paint", f"Image count would exceed limit ({MAX_IMAGES}).")
    if len(manifest) >= MAX_TEXTURES or len(doc["textures"]) >= MAX_TEXTURES:
        raise DonorFileImportError("textures", f"Texture count would exceed limit ({MAX_TEXTURES}).")


def _bound_albedo_inputs(doc, pbr, groups) -> list[str]:
    binding = pbr["baseColorTexture"]
    textures = doc.get("textures", [])
    if not isinstance(binding, dict) or type(binding.get("index")) is not int:
        raise DonorFileImportError("glb", "Invalid baseColorTexture binding.")
    index = binding["index"]
    if not 0 <= index < len(textures) or not isinstance(textures[index], dict):
        raise DonorFileImportError("glb", "Invalid baseColorTexture index.")
    image = textures[index].get("source")
    return [parameter for entries in groups.values() for parameter, candidate in entries if candidate == image]


def _append_albedo(
    doc: dict[str, Any], binary: bytearray, material: dict[str, Any], png: bytes, used: list[str]
) -> None:
    """Measure the exact prospective JSON and padded chunks before growing the BIN."""
    images, views, textures = (doc[key] for key in ("images", "bufferViews", "textures"))
    offset = (len(binary) + 3) // 4 * 4
    views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(png)})
    images.append({
        "name": _sanitize_stable_id(f"{material['name']}_baked_albedo", "img"),
        "bufferView": len(views) - 1, "mimeType": "image/png",
    })
    textures.append({"source": len(images) - 1})
    pbr = material["pbrMetallicRoughness"]
    pbr["baseColorTexture"] = {"index": len(textures) - 1}
    pbr["baseColorFactor"] = [1.0, 1.0, 1.0, 1.0]
    material["extras"]["bakedAlbedo"] = {"fromParameters": sorted(set(used))}
    padded_binary_size = (offset + len(png) + 3) // 4 * 4
    doc["buffers"][0]["byteLength"] = padded_binary_size
    json_size = len(json.dumps(doc, separators=(",", ":"), allow_nan=False).encode("utf-8"))
    projected = 28 + (json_size + 3) // 4 * 4 + padded_binary_size
    if projected > MAX_GLB_BYTES:
        raise DonorFileImportError(
            "paint", f"Appending the baked albedo would take the GLB to {projected} bytes, "
            f"past the GLB byte budget of {MAX_GLB_BYTES} bytes; refusing before the addition."
        )
    _pad4(binary)
    binary.extend(png)


def _bake_material(
    doc: dict[str, Any], binary: bytearray, material: dict[str, Any],
    params: dict[str, Any], run_dir: Path, manifest: dict[str, Any],
    omissions: dict[str, dict[str, str]], scene_label: str, decode_budget: list[int],
    normal_notes: list[str],
) -> tuple[bool, bool]:
    """Own one material's decoded arrays until its outcome has been published."""
    name = material["name"]
    extras = material.setdefault("extras", {})
    pbr = material.setdefault("pbrMetallicRoughness", {})
    if not isinstance(extras, dict) or not isinstance(pbr, dict):
        raise DonorFileImportError("glb", "Material extras and PBR must be objects.")
    context = f"{scene_label}.{name}"
    rendered = _parameter_extras(params)
    changed = False
    if any(f"{kind}Parameters" in extras for kind in PARAMETER_KINDS):
        if not _extras_parameters_equal(extras, params):
            raise DonorFileImportError(
                "material_parameters", f"GLB extras parameters for material '{name}' disagree with the inventory."
            )
    elif any(rendered.values()):
        for kind in PARAMETER_KINDS:
            extras[f"{kind}Parameters"] = rendered[kind]
        changed = True

    groups = _classify_texture_parameters(extras.get("textureParameters"))
    supplied = {parameter for entries in groups.values() for parameter, _ in entries}
    supplied.update(parameter for kind in PARAMETER_KINDS for parameter in params.get(kind, {}))
    used: list[str] = []
    notes = list(normal_notes)
    omitted_parameters = extras.get("omittedParameters", [])
    if not isinstance(omitted_parameters, list) or any(not isinstance(note, str) for note in omitted_parameters):
        raise DonorFileImportError("glb", "Omitted parameters must be an array of texts.")
    notes.extend(omitted_parameters)

    def report(kind: str, outcome: str, *, reserve: bool = False, replace: bool = False) -> None:
        _material_report(omissions, f"{kind}_{scene_label}_{name}", context, outcome,
                         notes, supplied, used, reserve=reserve, replace_fallback=replace)

    if GLASS_RE.search(f"{name} {extras.get('slotName', name)}"):
        outcome = "Material is glass; glass stays glass; no albedo bake."
        tint, competitors = _find_plain_colour(params, GLASS_TINT_RE)
        if "baseColorTexture" in pbr:
            outcome += " Finished source albedo is kept."
            used.extend(_bound_albedo_inputs(doc, pbr, groups))
        elif tint is not None:
            used.append(tint[0])
            outcome += f" Outside tint from '{tint[0]}' sets baseColorFactor."
        elif competitors:
            notes.append(f"Ambiguous outside tints: {competitors}; no tint applied.")
        tinted = tint is not None and "baseColorTexture" not in pbr
        report("glass_material", outcome, reserve=True, replace=tinted)
        if tinted:
            pbr["baseColorFactor"] = [*tint[1], 1.0]
            changed = True
        report("glass_material", outcome, replace=tinted)
        return changed, False

    if "baseColorTexture" in pbr:
        used.extend(_bound_albedo_inputs(doc, pbr, groups))
        report("kept_albedo", "Finished source albedo is kept untouched; no bake.")
        return changed, False

    # Keep the established MW5 priority: paint masks, finished maps, metal, plain colour.
    if groups["paint_mask"]:
        roles = ("paint_mask", "wear")
    elif groups["colour_map"]:
        roles = ("colour_map",)
    elif groups["metal_id"]:
        roles = ("metal_id", "wear")
    else:
        plain, competitors = _find_plain_colour(params, PLAIN_METAL_RE)
        if plain is not None:
            used.append(plain[0])
            outcome = f"Parameter '{plain[0]}' applied as one plain colour."
            report("plain_colour", outcome, reserve=True, replace=True)
            pbr["baseColorFactor"] = [*plain[1], 1.0]
            report("plain_colour", outcome, replace=True)
            return True, False
        if competitors:
            report("ambiguous_colour", f"No albedo baked; plain fallback stays. Competing plain colours: {competitors}.")
        elif groups["wear"]:
            report("missing_parameter", "No albedo baked; plain fallback stays. No paint/metal/finished colour source.")
        else:
            report("no_paint_source", "No paint-like source; plain fallback stays; no albedo baked.")
        return changed, False

    chosen = {}
    conflicts = []
    for role in roles:
        entry, competitors = _resolve_map(groups[role], role)
        chosen[role] = entry
        if competitors:
            conflicts.append(f"Ambiguous {role} maps: {competitors}.")
    if conflicts:
        notes.extend(conflicts)
        report("ambiguous_map", "No albedo baked; plain fallback stays.")
        return changed, False
    if not HAVE_IMAGE_LIBS:
        report("paint_bake_unavailable", "NumPy/Pillow unavailable; no albedo baked; plain fallback stays.")
        return changed, False

    _require_bake_capacity(doc, manifest)
    report("baked_albedo", "Albedo baked; approximation of the MW5 shader.", reserve=True, replace=True)

    def decode(role: str):
        entry = chosen.get(role)
        if entry is None:
            return None
        parameter, image = entry
        used.append(parameter)
        return _decode_mask(_image_blob(doc, binary, image, f"paint.{name}"), parameter, decode_budget)

    def keep_fallback(kind: str, reasons: list[str]) -> tuple[bool, bool]:
        # Inputs looked at before the refusal were not used for anything in the end.
        used.clear()
        notes.extend(reasons)
        report(kind, "No albedo baked; plain fallback stays.")
        return changed, False

    if "colour_map" in roles:
        try:
            pixels = decode("colour_map")
        except UnreadableMapError as error:
            return keep_fallback("unreadable_map", [str(error)])
        outcome = (
            f"Finished colour map '{chosen['colour_map'][0]}' copied without shader baking; "
            "RGB conversion, reduction to at most 2048 and PNG re-encoding apply."
        )
    else:
        try:
            maps = {"paint_mask": decode("paint_mask"), "wear": decode("wear")}
        except UnreadableMapError as error:
            return keep_fallback("unreadable_map", [str(error)])
        decoded_sizes = {role: pixels.shape[:2] for role, pixels in maps.items() if pixels is not None}
        maps = _match_map_sizes(maps)
        needed, metal_visible = _paint_requirements(maps["paint_mask"], maps["wear"])
        metal_id = None
        if metal_visible:
            metal_entry, competitors = _resolve_map(groups["metal_id"], "metal_id")
            if competitors:
                return keep_fallback("ambiguous_map", [f"Ambiguous metal_id maps: {competitors}."])
            chosen["metal_id"] = metal_entry
            try:
                metal_id = decode("metal_id")
            except UnreadableMapError as error:
                return keep_fallback("unreadable_map", [str(error)])
        if metal_id is not None:
            decoded_sizes["metal_id"] = metal_id.shape[:2]
            size_before = next((pixels.shape for pixels in maps.values() if pixels is not None), None)
            maps = _match_map_sizes({**maps, "metal_id": metal_id})
            metal_id = maps["metal_id"]
            if size_before is not None and size_before != metal_id.shape:
                # Stretching blends neighbouring texels, which can bring in another colour.
                needed, _ = _paint_requirements(maps["paint_mask"], maps["wear"])
        mask, wear = maps["paint_mask"], maps["wear"]
        colours = [[0.0, 0.0, 0.0] for _ in range(3)]
        errors = []
        assumptions: list[str] = []
        if len(set(decoded_sizes.values())) > 1:
            sizes = ", ".join(
                f"'{chosen[role][0]}' {size[1]}x{size[0]}" for role, size in decoded_sizes.items()
            )
            assumptions.append(f"Maps of different sizes ({sizes}) scaled up to the largest.")
        if mask is not None:
            for index, (word, required) in enumerate(zip(("primary", "secondary", "tertiary"), needed)):
                if not required:
                    continue
                colour_name, rgb, competitors = _find_colour(params, word)
                if colour_name is None:
                    errors.append(f"Missing or ambiguous {word} colour ({KNOWN_COLOUR_NAMES[word]}): {competitors}.")
                else:
                    colours[index] = rgb
                    used.append(colour_name)
        else:
            notes.append("MetalID without a paint mask: no paint mask supplied.")

        metal_rgb = [1.0, 1.0, 1.0]
        if metal_visible:
            metal_name, resolved_metal, competitors = _find_colour(params, "metal")
            if metal_name is not None:
                metal_rgb = resolved_metal
                used.append(metal_name)
            elif competitors:
                errors.append(f"Ambiguous metal colour: {competitors}.")
            elif metal_id is not None:
                errors.append("Missing metal colour (MetalColorMultiplier) for MetalID.")
            else:
                assumptions.append("Missing MetalColorMultiplier without MetalID; neutral default [1.0, 1.0, 1.0] assumed.")

        layers = _resolve_wear_layers(params, wear, used, assumptions, errors)
        if errors:
            return keep_fallback("missing_parameter", errors)
        notes.extend(assumptions)
        outcome = "Albedo baked; approximation of the MW5 shader (no lighting)."
        if mask is None:
            outcome += " The baked albedo is bare metal only."
        report("baked_albedo", outcome, reserve=True, replace=True)
        pixels = _to_srgb(_bake_albedo(mask, metal_id, wear, colours, metal_rgb, layers[0], layers[1]))

    # Every consumed name remains in extras and the material's report.
    report("baked_albedo", outcome, reserve=True, replace=True)
    png = _encode_png(pixels)
    dest_rel = f"textures/baked/{scene_label}/{_sanitize_stable_id(name, 'mat')}_albedo.png"
    if len(dest_rel) > 1024 or any(
        entry.get("path", "").casefold() == dest_rel.casefold() for entry in manifest.values()
    ):
        raise DonorFileImportError("paint", f"Invalid or occupied baked texture destination: {dest_rel}")
    _append_albedo(doc, binary, material, png, used)
    dest_path = run_dir.joinpath(*dest_rel.split("/"))
    dest_path.parent.mkdir(parents=True, exist_ok=True)
    dest_path.write_bytes(png)
    manifest_key = _make_unique_id(f"baked_albedo_{name}", set(manifest), "texture")
    manifest[manifest_key] = {
        "path": dest_rel, "sha256": _sha256_file(dest_path), "role": "base-color",
        "material": _sanitize_stable_id(name, "mat"),
    }
    report("baked_albedo", outcome, replace=True)
    return True, True


def apply_paint_to_scene(
    glb_path: Path, run_dir: Path, scene_params: dict[str, Any],
    textures_manifest: dict[str, dict[str, Any]], omissions: dict[str, dict[str, str]],
    *, scene_label: str, decode_budget: list[int] | None = None,
) -> dict[str, Any]:
    """Bake scene materials, sharing the import's decode budget across both scenes."""
    doc, binary = _read_glb_chunks(glb_path)
    for container in ("images", "bufferViews", "textures", "materials"):
        if container in doc and not isinstance(doc[container], list):
            raise DonorFileImportError("glb", f"GLB '{container}' is not an array.")
    materials = doc.get("materials", [])
    if len(materials) > MAX_MATERIALS_PER_SCENE:
        raise DonorFileImportError("paint", "Material count exceeds limit.")
    by_name = {m.get("name"): m for m in materials if isinstance(m, dict)}
    for material_name in scene_params:
        if material_name not in by_name:
            raise DonorFileImportError(
                "material_parameters",
                f"Scene '{scene_label}' parameter entry names unknown material '{material_name}'.",
            )
    if decode_budget is None:
        decode_budget = [0]
    normal_notes = _enforce_single_normal(doc, textures_manifest, scene_label)
    changed = False
    baked = []
    for material in materials:
        if not isinstance(material, dict) or not isinstance(material.get("name"), str):
            continue
        name = material["name"]
        modified, was_baked = _bake_material(
            doc, binary, material, scene_params.get(name, {"vector": {}, "scalar": {}, "switch": {}}),
            run_dir, textures_manifest, omissions, scene_label, decode_budget, normal_notes.get(name, []),
        )
        changed |= modified
        if was_baked:
            baked.append(name)
    if baked:
        omissions.pop("unbaked_skin_shader", None)
    if changed:
        _write_glb_chunks(glb_path, doc, binary)
    return {"baked": baked, "sha256": _sha256_file(glb_path), "bytes": glb_path.stat().st_size}


def _enforce_single_normal(
    doc: dict[str, Any], textures_manifest: dict[str, dict[str, Any]], scene_label: str,
) -> dict[str, list[str]]:
    """Demote unused normals and return notes for their material's outcome."""
    notes: dict[str, list[str]] = {}
    textures = doc.get("textures", [])
    path_prefix = "textures/cockpit/embedded/" if scene_label == "cockpit" else "textures/embedded/"
    for material in doc.get("materials", []):
        if not isinstance(material, dict):
            continue
        name = material.get("name")
        manifest_name = _sanitize_stable_id(name, "mat") if isinstance(name, str) else None
        normal_ref = material.get("normalTexture")
        normal_image = None
        if isinstance(normal_ref, dict) and type(normal_ref.get("index")) is int:
            index = normal_ref["index"]
            texture = textures[index] if 0 <= index < len(textures) else None
            if isinstance(texture, dict) and type(texture.get("source")) is int:
                normal_image = texture["source"]
        normal_suffix = f"embedded/image_{normal_image}." if normal_image is not None else None
        extras = material.get("extras")
        if not isinstance(extras, dict):
            extras = {}
        entries = extras.get("textureParameters", [])
        if not isinstance(entries, list):
            raise DonorFileImportError("glb", "Texture parameters must be an array.")
        param_by_image = {entry.get("image"): entry.get("parameter") for entry in entries if isinstance(entry, dict)}
        for entry in textures_manifest.values():
            path = entry.get("path", "")
            if not path.startswith(path_prefix) or entry.get("material") != manifest_name or entry.get("role") != "normal":
                continue
            if normal_suffix is not None and normal_suffix in path:
                continue
            entry["role"] = "other"
            match = re.fullmatch(r"textures/(?:cockpit/)?embedded/image_(\d+)\.(?:png|jpg)", path)
            parameter = param_by_image.get(int(match.group(1)) if match else None, "unknown parameter")
            if normal_image is None:
                note = f"No surface normal map was bound; '{parameter}' kept as role 'other'."
            else:
                note = f"Additional normal '{parameter}' kept as role 'other'."
            notes.setdefault(name, []).append(note)
    return notes

