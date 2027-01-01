"""Bake one plain albedo image per MW5 material from the donor's own parameters.

Issue #1410. The MW5 mech shader does not ship a finished albedo: each material
instance carries raw masks (RGB paint mask, MetalID, scratch/dirt/grime wear,
normals) plus scalar/vector/switch parameters, and the default skin asset
(.../Skins/<Chassis>_Default_SKN) retints material instances per slot. The C#
extractor carries those maps and parameters into the neutral inventory
(`material_parameters` + GLB material extras); this module bakes them into one
plain albedo PNG per material so an MW5 import is no longer flat 0.65 grey.

The bake approximates the MW5 shader and is recorded as such in the import report
(omissions `mw5_shader_approximation_*` and `baked_albedo_*`). What the maps mean was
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
one the GLB material's normalTexture uses. A missing parameter is reported by
name in an omission and the material keeps its plain fallback; no colour is
ever invented silently.
"""

from __future__ import annotations

import io
import json
import re
import struct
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
MAX_DECODE_PIXELS = 64 * 1024 * 1024  # total mask pixels decoded per bake
MAX_BAKED_PNG_BYTES = 64 * 1024 * 1024
MAX_IMAGES = 256  # GLB images after baking
MAX_TEXTURES = 256  # donor-import.json texture manifest entries

STABLE_ID_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.-]*$")

# Brightness of the metals that MetalID marks red, green and blue, before the material's
# own metal colour. Only the difference between them is known, so these are kept close.
METAL_BRIGHTNESS = (0.16, 0.24, 0.20)
# Paint below this share of the mask's red channel has worn through to the metal.
PAINT_EDGE = 0.25
# Each map is 4096 pixels wide; the baked image is made at half that size.
MAX_BAKED_DIMENSION = 2048

PAINT_MASK_RE = re.compile(r"paint.*(mask|rgb)|rgb.*paint", re.IGNORECASE)
METAL_ID_RE = re.compile(r"metal.*(id|mask)|(id|mask).*metal", re.IGNORECASE)
COLOUR_MAP_RE = re.compile(r"^colou?r", re.IGNORECASE)
WEAR_RE = re.compile(r"scratch|dirt|grime|wear|grunge", re.IGNORECASE)
COLOUR_NAME_RE = re.compile(r"colour|color", re.IGNORECASE)
GLASS_RE = re.compile(r"glass|window", re.IGNORECASE)
# The tint of MW5's cockpit glass as seen from outside, and the dark metal of its weapons.
GLASS_TINT_RE = re.compile(r"albedo.*outside", re.IGNORECASE)
PLAIN_METAL_RE = re.compile(r"^black metal colou?r$", re.IGNORECASE)

PARAMETER_KINDS = ("vector", "scalar", "switch")


# ---------------------------------------------------------------------------
# Closed, bounded validation of the inventory's `material_parameters` object
# ---------------------------------------------------------------------------


def _validate_parameter_name(value: Any, context: str) -> str:
    if (
        not isinstance(value, str)
        or not (1 <= len(value) <= 128)
        or not value.isprintable()
    ):
        raise DonorFileImportError(context, f"Invalid material parameter name: {value!r}.")
    return value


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
        if folded in seen_folded and seen_folded[folded] != name:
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
    if not isinstance(doc, dict) or doc.get("asset", {}).get("version") != "2.0":
        raise DonorFileImportError("glb", "Unsupported GLB asset version.")
    bin_size, bin_kind = struct.unpack_from("<II", data, 20 + json_size)
    if bin_kind != 0x004E4942 or 20 + json_size + 8 + bin_size != len(data):
        raise DonorFileImportError("glb", "Invalid GLB BIN chunk.")
    return doc, bytearray(data[20 + json_size + 8 :])


def _write_glb_chunks(path: Path, doc: dict[str, Any], binary: bytearray) -> None:
    _pad4(binary)
    # Baked images were appended, and a reader refuses a buffer shorter than its data.
    doc["buffers"][0]["byteLength"] = len(binary)
    json_bytes = bytearray(json.dumps(doc, separators=(",", ":"), allow_nan=False).encode("utf-8"))
    _pad4(json_bytes, b" ")
    total = 12 + 8 + len(json_bytes) + 8 + len(binary)
    if total > 512 * 1024 * 1024:
        raise DonorFileImportError("glb", "Rewritten GLB exceeds the 512 MiB budget.")
    out = bytearray()
    out.extend(struct.pack("<4sII", b"glTF", 2, total))
    out.extend(struct.pack("<II", len(json_bytes), 0x4E4F534A))
    out.extend(json_bytes)
    out.extend(struct.pack("<II", len(binary), 0x004E4942))
    out.extend(binary)
    path.write_bytes(out)


def _image_blob(doc: dict[str, Any], binary: bytearray, image_index: int, context: str) -> bytes:
    images = doc.get("images", [])
    if not (type(image_index) is int and 0 <= image_index < len(images)):
        raise DonorFileImportError(context, f"Invalid image index {image_index}.")
    image = images[image_index]
    if not isinstance(image, dict) or "uri" in image or "bufferView" not in image:
        raise DonorFileImportError(context, "Only embedded GLB images are supported.")
    views = doc.get("bufferViews", [])
    view = views[image["bufferView"]]
    start = view.get("byteOffset", 0) + 0
    end = start + view["byteLength"]
    if not (0 <= start <= end <= len(binary)):
        raise DonorFileImportError(context, "Image bufferView out of bounds.")
    return bytes(binary[start:end])


def _decode_mask(blob: bytes, name: str, decode_budget: list[int]) -> "np.ndarray":
    try:
        with Image.open(io.BytesIO(blob)) as handle:
            if handle.width <= 0 or handle.height <= 0:
                raise DonorFileImportError("paint", f"Mask '{name}' has empty dimensions.")
            if handle.width > MAX_TEXTURE_DIMENSION or handle.height > MAX_TEXTURE_DIMENSION:
                raise DonorFileImportError(
                    "paint", f"Mask '{name}' exceeds {MAX_TEXTURE_DIMENSION}x{MAX_TEXTURE_DIMENSION}."
                )
            decode_budget[0] += handle.width * handle.height
            if decode_budget[0] > MAX_DECODE_PIXELS:
                raise DonorFileImportError("paint", "Mask decode pixel budget exceeded.")
            rgb = handle.convert("RGB")
            longest = max(rgb.size)
            if longest > MAX_BAKED_DIMENSION:
                # Halve in whole steps, so that maps of one size stay the same size.
                step = -(-longest // MAX_BAKED_DIMENSION)
                rgb = rgb.reduce(step)
            return np.asarray(rgb, dtype=np.float32) / 255.0
    except DonorFileImportError:
        raise
    except Exception as error:  # Pillow raises several unrelated types on bad bytes
        raise DonorFileImportError("paint", f"Mask '{name}' is not a decodable image: {error}") from error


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
        elif COLOUR_MAP_RE.search(name):
            groups["colour_map"].append((name, image))
        elif WEAR_RE.search(name):
            groups["wear"].append((name, image))
        else:
            groups["other"].append((name, image))
    return groups


def _find_colour(params: dict[str, dict[str, list[Any]]], *words: str) -> tuple[str, list[float]] | None:
    """The first vector parameter that is a colour and has all these words in its name."""
    for name in sorted(params.get("vector", {})):
        folded = name.casefold()
        if COLOUR_NAME_RE.search(name) and all(word in folded for word in words):
            return name, [float(value) for value in params["vector"][name][:3]]
    return None


def _paint_colours(params: dict[str, dict[str, list[Any]]]) -> list[tuple[str, list[float]] | None]:
    """The primary, secondary and tertiary paint colour; None for one that is missing."""
    return [_find_colour(params, word) for word in ("primary", "secondary", "tertiary")]


def _find_plain_colour(params: dict[str, dict[str, list[Any]]], pattern: "re.Pattern[str]") -> tuple[str, list[float]] | None:
    """The colour of a material without masks, when it has exactly one parameter for it."""
    found = [name for name in sorted(params.get("vector", {})) if pattern.search(name)]
    if len(found) != 1:
        return None
    return found[0], [min(1.0, max(0.0, float(value))) for value in params["vector"][found[0]][:3]]


def _share(params: dict[str, dict[str, list[Any]]], name: str, default: float) -> float:
    """A scalar parameter as a share between 0 and 1."""
    value = params.get("scalar", {}).get(name)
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
        raise DonorFileImportError(
            "paint", "Mask maps for one material have different dimensions; refusing to guess a resample."
        )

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


def apply_paint_to_scene(
    glb_path: Path,
    run_dir: Path,
    scene_params: dict[str, Any],
    textures_manifest: dict[str, dict[str, Any]],
    omissions: dict[str, dict[str, str]],
    *,
    scene_label: str,
) -> dict[str, Any]:
    """Inject carried parameters into the GLB extras and bake one albedo per material.

    Mutates the GLB file at `glb_path`, the texture manifest and the omissions
    report in place. Returns a summary dict with the new GLB digest and bytes.
    """
    doc, binary = _read_glb_chunks(glb_path)
    materials = doc.get("materials", [])
    if not isinstance(materials, list) or len(materials) > MAX_MATERIALS_PER_SCENE:
        raise DonorFileImportError("paint", "Material count exceeds limit.")
    by_name = {m.get("name"): m for m in materials if isinstance(m, dict)}

    # The inventory's material names must exist in the GLB; unknown names refuse.
    for material_name in scene_params:
        if material_name not in by_name:
            raise DonorFileImportError(
                "material_parameters",
                f"Scene '{scene_label}' parameter entry names unknown material '{material_name}'.",
            )

    baked: list[str] = []
    changed = False

    for material in materials:
        if not isinstance(material, dict):
            continue
        name = material.get("name")
        if not isinstance(name, str):
            continue
        extras = material.get("extras")
        if not isinstance(extras, dict):
            extras = {}
            material["extras"] = extras
        params = scene_params.get(name, {"vector": {}, "scalar": {}, "switch": {}})

        # Carry the schema-checked parameters into the GLB extras. If the C#
        # already wrote them, they must match exactly.
        rendered = _parameter_extras(params)
        carried = any(rendered[kind] for kind in PARAMETER_KINDS)
        if any(f"{kind}Parameters" in extras for kind in PARAMETER_KINDS):
            if not _extras_parameters_equal(extras, params):
                raise DonorFileImportError(
                    "material_parameters",
                    f"GLB extras parameters for material '{name}' disagree with the inventory.",
                )
        elif carried:
            for kind in PARAMETER_KINDS:
                extras[f"{kind}Parameters"] = rendered[kind]
            changed = True

        slot_name = extras.get("slotName", name)
        pbr = material.get("pbrMetallicRoughness")
        if not isinstance(pbr, dict):
            pbr = {}
            material["pbrMetallicRoughness"] = pbr

        # Glass stays glass: no albedo bake, only its own tint when the material has one.
        if GLASS_RE.search(f"{name} {slot_name}"):
            tint = _find_plain_colour(params, GLASS_TINT_RE)
            if tint is not None and "baseColorTexture" not in pbr:
                pbr["baseColorFactor"] = [*tint[1], 1.0]
                changed = True
            omissions[f"glass_material_{name}"] = {
                "reason": (
                    f"Glass material '{name}' keeps its source appearance; "
                    "no albedo bake (glass stays glass)."
                ),
                "context": f"{scene_label}.{slot_name}",
            }
            continue

        # A genuine source albedo already exists; keep it untouched.
        if "baseColorTexture" in pbr:
            continue

        groups = _classify_texture_parameters(extras.get("textureParameters"))
        context = f"{scene_label}.{slot_name}"
        if not any(groups[role] for role in ("paint_mask", "metal_id", "colour_map")):
            plain = _find_plain_colour(params, PLAIN_METAL_RE)
            if plain is not None:
                # One colour for the whole material, such as the metal of a gun.
                pbr["baseColorFactor"] = [*plain[1], 1.0]
                omissions.pop(f"material_fallback_{name}", None)
                omissions[f"plain_colour_{name}"] = {
                    "reason": (
                        f"Material '{name}' has no paint mask; it gets its parameter '{plain[0]}' "
                        "as one colour for all its parts."
                    ),
                    "context": context,
                }
                changed = True
            elif groups["wear"]:
                omissions[f"missing_parameter_{name}_colour_source"] = {
                    "reason": (
                        f"Material '{name}' has only wear maps "
                        f"{[w for w, _ in groups['wear']]} and no paint mask, MetalID map or colour "
                        "parameter; no albedo baked and no colour invented."
                    ),
                    "context": context,
                }
            # Otherwise there is nothing paint-like to bake; the C# fallback
            # omission stays.
            continue

        if not HAVE_IMAGE_LIBS:
            # The bundle lacks NumPy/Pillow: report by name and keep the fallback
            # rather than failing the whole import.
            omissions[f"paint_bake_unavailable_{name}"] = {
                "reason": (
                    f"Material '{name}' has paint/metal/wear maps but NumPy/Pillow are not "
                    "installed in this bundle; no albedo baked and the plain fallback is kept."
                ),
                "context": context,
            }
            continue

        decode_budget = [0]
        used: list[str] = []

        def decode(role: str) -> "np.ndarray | None":
            if not groups[role]:
                return None
            map_name, image = groups[role][0]
            used.append(map_name)
            return _decode_mask(_image_blob(doc, binary, image, f"paint.{name}"), map_name, decode_budget)

        if groups["colour_map"] and not groups["paint_mask"]:
            # A finished colour image; its PNG values are sRGB already.
            pixels = decode("colour_map")
        else:
            mask = decode("paint_mask")
            colours = _paint_colours(params)
            missing = [
                word
                for word, colour, needed in zip(
                    ("primary", "secondary", "tertiary"),
                    colours,
                    (True, mask is not None and mask[..., 1].any(), mask is not None and mask[..., 2].any()),
                )
                if colour is None and needed
            ]
            if mask is not None and missing:
                omissions[f"missing_parameter_{name}_paint_colour"] = {
                    "reason": (
                        f"Material '{name}' has paint mask '{groups['paint_mask'][0][0]}' but no "
                        f"{' or '.join(missing)} colour parameter; no albedo baked and no colour invented."
                    ),
                    "context": context,
                }
                continue
            metal = _find_colour(params, "metal")
            if metal is None and groups["metal_id"]:
                omissions[f"missing_parameter_{name}_metal_colour"] = {
                    "reason": (
                        f"Material '{name}' has MetalID map '{groups['metal_id'][0][0]}' but no metal "
                        "vector colour parameter; no albedo baked and no colour invented."
                    ),
                    "context": context,
                }
                continue
            used.extend(colour[0] for colour in [*colours, metal] if colour is not None)
            layers = []
            for word in ("dirt", "grime"):
                colour = _find_colour(params, word)
                # Without the colour there is no such layer.
                strength = _share(params, f"{word.capitalize()}Strength", 1.0) if colour else 0.0
                layers.append((colour[1] if colour else [0.0, 0.0, 0.0], strength))
                if colour:
                    used.append(colour[0])
            black = [0.0, 0.0, 0.0]
            pixels = _to_srgb(_bake_albedo(
                mask, decode("metal_id"), decode("wear"),
                [colour[1] if colour else black for colour in colours],
                metal[1] if metal else [1.0, 1.0, 1.0], layers[0], layers[1],
            ))
        png = _encode_png(pixels)

        # Append the baked image to the GLB and bind it as the material's base color.
        images = doc.setdefault("images", [])
        if len(images) >= MAX_IMAGES:
            raise DonorFileImportError("paint", f"Image count would exceed limit ({MAX_IMAGES}).")
        _pad4(binary)
        view_index = len(doc.setdefault("bufferViews", []))
        doc["bufferViews"].append(
            {"buffer": 0, "byteOffset": len(binary), "byteLength": len(png)}
        )
        binary.extend(png)
        image_index = len(images)
        images.append(
            {"name": _sanitize_stable_id(f"{name}_baked_albedo", "img"), "bufferView": view_index, "mimeType": "image/png"}
        )
        textures = doc.setdefault("textures", [])
        texture_index = len(textures)
        textures.append({"source": image_index})
        pbr["baseColorTexture"] = {"index": texture_index}
        pbr["baseColorFactor"] = [1.0, 1.0, 1.0, 1.0]
        extras["bakedAlbedo"] = {"fromParameters": sorted(set(used))}

        # Publish the baked PNG beside the embedded raw maps, under a
        # scene-prefixed folder so exterior and cockpit materials never collide.
        dest_rel = f"textures/baked/{scene_label}/{_sanitize_stable_id(name, 'mat')}_albedo.png"
        if len(dest_rel) > 1024:
            raise DonorFileImportError("paint", "Baked texture path exceeds schema length limit.")
        folded_dest = dest_rel.casefold()
        if any(entry.get("path", "").casefold() == folded_dest for entry in textures_manifest.values()):
            raise DonorFileImportError("paint", f"Baked texture destination already exists: {dest_rel}")
        dest_path = run_dir.joinpath(*dest_rel.split("/"))
        dest_path.parent.mkdir(parents=True, exist_ok=True)
        dest_path.write_bytes(png)
        manifest_key = _make_unique_id(f"baked_albedo_{name}", set(textures_manifest), "texture")
        textures_manifest[manifest_key] = {
            "path": dest_rel,
            "sha256": _sha256_file(dest_path),
            "role": "base-color",
            "material": name,
        }
        if len(textures_manifest) > MAX_TEXTURES:
            raise DonorFileImportError("textures", f"Texture manifest exceeds limit ({MAX_TEXTURES}).")

        baked.append(name)
        changed = True
        # The material now has a colour: replace the C# fallback omission.
        omissions.pop(f"material_fallback_{name}", None)
        omissions[f"baked_albedo_{name}"] = {
            "reason": (
                f"Albedo for material '{name}' baked from MW5 parameters {sorted(set(used))} "
                "(paint mask, kinds of metal, worn edges, dirt and grime; "
                "no lighting); an approximation of the MW5 shader, not a recovered evaluation."
            ),
            "context": f"{scene_label}.{slot_name}",
        }

    if baked:
        # The extractor can't know that the paint is baked afterwards.
        omissions.pop("unbaked_skin_shader", None)
        omissions[f"mw5_shader_approximation_{scene_label}"] = {
            "reason": (
                "Baked albedo images are an approximation of the MW5 shader's paint, wear and metal "
                f"({', '.join(baked)}); raw maps are kept with role 'other' and exactly one "
                "'normal' per material. Paint and wear editing comes later in Skins/Textures."
            ),
            "context": "donor_mw5_paint",
        }

    # Exactly one 'normal' role per material: the image the GLB material's
    # normalTexture uses. Any other normal-classified map is demoted and named.
    _enforce_single_normal(doc, textures_manifest, omissions, scene_label)

    # Only rewrite the GLB when parameters were injected or an albedo was baked;
    # untouched imports keep their P03-normalized bytes exactly.
    if changed:
        _write_glb_chunks(glb_path, doc, binary)
    return {
        "baked": baked,
        "sha256": _sha256_file(glb_path),
        "bytes": glb_path.stat().st_size,
    }


def _enforce_single_normal(
    doc: dict[str, Any],
    textures_manifest: dict[str, dict[str, Any]],
    omissions: dict[str, dict[str, str]],
    scene_label: str,
) -> None:
    """Keep role 'normal' only on the image each material's normalTexture uses."""
    textures = doc.get("textures", [])
    # Only this scene's embedded images: exterior entries live under
    # textures/embedded/, cockpit entries under textures/cockpit/embedded/.
    path_prefix = "textures/cockpit/embedded/" if scene_label == "cockpit" else "textures/embedded/"
    for material in doc.get("materials", []):
        if not isinstance(material, dict):
            continue
        name = material.get("name")
        normal_ref = material.get("normalTexture")
        normal_image: int | None = None
        if isinstance(normal_ref, dict) and isinstance(normal_ref.get("index"), int):
            texture = textures[normal_ref["index"]] if 0 <= normal_ref["index"] < len(textures) else None
            if isinstance(texture, dict) and isinstance(texture.get("source"), int):
                normal_image = texture["source"]
        normal_suffix = f"embedded/image_{normal_image}.png" if normal_image is not None else None
        # Parameter names for reporting demoted maps by name.
        extras = material.get("extras") if isinstance(material.get("extras"), dict) else {}
        param_by_image = {
            entry.get("image"): entry.get("parameter")
            for entry in extras.get("textureParameters", [])
            if isinstance(entry, dict)
        }
        for key, entry in textures_manifest.items():
            path = entry.get("path", "")
            if not path.startswith(path_prefix):
                continue
            if entry.get("material") != name or entry.get("role") != "normal":
                continue
            if normal_suffix is not None and path.endswith(normal_suffix):
                continue
            entry["role"] = "other"
            image_index = None
            match = re.fullmatch(r"textures/(?:cockpit/)?embedded/image_(\d+)\.png", path)
            if match is not None:
                image_index = int(match.group(1))
            param_name = param_by_image.get(image_index, "unknown parameter")
            omissions[f"extra_normal_demoted_{name}_{param_name}"] = {
                "reason": (
                    f"Material '{name}' uses one normal map; additional normal-classified map "
                    f"'{param_name}' is kept as role 'other'."
                ),
                "context": f"{scene_label}.{name}",
            }
