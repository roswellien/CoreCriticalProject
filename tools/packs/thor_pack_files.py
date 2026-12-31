"""Filesystem safety, strict JSON I/O, tree scanning, and verified copy helpers for Thor packs."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
from typing import Any

MAX_JSON_BYTES = 2 * 1024 * 1024
MAX_PACK_BYTES = 16 * 1024**3
COPY_CHUNK_BYTES = 1024 * 1024
MIN_DISK_HEADROOM_BYTES = 1024 * 1024

_WINDOWS_RESERVED_DEVICE = re.compile(
    r"(?:CON|CONIN\$|CONOUT\$|PRN|AUX|NUL|COM[0-9\u00b9\u00b2\u00b3]|LPT[0-9\u00b9\u00b2\u00b3])\Z",
    re.IGNORECASE,
)


def _is_reparse_point(path: Path) -> bool:
    """Return True if path is a symlink, junction, or Windows reparse point."""
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    if reparse_flag:
        try:
            entry_stat = os.lstat(path)
        except OSError:
            return False
        if getattr(entry_stat, "st_file_attributes", 0) & reparse_flag:
            return True
    return False


def _reject_links(path: Path) -> None:
    """Fail closed if path or any existing ancestor is a link or reparse point."""
    absolute = path.absolute()
    for item in (absolute, *absolute.parents):
        if _is_reparse_point(item):
            raise ValueError(f"Links and reparse points are not allowed: {item}")


def _validate_relative_path(relative_path: Any) -> str:
    """Validate a pack-relative POSIX path matching launcher PackStorage rules."""
    if (
        not isinstance(relative_path, str)
        or not relative_path
        or len(relative_path) > 240
        or "\\" in relative_path
        or Path(relative_path).is_absolute()
    ):
        raise ValueError(f"Invalid relative pack path: {relative_path!r}")
    for segment in relative_path.split("/"):
        if (
            not segment
            or segment in (".", "..")
            or segment[-1] in ". "
            or any(ord(ch) < 32 or ch in '<>:"|?*' for ch in segment)
            or _WINDOWS_RESERVED_DEVICE.fullmatch(segment.split(".", 1)[0])
        ):
            raise ValueError(f"Unsafe relative pack path: {relative_path!r}")
    return relative_path


def _unique_json_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    """Reject duplicate keys while decoding JSON objects."""
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str) -> Any:
    """Reject non-standard JSON constants (NaN, Infinity, -Infinity)."""
    raise ValueError(f"Non-finite JSON constant is not allowed: {token!r}")


def _read_bounded_bytes(path: Path, max_bytes: int, label: str) -> bytes:
    """Read a regular file up to max_bytes, checking size before and during read."""
    _reject_links(path)
    if not path.is_file():
        raise FileNotFoundError(f"Missing {label}: {path}")
    stat_size = path.stat().st_size
    if stat_size > max_bytes:
        raise ValueError(f"{label} exceeds {max_bytes} byte limit: {stat_size}")
    chunks: list[bytes] = []
    total = 0
    with path.open("rb") as stream:
        while chunk := stream.read(min(COPY_CHUNK_BYTES, max_bytes + 1 - total)):
            total += len(chunk)
            if total > max_bytes:
                raise ValueError(f"{label} exceeds {max_bytes} byte limit")
            chunks.append(chunk)
    return chunks[0] if len(chunks) == 1 else b"".join(chunks)


def _read_strict_json(path: Path, label: str) -> Any:
    """Read a bounded UTF-8 JSON file, rejecting links, duplicate keys, and NaN/Infinity."""
    raw = _read_bounded_bytes(path, MAX_JSON_BYTES, label)
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{label} is not valid UTF-8") from exc
    return json.loads(
        text,
        object_pairs_hook=_unique_json_pairs,
        parse_constant=_reject_json_constant,
    )


def _serialize_canonical_json(data: Any) -> bytes:
    """Serialize JSON deterministically with sorted keys and LF line endings."""
    encoded = json.dumps(data, indent=2, sort_keys=True, allow_nan=False) + "\n"
    raw = encoded.encode("utf-8")
    if len(raw) > MAX_JSON_BYTES:
        raise ValueError(f"Serialized JSON exceeds {MAX_JSON_BYTES} byte limit: {len(raw)}")
    return raw


def _hash_and_size_file(path: Path) -> tuple[str, int]:
    """Stream a file to compute its SHA-256 hex digest and exact byte length."""
    _reject_links(path)
    if not path.is_file():
        raise FileNotFoundError(f"Expected regular file: {path}")
    expected_stat_size = path.stat().st_size
    hasher = hashlib.sha256()
    total_bytes = 0
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(COPY_CHUNK_BYTES)
            if not chunk:
                break
            hasher.update(chunk)
            total_bytes += len(chunk)
    if total_bytes != expected_stat_size:
        raise ValueError(f"File size changed while reading: {path}")
    return hasher.hexdigest(), total_bytes


def _scan_pack_tree(root: Path) -> set[str]:
    """Walk a pack directory, rejecting links, case collisions, and non-regular files.

    Returns the exact set of on-disk POSIX relative file paths.
    """
    _reject_links(root)
    if not root.is_dir():
        raise FileNotFoundError(f"Pack directory not found: {root}")
    root_resolved = root.resolve(strict=True)
    discovered_files: set[str] = set()

    def walk(current: Path, rel_prefix: str) -> None:
        seen_names_casefold: set[str] = set()
        entries = list(os.scandir(current))
        if rel_prefix and not entries:
            raise ValueError(f"Unexpected empty directory in pack tree: {rel_prefix}")
        for entry in entries:
            folded = entry.name.casefold()
            if folded in seen_names_casefold:
                raise ValueError(
                    f"Case-colliding directory entry in {current}: {entry.name!r}"
                )
            seen_names_casefold.add(folded)

            entry_path = Path(entry.path)
            if _is_reparse_point(entry_path):
                raise ValueError(f"Links and reparse points are not allowed: {entry_path}")

            rel_posix = f"{rel_prefix}/{entry.name}" if rel_prefix else entry.name
            _validate_relative_path(rel_posix)

            resolved_entry = entry_path.resolve(strict=True)
            if not resolved_entry.is_relative_to(root_resolved):
                raise ValueError(f"Path escapes pack root: {entry_path}")

            if entry.is_dir(follow_symlinks=False):
                walk(entry_path, rel_posix)
            elif entry.is_file(follow_symlinks=False):
                discovered_files.add(rel_posix)
            else:
                raise ValueError(f"Unsupported non-regular filesystem entry: {entry_path}")

    walk(root, "")
    return discovered_files


def _resolve_nonexistent_path(path: Path) -> Path:
    """Resolve an output path that does not exist yet via its nearest existing ancestor."""
    absolute = path.absolute()
    tail_parts: list[str] = []
    current = absolute
    while not current.exists():
        tail_parts.append(current.name)
        parent = current.parent
        if parent == current:
            break
        current = parent
    resolved_ancestor = current.resolve(strict=True)
    for part in reversed(tail_parts):
        resolved_ancestor = resolved_ancestor / part
    return resolved_ancestor


def _validate_output_target(
    output_dir: Path,
    source_dir: Path,
    fit_dir: Path,
    required_bytes: int,
) -> None:
    """Ensure OUTPUT is unused, link-free, non-overlapping, and has sufficient disk space."""
    _reject_links(output_dir)
    if output_dir.exists() or _is_reparse_point(output_dir):
        raise FileExistsError(f"Output directory already exists: {output_dir}")

    source_resolved = source_dir.resolve(strict=True)
    fit_resolved = fit_dir.resolve(strict=True)
    output_resolved = _resolve_nonexistent_path(output_dir)

    for label, other in (("source", source_resolved), ("fit", fit_resolved)):
        if (
            output_resolved == other
            or output_resolved.is_relative_to(other)
            or other.is_relative_to(output_resolved)
        ):
            raise ValueError(f"Output directory must not overlap {label} directory")

    # Find the nearest existing ancestor to query available disk space.
    disk_probe = output_dir.absolute().parent
    while not disk_probe.exists():
        parent = disk_probe.parent
        if parent == disk_probe:
            break
        disk_probe = parent
    _reject_links(disk_probe)

    headroom = max(MIN_DISK_HEADROOM_BYTES, required_bytes // 100)
    needed_bytes = required_bytes + headroom
    free_bytes = shutil.disk_usage(disk_probe).free
    if free_bytes < needed_bytes:
        raise OSError(
            f"Insufficient disk space at {disk_probe}: "
            f"need {needed_bytes} bytes, only {free_bytes} bytes free"
        )


def _copy_verified_file(
    src_path: Path,
    dst_path: Path,
    expected_sha256: str,
    expected_bytes: int,
) -> None:
    """Copy a file in chunks while verifying its exact byte count and SHA-256 digest."""
    _reject_links(src_path)
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    _reject_links(dst_path.parent)

    hasher = hashlib.sha256()
    copied_bytes = 0
    with src_path.open("rb") as reader, dst_path.open("xb") as writer:
        while True:
            chunk = reader.read(COPY_CHUNK_BYTES)
            if not chunk:
                break
            hasher.update(chunk)
            writer.write(chunk)
            copied_bytes += len(chunk)

    actual_sha = hasher.hexdigest()
    if copied_bytes != expected_bytes:
        raise ValueError(
            f"Byte count changed during copy of {src_path}: "
            f"expected {expected_bytes}, copied {copied_bytes}"
        )
    if actual_sha != expected_sha256:
        raise ValueError(
            f"SHA-256 changed during copy of {src_path}: "
            f"expected {expected_sha256}, copied {actual_sha}"
        )


def _write_verified_bytes(dst_path: Path, data: bytes, expected_sha256: str) -> None:
    """Write brand-new bytes exclusively and confirm digest matches before writing."""
    actual_sha = hashlib.sha256(data).hexdigest()
    if actual_sha != expected_sha256:
        raise ValueError(
            f"SHA-256 mismatch before writing {dst_path}: "
            f"expected {expected_sha256}, got {actual_sha}"
        )
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    _reject_links(dst_path.parent)
    with dst_path.open("xb") as writer:
        written = writer.write(data)
    if written != len(data):
        raise OSError(f"Short write to {dst_path}: wrote {written} of {len(data)} bytes")
