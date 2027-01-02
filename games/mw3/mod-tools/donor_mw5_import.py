"""Bounded P04 neutral MW5 donor inventory importer.

Consumes a closed C#-produced neutral MW5 inventory JSON (version 1) that
references pre-assembled local GLB 2.0 files (required exterior and optional
cockpit) plus archive provenance (`identity`, `indices`, `members`, `tools`,
`omissions`) and optional `texture_bindings` (`{exterior: [...], cockpit: [...]}`),
and publishes an immutable project-owned donor run directory conforming to
`donor-import-v1.schema.json`.

Security & resource guarantees:
- Strictly local, offline, and subprocess-free: never runs executables,
  Blender, networking, or game binaries.
- Inventory root and all referenced GLBs must be ordinary local files with no
  symlinks/reparse points, UNC/network paths, absolute paths, drive letters,
  traversal, reserved Windows names, or case collisions.
- Inventory JSON is bounded to 32 MiB and parsed strictly (rejecting duplicate
  keys, unknown fields, wrong version, non-finite numbers, and oversized text).
- Total decoded/staged bytes are bounded to 512 MiB; members/indices <= 4096,
  textures <= 256, tools <= 64, omissions <= 256.
- All referenced GLB hashes and byte lengths are verified before P03 import
  and re-verified after staging to detect concurrent edits (TOCTOU).
- Reuses `donor_file_import.import_donor_file` inside an outer sibling staging
  directory with a nested `<run_name>` directory so `donor-import.json` and
  `skeleton.json` record the final run ID without mutating published output.
"""

from __future__ import annotations

import json
import re
import shutil
import uuid
from pathlib import Path
from typing import Any, Callable

from donor_blend_scan import (
    WINDOWS_RESERVED_DEVICE_NAMES,
    BlendScanError,
    is_reparse_or_link,
    require_ordinary_local_file,
)
from donor_file_import import (
    MAX_RELATIVE_PATH_LEN,
    MAX_SOURCE_FILE_BYTES,
    URL_SCHEME_RE,
    DonorFileImportError,
    _make_unique_id,
    _require_ordinary_output_path,
    _sha256_bytes,
    _sha256_file,
    _validate_plain_color,
    _validate_uv_generation,
    import_donor_file,
)
from mech_model_converter.data import ConversionError, fields, number, unique_pairs
from donor_mw5_paint import apply_paint_to_scene, validate_material_parameters
from mech_model_converter.glb import Glb

MAX_INVENTORY_JSON_BYTES = 32 * 1024 * 1024
MAX_TOTAL_DECODED_BYTES = 512 * 1024 * 1024
MAX_ARCHIVE_FILE_BYTES = 9_007_199_254_740_991
MAX_MEMBERS = 4096
MAX_INDICES = 4096
MAX_INPUTS = 4096
MAX_TEXTURES = 256
MAX_TOOLS = 64
MAX_OMISSIONS = 256
MAX_TEXT_LEN = 1024
MAX_STABLE_ID_LEN = 128

STABLE_ID_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.-]*$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
EMBEDDED_IMAGE_RE = re.compile(r"^textures/embedded/image_(\d+)\.[A-Za-z0-9]+$")
VALID_TEXTURE_ROLES = ("base-color", "normal", "other")

REQUIRED_INVENTORY_FIELDS = [
    "version",
    "identity",
    "exterior",
    "cockpit",
    "indices",
    "members",
    "tools",
    "omissions",
]
OPTIONAL_INVENTORY_FIELDS = ["texture_bindings", "basis", "material_parameters"]


def _validate_mw5_basis(raw: Any) -> dict[str, Any]:
    if raw is None:
        return dict(forward="unverified", up="+Y", storage="row-major", vectors="column", units=1.0)
    required = {"forward", "up", "storage", "vectors", "units"}
    if (
        not isinstance(raw, dict)
        or set(raw) != required
        or raw["forward"] not in ("+X", "-Z", "unverified")
        or raw["up"] != "+Y"
        or raw["storage"] != "row-major"
        or raw["vectors"] != "column"
        or type(raw["units"]) not in (int, float)
        or raw["units"] != 1
    ):
        raise DonorFileImportError("basis", "Invalid neutral MW5 basis; units must be metres and up +Y.")
    return dict(raw)


def _validate_stable_id(value: Any, context: str) -> str:
    if (
        not isinstance(value, str)
        or not (1 <= len(value) <= MAX_STABLE_ID_LEN)
        or STABLE_ID_RE.fullmatch(value) is None
    ):
        raise DonorFileImportError(context, f"Invalid stable identifier: {value!r}.")
    return value


def _validate_bounded_text(value: Any, context: str, *, max_len: int = MAX_TEXT_LEN) -> str:
    if (
        not isinstance(value, str)
        or not (1 <= len(value) <= max_len)
        or any(ord(ch) < 32 for ch in value)
    ):
        raise DonorFileImportError(
            context,
            f"Expected non-empty string up to {max_len} characters without control characters.",
        )
    return value


def _validate_sha256(value: Any, context: str) -> str:
    if not isinstance(value, str) or SHA256_RE.fullmatch(value) is None:
        raise DonorFileImportError(context, "Expected 64-character lowercase hex SHA-256 digest.")
    return value


def _validate_int_range(value: Any, minimum: int, maximum: int, context: str) -> int:
    if type(value) is not int or not (minimum <= value <= maximum):
        raise DonorFileImportError(
            context, f"Expected integer in [{minimum}, {maximum}], got {value!r}."
        )
    return value


def _validate_schema_relative_path(value: Any, context: str) -> str:
    """Validate a forward-slash relative path matching `donor-import-v1.schema.json`."""
    if (
        not isinstance(value, str)
        or not (1 <= len(value) <= MAX_RELATIVE_PATH_LEN)
        or any(ord(ch) < 32 for ch in value)
    ):
        raise DonorFileImportError(
            context,
            f"Relative path must be 1..{MAX_RELATIVE_PATH_LEN} characters without control chars.",
        )
    if "\\" in value or ":" in value or value.startswith("/") or value.endswith("/"):
        raise DonorFileImportError(context, f"Unsafe or non-relative path refused: {value}")
    if "//" in value or URL_SCHEME_RE.match(value):
        raise DonorFileImportError(context, f"URL or non-relative path refused: {value}")
    segments = value.split("/")
    if any(seg in ("", ".", "..") for seg in segments):
        raise DonorFileImportError(context, f"Path traversal refused: {value}")
    return value


def _validate_local_relative_glb_path(value: Any, context: str) -> tuple[str, list[str]]:
    """Validate a local inventory-relative GLB path and its ordinary path components."""
    rel = _validate_schema_relative_path(value, context)
    segments = rel.split("/")
    for seg in segments:
        if (
            seg.endswith((".", " "))
            or seg.split(".", 1)[0].upper() in WINDOWS_RESERVED_DEVICE_NAMES
        ):
            raise DonorFileImportError(
                context, f"Unsafe or reserved Windows path segment refused: {rel}"
            )
    if not segments[-1].lower().endswith(".glb"):
        raise DonorFileImportError(context, f"Expected a .glb relative file path, got: {rel}")
    return rel, segments


def _validate_glb_record(raw: Any, context: str) -> dict[str, Any]:
    try:
        fields(raw, ["path", "sha256", "bytes"], [], context)
    except ConversionError as error:
        raise DonorFileImportError(context, str(error)) from error
    rel_path, _ = _validate_local_relative_glb_path(raw["path"], f"{context}.path")
    sha256 = _validate_sha256(raw["sha256"], f"{context}.sha256")
    size = _validate_int_range(raw["bytes"], 0, MAX_SOURCE_FILE_BYTES, f"{context}.bytes")
    return {"path": rel_path, "sha256": sha256, "bytes": size}


def _validate_identity(raw: Any) -> dict[str, Any]:
    try:
        fields(raw, ["game", "build", "edition"], [], "identity")
    except ConversionError as error:
        raise DonorFileImportError("identity", str(error)) from error
    if raw["game"] != "mw5":
        raise DonorFileImportError("identity.game", f"Expected game 'mw5', got {raw['game']!r}.")
    build = _validate_bounded_text(raw["build"], "identity.build")
    edition_raw = raw["edition"]
    edition = None if edition_raw is None else _validate_bounded_text(edition_raw, "identity.edition")
    return {"game": "mw5", "build": build, "edition": edition}


def _validate_indices(raw: Any) -> dict[str, dict[str, Any]]:
    if not isinstance(raw, dict):
        raise DonorFileImportError("indices", "Expected an object mapping stable IDs to files.")
    if len(raw) > MAX_INDICES:
        raise DonorFileImportError("indices", f"Indices exceed limit ({MAX_INDICES}).")
    validated: dict[str, dict[str, Any]] = {}
    for key, entry in raw.items():
        stable_key = _validate_stable_id(key, "indices")
        ctx = f"indices.{stable_key}"
        try:
            fields(entry, ["path", "sha256", "bytes"], [], ctx)
        except ConversionError as error:
            raise DonorFileImportError(ctx, str(error)) from error
        validated[stable_key] = {
            "path": _validate_schema_relative_path(entry["path"], f"{ctx}.path"),
            "sha256": _validate_sha256(entry["sha256"], f"{ctx}.sha256"),
            "bytes": _validate_int_range(
                entry["bytes"], 0, MAX_ARCHIVE_FILE_BYTES, f"{ctx}.bytes"
            ),
        }
    return validated


def _validate_members(
    raw: Any, indices: dict[str, dict[str, Any]]
) -> tuple[dict[str, dict[str, Any]], int]:
    if not isinstance(raw, dict):
        raise DonorFileImportError("members", "Expected an object mapping stable IDs to members.")
    if len(raw) > MAX_MEMBERS:
        raise DonorFileImportError("members", f"Members exceed limit ({MAX_MEMBERS}).")
    validated: dict[str, dict[str, Any]] = {}
    total_member_bytes = 0
    for key, entry in raw.items():
        stable_key = _validate_stable_id(key, "members")
        ctx = f"members.{stable_key}"
        try:
            fields(entry, ["path", "sha256", "bytes", "container", "index"], [], ctx)
        except ConversionError as error:
            raise DonorFileImportError(ctx, str(error)) from error
        size = _validate_int_range(entry["bytes"], 0, MAX_SOURCE_FILE_BYTES, f"{ctx}.bytes")
        total_member_bytes += size
        if total_member_bytes > MAX_TOTAL_DECODED_BYTES:
            raise DonorFileImportError(
                "members", "Cumulative member bytes exceed 512 MiB decoded budget."
            )
        container = _validate_stable_id(entry["container"], f"{ctx}.container")
        raw_index = entry["index"]
        index_id: str | None = None
        if raw_index is not None:
            index_id = _validate_stable_id(raw_index, f"{ctx}.index")
            if index_id not in indices:
                raise DonorFileImportError(
                    f"{ctx}.index", f"Member references unknown index '{index_id}'."
                )
        validated[stable_key] = {
            "path": _validate_schema_relative_path(entry["path"], f"{ctx}.path"),
            "sha256": _validate_sha256(entry["sha256"], f"{ctx}.sha256"),
            "bytes": size,
            "container": container,
            "index": index_id,
        }
    return validated, total_member_bytes


def _validate_tools(raw: Any) -> list[dict[str, str]]:
    if not isinstance(raw, list):
        raise DonorFileImportError("tools", "Expected an array of tool records.")
    if len(raw) > MAX_TOOLS:
        raise DonorFileImportError("tools", f"Tools exceed limit ({MAX_TOOLS}).")
    validated: list[dict[str, str]] = []
    for idx, entry in enumerate(raw):
        ctx = f"tools[{idx}]"
        try:
            fields(entry, ["name", "version", "sha256"], [], ctx)
        except ConversionError as error:
            raise DonorFileImportError(ctx, str(error)) from error
        validated.append(
            {
                "name": _validate_stable_id(entry["name"], f"{ctx}.name"),
                "version": _validate_bounded_text(entry["version"], f"{ctx}.version"),
                "sha256": _validate_sha256(entry["sha256"], f"{ctx}.sha256"),
            }
        )
    return validated


def _validate_omissions(raw: Any) -> dict[str, dict[str, str]]:
    if not isinstance(raw, dict):
        raise DonorFileImportError("omissions", "Expected an object mapping stable IDs to omissions.")
    if len(raw) > MAX_OMISSIONS:
        raise DonorFileImportError("omissions", f"Omissions exceed limit ({MAX_OMISSIONS}).")
    validated: dict[str, dict[str, str]] = {}
    for key, entry in raw.items():
        stable_key = _validate_stable_id(key, "omissions")
        ctx = f"omissions.{stable_key}"
        try:
            fields(entry, ["reason", "context"], [], ctx)
        except ConversionError as error:
            raise DonorFileImportError(ctx, str(error)) from error
        validated[stable_key] = {
            "reason": _validate_bounded_text(entry["reason"], f"{ctx}.reason"),
            "context": _validate_bounded_text(entry["context"], f"{ctx}.context"),
        }
    return validated


def _validate_binding_list(raw: Any, context: str) -> list[dict[str, Any]]:
    if not isinstance(raw, list):
        raise DonorFileImportError(context, "Expected an array of texture binding entries.")
    if len(raw) > MAX_TEXTURES:
        raise DonorFileImportError(context, f"Texture bindings exceed limit ({MAX_TEXTURES}).")
    validated: list[dict[str, Any]] = []
    seen_images: set[int] = set()
    seen_materials_folded: dict[str, str] = {}
    for idx, entry in enumerate(raw):
        ctx = f"{context}[{idx}]"
        try:
            fields(entry, ["image", "material", "role"], [], ctx)
        except ConversionError as error:
            raise DonorFileImportError(ctx, str(error)) from error
        image_idx = _validate_int_range(entry["image"], 0, MAX_TEXTURES - 1, f"{ctx}.image")
        if image_idx in seen_images:
            raise DonorFileImportError(ctx, f"Duplicate texture binding for image {image_idx}.")
        seen_images.add(image_idx)
        material = _validate_stable_id(entry["material"], f"{ctx}.material")
        folded = material.casefold()
        if folded in seen_materials_folded and seen_materials_folded[folded] != material:
            raise DonorFileImportError(
                ctx,
                f"Case collision in texture binding materials '{seen_materials_folded[folded]}' and '{material}'.",
            )
        seen_materials_folded[folded] = material
        role = entry["role"]
        if role not in VALID_TEXTURE_ROLES:
            raise DonorFileImportError(f"{ctx}.role", f"Invalid texture role: {role!r}.")
        validated.append({"image": image_idx, "material": material, "role": role})
    return validated


def _validate_texture_bindings(raw: Any, *, has_cockpit: bool) -> dict[str, list[dict[str, Any]]]:
    if raw is None:
        return {"exterior": [], "cockpit": []}
    try:
        fields(raw, [], ["exterior", "cockpit"], "texture_bindings")
    except ConversionError as error:
        raise DonorFileImportError("texture_bindings", str(error)) from error
    exterior = _validate_binding_list(raw.get("exterior", []), "texture_bindings.exterior")
    cockpit = _validate_binding_list(raw.get("cockpit", []), "texture_bindings.cockpit")
    if cockpit and not has_cockpit:
        raise DonorFileImportError(
            "texture_bindings.cockpit", "Cockpit texture bindings supplied without a cockpit GLB."
        )
    if len(exterior) + len(cockpit) > MAX_TEXTURES:
        raise DonorFileImportError(
            "texture_bindings", f"Combined texture bindings exceed limit ({MAX_TEXTURES})."
        )
    return {"exterior": exterior, "cockpit": cockpit}


def _apply_texture_bindings(
    bindings: list[dict[str, Any]],
    glb_path: Path,
    textures_manifest: dict[str, dict[str, Any]],
    context: str,
) -> None:
    """Validate and apply trusted neutral texture bindings onto P03 embedded texture entries."""
    if not bindings:
        return
    scene = Glb(glb_path, lazy_accessors=True).scene()
    glb_materials = {obj["material"] for obj in scene.get("objects", []) if obj.get("material")}
    glb_materials_folded = {mat.casefold(): mat for mat in glb_materials}
    by_image_idx: dict[int, dict[str, Any]] = {}
    for entry in textures_manifest.values():
        match = EMBEDDED_IMAGE_RE.fullmatch(entry["path"])
        if match is not None:
            by_image_idx[int(match.group(1))] = entry
    for b in bindings:
        mat = b["material"]
        if mat not in glb_materials:
            if mat.casefold() in glb_materials_folded:
                raise DonorFileImportError(
                    context,
                    f"Texture binding material '{mat}' collides in case with '{glb_materials_folded[mat.casefold()]}'.",
                )
            raise DonorFileImportError(context, f"Texture binding references unknown material '{mat}'.")
        img_idx = b["image"]
        if img_idx not in by_image_idx:
            raise DonorFileImportError(
                context, f"Texture binding references missing embedded image index {img_idx}."
            )
        tex_entry = by_image_idx[img_idx]
        if tex_entry["material"] != "unassigned" or tex_entry["role"] != "other":
            if tex_entry["material"] != mat or tex_entry["role"] != b["role"]:
                raise DonorFileImportError(
                    context,
                    f"Texture binding for image {img_idx} conflicts with direct GLB binding "
                    f"({tex_entry['material']}/{tex_entry['role']}).",
                )
        else:
            tex_entry["material"] = mat
            tex_entry["role"] = b["role"]


def _load_mw5_inventory(inventory_path: Path) -> tuple[dict[str, Any], bytes, str]:
    """Read and strictly validate a closed version-1 neutral MW5 inventory JSON."""
    try:
        path = require_ordinary_local_file(Path(inventory_path), "inventory")
    except BlendScanError as error:
        raise DonorFileImportError("inventory", error.detail) from error
    if is_reparse_or_link(path.parent):
        raise DonorFileImportError("inventory", f"Inventory root is a link: {path.parent}")

    stat_size = path.stat().st_size
    if stat_size > MAX_INVENTORY_JSON_BYTES:
        raise DonorFileImportError("inventory", "Inventory JSON exceeds 32 MiB limit.")

    raw_bytes = path.read_bytes()
    if len(raw_bytes) > MAX_INVENTORY_JSON_BYTES or len(raw_bytes) != stat_size:
        raise DonorFileImportError(
            "inventory", "Inventory JSON exceeded 32 MiB limit or changed while reading."
        )
    digest = _sha256_bytes(raw_bytes)

    try:
        text = raw_bytes.decode("utf-8")
        payload = json.loads(
            text,
            object_pairs_hook=unique_pairs,
            parse_constant=lambda val: number(float(val), "inventory"),
        )
        fields(payload, REQUIRED_INVENTORY_FIELDS, OPTIONAL_INVENTORY_FIELDS, "inventory")
    except (ConversionError, ValueError, UnicodeDecodeError) as error:
        raise DonorFileImportError("inventory", f"Malformed inventory JSON: {error}") from error

    if type(payload["version"]) is not int or payload["version"] != 1:
        raise DonorFileImportError("inventory", "Unsupported inventory version; expected 1.")

    identity = _validate_identity(payload["identity"])
    exterior = _validate_glb_record(payload["exterior"], "exterior")
    cockpit = (
        None
        if payload["cockpit"] is None
        else _validate_glb_record(payload["cockpit"], "cockpit")
    )
    if cockpit is not None:
        if (
            exterior["path"].casefold() == cockpit["path"].casefold()
            and exterior["path"] != cockpit["path"]
        ):
            raise DonorFileImportError(
                "cockpit",
                f"Case collision between exterior '{exterior['path']}' "
                f"and cockpit '{cockpit['path']}'.",
            )
    indices = _validate_indices(payload["indices"])
    members, _ = _validate_members(payload["members"], indices)
    tools = _validate_tools(payload["tools"])
    omissions = _validate_omissions(payload["omissions"])
    texture_bindings = _validate_texture_bindings(
        payload.get("texture_bindings"), has_cockpit=cockpit is not None
    )
    material_parameters = validate_material_parameters(payload.get("material_parameters", {}))
    if material_parameters.get("cockpit") and cockpit is None:
        raise DonorFileImportError(
            "material_parameters.cockpit",
            "Cockpit material parameters supplied without a cockpit GLB.",
        )

    total_staged_bytes = len(raw_bytes) + exterior["bytes"] + (
        cockpit["bytes"] if cockpit is not None else 0
    )
    if total_staged_bytes > MAX_TOTAL_DECODED_BYTES:
        raise DonorFileImportError(
            "inventory", "Combined inventory and GLB bytes exceed 512 MiB budget."
        )

    validated = {
        "version": 1,
        "identity": identity,
        "exterior": exterior,
        "cockpit": cockpit,
        "indices": indices,
        "members": members,
        "tools": tools,
        "omissions": omissions,
        "texture_bindings": texture_bindings,
        "material_parameters": material_parameters,
        "basis": _validate_mw5_basis(payload.get("basis")),
    }
    return validated, raw_bytes, digest


def _resolve_and_verify_glb(
    inventory_root: Path, record: dict[str, Any], context: str
) -> Path:
    """Resolve an inventory-relative GLB under `inventory_root` and verify its hash/bytes."""
    _, segments = _validate_local_relative_glb_path(record["path"], context)
    current = inventory_root
    for segment in segments:
        current = current / segment
        if is_reparse_or_link(current):
            raise DonorFileImportError(context, f"Linked or reparse path refused: {current}")
    try:
        resolved_file = require_ordinary_local_file(current, context)
    except BlendScanError as error:
        raise DonorFileImportError(context, error.detail) from error

    canonical_root = inventory_root.resolve()
    canonical_file = resolved_file.resolve()
    try:
        canonical_file.relative_to(canonical_root)
    except ValueError as error:
        raise DonorFileImportError(
            context, f"Referenced GLB escapes inventory root: {record['path']}"
        ) from error

    actual_size = resolved_file.stat().st_size
    if actual_size != record["bytes"]:
        raise DonorFileImportError(
            context,
            f"GLB byte length mismatch for '{record['path']}': "
            f"expected {record['bytes']}, found {actual_size}.",
        )
    actual_sha = _sha256_file(resolved_file)
    if actual_sha != record["sha256"]:
        raise DonorFileImportError(
            context, f"GLB SHA-256 mismatch for '{record['path']}'; import aborted."
        )
    return resolved_file


def _stage_verified_copy(
    source_path: Path, dest_path: Path, expected_sha: str, expected_bytes: int, context: str
) -> None:
    """Copy a verified local file into staging and confirm the copy matches its digest."""
    dest_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source_path, dest_path)
    if dest_path.stat().st_size != expected_bytes or _sha256_file(dest_path) != expected_sha:
        raise DonorFileImportError(context, "Staged input copy digest mismatch; import aborted.")


def _reverify_source_unchanged(
    source_path: Path, expected_sha: str, expected_bytes: int, context: str
) -> None:
    """Confirm the source file remained ordinary and unchanged through staging (TOCTOU)."""
    try:
        require_ordinary_local_file(source_path, context)
    except BlendScanError as error:
        raise DonorFileImportError(context, error.detail) from error
    if source_path.stat().st_size != expected_bytes or _sha256_file(source_path) != expected_sha:
        raise DonorFileImportError(
            context, "Source file was modified during staging; import aborted."
        )


def _merge_cockpit_outputs(
    cockpit_run_dir: Path,
    nested_run_dir: Path,
    import_doc: dict[str, Any],
    cockpit_bindings: list[dict[str, Any]],
) -> dict[str, Any]:
    """Copy normalized cockpit GLB and uniquely prefixed cockpit textures into `nested_run_dir`."""
    cockpit_doc = json.loads(
        (cockpit_run_dir / "donor-import.json").read_text(encoding="utf-8"),
        object_pairs_hook=unique_pairs,
        parse_constant=lambda val: number(float(val), "cockpit donor-import.json"),
    )
    cockpit_src_glb = cockpit_run_dir / "exterior.glb"
    _apply_texture_bindings(
        cockpit_bindings,
        cockpit_src_glb,
        cockpit_doc.get("textures", {}),
        "texture_bindings.cockpit",
    )
    cockpit_dest_glb = nested_run_dir / "cockpit.glb"
    shutil.copyfile(cockpit_src_glb, cockpit_dest_glb)
    cockpit_sha = _sha256_file(cockpit_dest_glb)
    cockpit_size = cockpit_dest_glb.stat().st_size
    if (
        cockpit_sha != cockpit_doc["exterior"]["sha256"]
        or cockpit_size != cockpit_doc["exterior"]["bytes"]
    ):
        raise DonorFileImportError("cockpit", "Normalized cockpit GLB digest mismatch.")

    textures_manifest: dict[str, dict[str, Any]] = import_doc["textures"]
    used_tex_ids: set[str] = set(textures_manifest.keys())
    exterior_tex_casefold: dict[str, str] = {
        entry["path"].casefold(): entry["path"] for entry in textures_manifest.values()
    }
    cockpit_tex_casefold: dict[str, str] = {}
    copied_cockpit_paths: set[str] = set()

    for tex_key, tex_entry in cockpit_doc.get("textures", {}).items():
        orig_rel = tex_entry["path"]
        sub_rel = orig_rel[len("textures/") :] if orig_rel.startswith("textures/") else orig_rel
        dest_rel = f"textures/cockpit/{sub_rel}"
        if len(dest_rel) > MAX_RELATIVE_PATH_LEN:
            raise DonorFileImportError(
                "textures",
                f"Cockpit texture path exceeds {MAX_RELATIVE_PATH_LEN} character schema limit.",
            )
        folded = dest_rel.casefold()
        if folded in exterior_tex_casefold:
            raise DonorFileImportError(
                "textures",
                f"Cockpit texture destination collides with exterior texture '{dest_rel}'.",
            )
        existing_cockpit = cockpit_tex_casefold.get(folded)
        if existing_cockpit is not None and existing_cockpit != dest_rel:
            raise DonorFileImportError(
                "textures",
                f"Case-insensitive cockpit texture collision between "
                f"'{existing_cockpit}' and '{dest_rel}'.",
            )
        cockpit_tex_casefold[folded] = dest_rel

        dest_path = nested_run_dir.joinpath(*dest_rel.split("/"))
        if dest_rel not in copied_cockpit_paths:
            src_tex = cockpit_run_dir.joinpath(*orig_rel.split("/"))
            if not src_tex.is_file() or is_reparse_or_link(src_tex):
                raise DonorFileImportError("textures", f"Missing normalized cockpit texture: {orig_rel}")
            dest_path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src_tex, dest_path)
            if _sha256_file(dest_path) != tex_entry["sha256"]:
                raise DonorFileImportError("textures", f"Cockpit texture digest mismatch: {dest_rel}")
            copied_cockpit_paths.add(dest_rel)

        merged_key = _make_unique_id(f"cockpit_{tex_key}", used_tex_ids, prefix="cockpit_tex")
        textures_manifest[merged_key] = {
            "path": dest_rel,
            "sha256": tex_entry["sha256"],
            "role": tex_entry["role"],
            "material": tex_entry["material"],
        }

    if len(textures_manifest) > MAX_TEXTURES:
        raise DonorFileImportError(
            "textures", f"Combined exterior and cockpit textures exceed limit ({MAX_TEXTURES})."
        )

    return {
        "path": "cockpit.glb",
        "sha256": cockpit_sha,
        "bytes": cockpit_size,
    }


def _copy_extra_input_to_run(
    staged_file: Path,
    dest_rel: str,
    expected_sha: str,
    expected_bytes: int,
    nested_run_dir: Path,
    inputs_manifest: dict[str, dict[str, Any]],
    used_input_ids: set[str],
    seen_input_casefold: dict[str, str],
    id_base: str,
) -> None:
    """Copy a verified staged input into `nested_run_dir/inputs/` and record its hash."""
    if len(dest_rel) > MAX_RELATIVE_PATH_LEN:
        raise DonorFileImportError(
            "inputs", f"Input relative path exceeds {MAX_RELATIVE_PATH_LEN} character schema limit."
        )
    folded = dest_rel.casefold()
    if folded in seen_input_casefold:
        raise DonorFileImportError(
            "inputs",
            f"Input destination collision between '{seen_input_casefold[folded]}' and '{dest_rel}'.",
        )
    seen_input_casefold[folded] = dest_rel

    dest_file = nested_run_dir.joinpath(*dest_rel.split("/"))
    dest_file.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(staged_file, dest_file)
    if dest_file.stat().st_size != expected_bytes or _sha256_file(dest_file) != expected_sha:
        raise DonorFileImportError("inputs", f"Published input copy digest mismatch: {dest_rel}")

    entry_id = _make_unique_id(id_base, used_input_ids, prefix="input")
    inputs_manifest[entry_id] = {
        "path": dest_rel,
        "sha256": expected_sha,
        "bytes": expected_bytes,
    }


def import_donor_mw5(
    inventory_path: Path,
    output_dir: Path,
    *,
    plain_color: list[float] | None = None,
    uv_generation: str | None = None,
    after_stage_hook: Callable[[Path], None] | None = None,
    staging_parent: Path | None = None,
) -> dict[str, Any]:
    """Import a C#-prepared neutral MW5 inventory into a new immutable donor run directory."""
    out = _require_ordinary_output_path(Path(output_dir))
    validated_color = _validate_plain_color(plain_color)
    validated_uv = _validate_uv_generation(uv_generation)
    if validated_uv == "blender_smart_project":
        raise DonorFileImportError(
            "import_settings",
            "Blender UV generation is unavailable for MW5 neutral inventory imports.",
        )

    inv_path = Path(inventory_path)
    inventory, inv_bytes, inv_sha = _load_mw5_inventory(inv_path)
    inv_root = inv_path.parent

    exterior_rec = inventory["exterior"]
    exterior_src = _resolve_and_verify_glb(inv_root, exterior_rec, "exterior")

    cockpit_rec = inventory["cockpit"]
    cockpit_src: Path | None = None
    if cockpit_rec is not None:
        cockpit_src = _resolve_and_verify_glb(inv_root, cockpit_rec, "cockpit")

    # Outer unpublished sibling staging directory so final publish is one atomic rename
    # and all P03 file-adapter work targets an unpublished nested directory named `out.name`.
    out.parent.mkdir(parents=True, exist_ok=True)
    # Studio passes its owned request directory. A killed Python process cannot
    # run this finally, but the caller still removes that entire request tree.
    stage_root = out.parent if staging_parent is None else Path(staging_parent)
    # The Studio request is on the project's volume. Standalone callers may keep
    # requests elsewhere; retain sibling staging there so publish remains atomic.
    if stage_root.stat().st_dev != out.parent.stat().st_dev:
        stage_root = out.parent
    # The request directory is already unique and owned. Avoid repeating long
    # UUID path segments before P03's nested staging paths on Windows.
    stage_name = "mw5" if stage_root != out.parent else f".donor-mw5-staging-{uuid.uuid4().hex}"
    outer_staging = _require_ordinary_output_path(stage_root / stage_name)
    outer_staging.mkdir(parents=False, exist_ok=False)

    try:
        staged_inv = outer_staging / "_inputs" / "inventory" / "mw5_inventory.json"
        staged_inv.parent.mkdir(parents=True, exist_ok=True)
        staged_inv.write_bytes(inv_bytes)
        if _sha256_file(staged_inv) != inv_sha:
            raise DonorFileImportError("inventory", "Staged inventory digest mismatch.")

        staged_exterior = outer_staging / "_inputs" / "exterior" / exterior_src.name
        _stage_verified_copy(
            exterior_src, staged_exterior, exterior_rec["sha256"], exterior_rec["bytes"], "exterior"
        )

        staged_cockpit: Path | None = None
        if cockpit_rec is not None and cockpit_src is not None:
            staged_cockpit = outer_staging / "_inputs" / "cockpit" / cockpit_src.name
            _stage_verified_copy(
                cockpit_src, staged_cockpit, cockpit_rec["sha256"], cockpit_rec["bytes"], "cockpit"
            )

        if after_stage_hook is not None:
            after_stage_hook(outer_staging)

        _reverify_source_unchanged(inv_path, inv_sha, len(inv_bytes), "inventory")
        _reverify_source_unchanged(
            exterior_src, exterior_rec["sha256"], exterior_rec["bytes"], "exterior"
        )
        if cockpit_rec is not None and cockpit_src is not None:
            _reverify_source_unchanged(
                cockpit_src, cockpit_rec["sha256"], cockpit_rec["bytes"], "cockpit"
            )

        # Nested directory carries the exact final run directory name (`import-###`) so
        # `donor-import.json` and `skeleton.json` receive the true run ID from P03.
        nested_run_dir = outer_staging / out.name
        import_donor_file(
            staged_exterior,
            nested_run_dir,
            blender=None,
            plain_color=validated_color,
            uv_generation=validated_uv,
        )

        import_json_path = nested_run_dir / "donor-import.json"
        import_doc = json.loads(
            import_json_path.read_text(encoding="utf-8"),
            object_pairs_hook=unique_pairs,
            parse_constant=lambda val: number(float(val), "donor-import.json"),
        )
        _apply_texture_bindings(
            inventory["texture_bindings"]["exterior"],
            nested_run_dir / "exterior.glb",
            import_doc["textures"],
            "texture_bindings.exterior",
        )

        cockpit_entry: dict[str, Any] | None = None
        if staged_cockpit is not None:
            cockpit_stage_parent = outer_staging / "_cockpit"
            cockpit_stage_parent.mkdir()
            cockpit_run_dir = cockpit_stage_parent / "cockpit-run"
            import_donor_file(
                staged_cockpit,
                cockpit_run_dir,
                blender=None,
                plain_color=validated_color,
                uv_generation=validated_uv,
                write_preview=False,
            )
            cockpit_entry = _merge_cockpit_outputs(
                cockpit_run_dir,
                nested_run_dir,
                import_doc,
                inventory["texture_bindings"]["cockpit"],
            )

        # Record inventory JSON (and optional cockpit GLB) in run inputs alongside exterior GLB.
        inputs_manifest: dict[str, dict[str, Any]] = import_doc["inputs"]
        used_input_ids: set[str] = set(inputs_manifest.keys())
        seen_input_casefold: dict[str, str] = {
            entry["path"].casefold(): entry["path"] for entry in inputs_manifest.values()
        }
        _copy_extra_input_to_run(
            staged_inv,
            "inputs/mw5_inventory.json",
            inv_sha,
            len(inv_bytes),
            nested_run_dir,
            inputs_manifest,
            used_input_ids,
            seen_input_casefold,
            "mw5_inventory_json",
        )
        if staged_cockpit is not None and cockpit_rec is not None:
            _copy_extra_input_to_run(
                staged_cockpit,
                f"inputs/cockpit/{staged_cockpit.name}",
                cockpit_rec["sha256"],
                cockpit_rec["bytes"],
                nested_run_dir,
                inputs_manifest,
                used_input_ids,
                seen_input_casefold,
                f"cockpit_{staged_cockpit.name}",
            )
        if len(inputs_manifest) > MAX_INPUTS:
            raise DonorFileImportError("inputs", f"Inputs exceed limit ({MAX_INPUTS}).")

        # Enrich tools: P03 tools + this adapter + C# inventory tools.
        merged_tools: list[dict[str, str]] = list(import_doc["tools"])
        merged_tools.append(
            {
                "name": "donor_mw5_import",
                "version": "1.0.0",
                "sha256": _sha256_file(Path(__file__).resolve()),
            }
        )
        merged_tools.append(
            {
                "name": "donor_mw5_paint",
                "version": "1.0.0",
                "sha256": _sha256_file(Path(__file__).with_name("donor_mw5_paint.py")),
            }
        )
        merged_tools.extend(inventory["tools"])
        if len(merged_tools) > MAX_TOOLS:
            raise DonorFileImportError("tools", f"Combined tools exceed limit ({MAX_TOOLS}).")

        # Enrich omissions: preserve P03 exterior omissions and add inventory omissions.
        merged_omissions: dict[str, dict[str, str]] = dict(import_doc["omissions"])
        used_omission_keys: set[str] = set(merged_omissions.keys())
        for key, entry in inventory["omissions"].items():
            if key in merged_omissions and merged_omissions[key] == entry:
                continue
            target_key = (
                key
                if key not in used_omission_keys
                else _make_unique_id(key, used_omission_keys, prefix="omission")
            )
            used_omission_keys.add(target_key)
            if len(merged_omissions) >= MAX_OMISSIONS:
                raise DonorFileImportError(
                    "omissions", f"Combined omissions exceed limit ({MAX_OMISSIONS})."
                )
            merged_omissions[target_key] = entry
        if len(merged_omissions) > MAX_OMISSIONS:
            raise DonorFileImportError(
                "omissions", f"Combined omissions exceed limit ({MAX_OMISSIONS})."
            )

        # Issue #1410: bake one plain albedo per MW5 material from the donor's own
        # carried parameters (paint mask, MetalID, wear, colour vectors). The bake
        # rewrites the staged GLBs, so the exterior/cockpit digests are refreshed
        # afterwards. Missing parameters are reported by name; nothing is invented.
        decode_budget = [0]
        paint = apply_paint_to_scene(
            nested_run_dir / "exterior.glb",
            nested_run_dir,
            inventory["material_parameters"].get("exterior", {}),
            import_doc["textures"],
            merged_omissions,
            scene_label="exterior",
            decode_budget=decode_budget,
        )
        import_doc["exterior"]["sha256"] = paint["sha256"]
        import_doc["exterior"]["bytes"] = paint["bytes"]
        if cockpit_entry is not None:
            cockpit_paint = apply_paint_to_scene(
                nested_run_dir / "cockpit.glb",
                nested_run_dir,
                inventory["material_parameters"].get("cockpit", {}),
                import_doc["textures"],
                merged_omissions,
                scene_label="cockpit",
                decode_budget=decode_budget,
            )
            cockpit_entry["sha256"] = cockpit_paint["sha256"]
            cockpit_entry["bytes"] = cockpit_paint["bytes"]
        if len(merged_omissions) > MAX_OMISSIONS:
            raise DonorFileImportError(
                "omissions", f"Omissions after paint bake exceed limit ({MAX_OMISSIONS})."
            )

        basis = inventory["basis"]
        if basis["forward"] == "unverified":
            if "forward_axis_unverified" not in merged_omissions and len(merged_omissions) >= MAX_OMISSIONS:
                raise DonorFileImportError("omissions", "Combined omissions exceed schema limit.")
            merged_omissions["forward_axis_unverified"] = {
                "reason": "Exterior forward direction is unverified; fitting must establish it explicitly.",
                "context": "exterior_basis",
            }
            if len(merged_omissions) > MAX_OMISSIONS:
                raise DonorFileImportError("omissions", "Combined omissions exceed schema limit.")
        import_doc["basis"] = basis
        if import_doc["skeleton"] is not None:
            skeleton_path = nested_run_dir / import_doc["skeleton"]["path"]
            skeleton = json.loads(skeleton_path.read_text(encoding="utf-8"))
            skeleton["basis"] = basis
            skeleton_bytes = json.dumps(skeleton, indent=2, allow_nan=False).encode("utf-8") + b"\n"
            skeleton_path.write_bytes(skeleton_bytes)
            import_doc["skeleton"]["sha256"] = _sha256_bytes(skeleton_bytes)
            import_doc["skeleton"]["bytes"] = len(skeleton_bytes)

        import_doc["source_kind"] = "mw5"
        import_doc["identity"] = inventory["identity"]
        import_doc["cockpit"] = cockpit_entry
        import_doc["indices"] = inventory["indices"]
        import_doc["members"] = inventory["members"]
        import_doc["tools"] = merged_tools
        import_doc["omissions"] = merged_omissions
        import_doc.pop("containers", None)

        # The paint bake adds report entries after the inventory itself was
        # validated, so re-check every entry against the schema bounds here:
        # stable-id keys (<= 128 chars) and bounded texts (<= 1024 chars, no
        # control characters) must hold for the published donor-import.json too.
        for omission_key, omission_entry in merged_omissions.items():
            _validate_stable_id(omission_key, "omissions")
            _validate_bounded_text(omission_entry["reason"], f"omissions.{omission_key}.reason")
            _validate_bounded_text(omission_entry["context"], f"omissions.{omission_key}.context")

        import_bytes = json.dumps(import_doc, indent=2, allow_nan=False).encode("utf-8") + b"\n"
        import_json_path.write_bytes(import_bytes)

        if out.exists() or is_reparse_or_link(out):
            raise DonorFileImportError(
                "output", f"Output directory appeared concurrently: {out.name}"
            )
        nested_run_dir.rename(out)
    except ConversionError as error:
        raise DonorFileImportError("budget", str(error)) from error
    finally:
        if outer_staging.exists():
            shutil.rmtree(outer_staging, ignore_errors=True)

    output_abs = out.absolute()
    return {
        "ok": True,
        "import": str(output_abs / "donor-import.json"),
        "skeleton": str(output_abs / "skeleton.json") if import_doc["skeleton"] is not None else None,
        "exterior": str(output_abs / "exterior.glb"),
        "cockpit": str(output_abs / "cockpit.glb") if cockpit_entry is not None else None,
    }
