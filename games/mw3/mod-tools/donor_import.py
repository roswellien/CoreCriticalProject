"""Donor import command entry point and closed request validator.

Validates the closed `donor-import-request-v1` JSON document (rejecting
duplicate keys, unknown fields, non-finite numbers, wrong versions and
non-ordinary paths) and dispatches `source_kind == "file"` to
`donor_file_import.py` and `source_kind == "mw5"` to `donor_mw5_import.py`.
Other source kinds (`mw4`, `mwo`) remain explicitly unavailable in this build.
"""

from __future__ import annotations

import json
import math
from pathlib import Path
from typing import Any

from donor_blend_scan import BlendScanError, require_ordinary_local_file
from donor_file_import import DonorFileImportError, import_donor_file
from donor_mw5_import import import_donor_mw5
from mech_model_converter.data import ConversionError, fields, number, unique_pairs

REQUEST_MAX_BYTES = 1 * 1024 * 1024
ALLOWED_SOURCE_KINDS = ("file", "mw5", "mw4", "mwo")


def _parse_plain_color_arg(raw: str | None) -> list[float] | None:
    if raw is None:
        return None
    parts = [piece.strip() for piece in raw.split(",")]
    if len(parts) != 3:
        raise DonorFileImportError(
            "arguments", "--plain-color must be three comma-separated numbers in [0, 1]."
        )
    values: list[float] = []
    for piece in parts:
        try:
            val = float(piece)
        except ValueError as error:
            raise DonorFileImportError(
                "arguments", f"--plain-color contains invalid number '{piece}'."
            ) from error
        if not math.isfinite(val) or not (0.0 <= val <= 1.0):
            raise DonorFileImportError(
                "arguments", "--plain-color values must be finite numbers in [0, 1]."
            )
        values.append(val)
    return values


def _is_absolute_local_path_text(value: str) -> bool:
    if not isinstance(value, str) or len(value) < 2 or len(value) > 32767:
        return False
    if any(ord(ch) < 32 for ch in value):
        return False
    normalized = value.replace("\\", "/")
    if normalized.startswith("//"):
        return False
    segments = normalized.split("/")
    if any(seg in (".", "..") for seg in segments):
        return False
    return Path(value).is_absolute()


def load_donor_import_request(request_path: Path) -> dict[str, Any]:
    """Read and strictly validate a `donor-import-request-v1` JSON file."""
    try:
        path = require_ordinary_local_file(Path(request_path), "donor-import")
    except BlendScanError as error:
        raise DonorFileImportError("donor-import", error.detail) from error
    if path.stat().st_size > REQUEST_MAX_BYTES:
        raise DonorFileImportError("donor-import", "Request JSON exceeds 1 MiB limit.")
    try:
        payload = json.loads(
            path.read_text(encoding="utf-8"),
            object_pairs_hook=unique_pairs,
            parse_constant=lambda val: number(float(val), str(path)),
        )
        fields(payload, ["version", "source_kind", "input", "output"], [], "donor-import")
    except (ConversionError, ValueError, UnicodeDecodeError) as error:
        raise DonorFileImportError("donor-import", str(error)) from error

    if type(payload["version"]) is not int or payload["version"] != 1:
        raise DonorFileImportError("donor-import", "Unsupported request version; expected 1.")
    source_kind = payload["source_kind"]
    if source_kind not in ALLOWED_SOURCE_KINDS:
        raise DonorFileImportError("donor-import", f"Unsupported source_kind: {source_kind!r}.")
    for field_name in ("input", "output"):
        value = payload[field_name]
        if not isinstance(value, str) or not _is_absolute_local_path_text(value):
            raise DonorFileImportError(
                "donor-import",
                f"Request field '{field_name}' must be an absolute local path without traversal.",
            )
    return payload


def run_donor_import(
    request_path: Path,
    *,
    blender: Path | None = None,
    plain_color_arg: str | None = None,
    uv_generation: str | None = None,
) -> dict[str, Any]:
    """Validate the closed request and run the appropriate donor import adapter."""
    request = load_donor_import_request(request_path)
    source_kind = request["source_kind"]
    if source_kind == "file":
        plain_color = _parse_plain_color_arg(plain_color_arg)
        return import_donor_file(
            Path(request["input"]),
            Path(request["output"]),
            blender=blender,
            plain_color=plain_color,
            uv_generation=uv_generation,
        )
    if source_kind == "mw5":
        plain_color = _parse_plain_color_arg(plain_color_arg)
        return import_donor_mw5(
            Path(request["input"]),
            Path(request["output"]),
            plain_color=plain_color,
            uv_generation=uv_generation,
            staging_parent=Path(request_path).parent,
        )
    return {
        "ok": False,
        "context": "donor-import",
        "message": f"Donor source kind '{source_kind}' is unavailable in this build.",
    }
