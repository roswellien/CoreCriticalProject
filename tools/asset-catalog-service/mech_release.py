"""Fail-closed publication and deploy gate for the official MW3 Remastered Models pack.

This module governs only the official full-roster MW3 Remastered Models store archive
(not third-party add-ons). The archive lock below is reviewed and pinned explicitly;
there is no automatic regeneration, bypass, version exception, or trust in archive
metadata. Updating the lock requires a deliberate code review comparing #1144
pack_store.verify against the independent R4 authoring baseline.

Two independent locks and publication boundaries are enforced here:
1. Protected website publication (R2 bucket ``core-critical-playtests``): governed by the
   independent protected-only archive lock (``PROTECTED_MECH_RELEASE``, 1.5.7). Streams the
   source archive into a private temporary snapshot and verifies exact bytes and SHA-256
   before any remote write, uploads via immutable multipart with conditional completion
   (``IfNoneMatch="*"``) and abort-on-failure, stream-verifies the remote ``GET`` body and
   strong ETag against the pin, and promotes the approved row onto ``packs/2026-10-21-r1`` /
   ``packs/2026-10-21-r2`` listings with ``IfMatch`` ETags. It carries no public catalog
   metadata and cannot publish to the public signed catalog.
2. Signed asset catalog deploy gate (invoked by ``wrangler.json`` ``build.command``):
   validates ``assets/channels/playtest/catalog.json`` against ``OFFICIAL_MECH_RELEASE``
   (1.5.6) before Wrangler can deploy.
"""

from __future__ import annotations

import base64
import hashlib
import hmac
import json
import re
import sys
import tempfile
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Protocol
from urllib.parse import unquote, urlsplit

from mech_release_locks import (
    OFFICIAL_MECH_RELEASE as OFFICIAL_MECH_RELEASE,
    PROTECTED_MECH_RELEASE as PROTECTED_MECH_RELEASE,
    MechReleaseLock as MechReleaseLock,
    ProtectedMechReleaseLock as ProtectedMechReleaseLock,
)

DEFAULT_CATALOG_PATH = Path("assets/channels/playtest/catalog.json")
ALLOWED_LISTING_PREFIXES: tuple[str, ...] = (
    "packs/2026-10-21-r1",
    "packs/2026-10-21-r2",
)
STREAM_CHUNK_SIZE = 1024 * 1024  # 1 MiB streaming buffer
MULTIPART_PART_SIZE = 64 * 1024 * 1024  # 64 MiB parts (above S3/R2 5 MiB minimum)
OFFICIAL_ARCHIVE_NAME_PREFIX = "mw3-remastered-models-"


class MechReleaseError(RuntimeError):
    """Base error for fail-closed MW3 Remastered Models release checks."""


class ReleaseVerificationError(MechReleaseError):
    """Raised when local, remote, or listing bytes do not match the pinned release."""


class ExistingObjectError(MechReleaseError):
    """Raised when attempting to upload to an archive key that already exists."""


class CatalogDriftError(MechReleaseError):
    """Raised when the signed catalog envelope or payload drifts from the pinned lock."""


class StreamingBody(Protocol):
    """Minimal subset of boto3's StreamingBody used for streaming verification."""

    def read(self, amt: int | None = None) -> bytes: ...


class S3CompatibleClient(Protocol):
    """Injected boto3-compatible S3/R2 client interface."""

    def head_object(self, **kwargs: Any) -> Mapping[str, Any]: ...

    def create_multipart_upload(self, **kwargs: Any) -> Mapping[str, Any]: ...

    def upload_part(self, **kwargs: Any) -> Mapping[str, Any]: ...

    def complete_multipart_upload(self, **kwargs: Any) -> Mapping[str, Any]: ...

    def abort_multipart_upload(self, **kwargs: Any) -> Mapping[str, Any]: ...

    def get_object(self, **kwargs: Any) -> Mapping[str, Any]: ...

    def put_object(self, **kwargs: Any) -> Mapping[str, Any]: ...


@dataclass(frozen=True, slots=True)
class RemoteVerificationResult:
    """Outcome of stream-verifying the published archive via remote GET."""

    bucket: str
    key: str
    bytes: int
    sha256: str
    etag: str | None


@dataclass(frozen=True, slots=True)
class ListingPromotionResult:
    """Outcome of promoting the pinned mech entry on one approved listing prefix."""

    prefix: str
    updated_keys: tuple[str, ...]
    unchanged_keys: tuple[str, ...]


@dataclass(frozen=True, slots=True)
class ProtectedReleaseResult:
    """Outcome of the full protected-site upload, verification, and listing promotion."""

    archive_etag: str | None
    remote_verification: RemoteVerificationResult
    listing_results: tuple[ListingPromotionResult, ...]


def _is_exact_int(value: Any) -> bool:
    """Return True only for plain ints (rejecting bools, which subclass int)."""
    return type(value) is int


def _normalize_strong_etag(etag: Any) -> str | None:
    """Return the unquoted strong ETag, or None when missing or weak."""
    if not isinstance(etag, str):
        return None
    trimmed = etag.strip()
    if not trimmed or trimmed.startswith(("W/", "w/")):
        return None
    if len(trimmed) >= 2 and trimmed[0] == '"' and trimmed[-1] == '"':
        trimmed = trimmed[1:-1]
    return trimmed or None


def _strict_object_pairs_hook(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    """Reject duplicate JSON keys and case-folded alias keys."""
    result: dict[str, Any] = {}
    seen_folded: dict[str, str] = {}
    for key, value in pairs:
        folded = key.casefold()
        if key in result:
            raise CatalogDriftError(f"Duplicate JSON key: {key!r}")
        if folded in seen_folded:
            raise CatalogDriftError(
                f"Case-aliased JSON keys: {seen_folded[folded]!r} and {key!r}"
            )
        seen_folded[folded] = key
        result[key] = value
    return result


def _reject_json_constant(token: str) -> Any:
    raise CatalogDriftError(f"Non-standard JSON constant not allowed: {token!r}")


def _strict_json_loads(text: str, *, context: str) -> Any:
    try:
        return json.loads(
            text,
            object_pairs_hook=_strict_object_pairs_hook,
            parse_constant=_reject_json_constant,
        )
    except json.JSONDecodeError as exc:
        raise CatalogDriftError(f"Invalid JSON in {context}: {exc}") from exc


def _is_not_found_error(exc: BaseException) -> bool:
    """Identify S3/R2 404/NoSuchKey responses without swallowing auth or network errors."""
    response = getattr(exc, "response", None)
    if not isinstance(response, Mapping):
        return False
    error_info = response.get("Error")
    code = str(error_info.get("Code", "")) if isinstance(error_info, Mapping) else ""
    metadata = response.get("ResponseMetadata")
    status = metadata.get("HTTPStatusCode") if isinstance(metadata, Mapping) else None
    return code in {"404", "NoSuchKey", "NotFound"} or status == 404


def _remote_object_exists(client: S3CompatibleClient, bucket: str, key: str) -> bool:
    try:
        client.head_object(Bucket=bucket, Key=key)
    except Exception as exc:
        if _is_not_found_error(exc):
            return False
        raise
    return True


def _read_streaming_body(body: StreamingBody, *, max_bytes: int | None = None) -> bytes:
    chunks: list[bytes] = []
    total = 0
    try:
        while True:
            chunk = body.read(STREAM_CHUNK_SIZE)
            if not chunk:
                break
            total += len(chunk)
            if max_bytes is not None and total > max_bytes:
                raise ReleaseVerificationError(
                    f"Remote object exceeded maximum expected size ({max_bytes} bytes)"
                )
            chunks.append(chunk)
    finally:
        close = getattr(body, "close", None)
        if callable(close):
            close()
    return b"".join(chunks)


def _stage_verified_snapshot(
    source_path: Path,
    snapshot_path: Path,
    lock: ProtectedMechReleaseLock | MechReleaseLock,
) -> None:
    """Copy source into a private temp snapshot while verifying exact size and SHA-256."""
    if not source_path.is_file():
        raise ReleaseVerificationError(
            f"Archive source does not exist or is not a file: {source_path}"
        )

    hasher = hashlib.sha256()
    total_bytes = 0
    with source_path.open("rb") as src, snapshot_path.open("wb") as dst:
        while True:
            chunk = src.read(STREAM_CHUNK_SIZE)
            if not chunk:
                break
            total_bytes += len(chunk)
            if total_bytes > lock.bytes:
                raise ReleaseVerificationError(
                    f"Archive exceeds pinned size of {lock.bytes} bytes; refusing upload"
                )
            hasher.update(chunk)
            dst.write(chunk)
        dst.flush()

    digest = hasher.hexdigest()
    if total_bytes != lock.bytes or not hmac.compare_digest(digest, lock.sha256):
        raise ReleaseVerificationError(
            f"Local archive does not match pinned {lock.version} lock: "
            f"got {total_bytes} bytes / {digest}, "
            f"expected {lock.bytes} bytes / {lock.sha256}"
        )


def _upload_snapshot_multipart(
    client: S3CompatibleClient,
    snapshot_path: Path,
    lock: ProtectedMechReleaseLock | MechReleaseLock,
) -> str | None:
    """Upload the verified temp snapshot immutably with conditional completion and abort on error."""
    if _remote_object_exists(client, lock.bucket, lock.key):
        raise ExistingObjectError(
            f"Refusing to overwrite existing archive key s3://{lock.bucket}/{lock.key}"
        )

    created = client.create_multipart_upload(
        Bucket=lock.bucket,
        Key=lock.key,
        ContentType="application/octet-stream",
        CacheControl="public, max-age=31536000, immutable",
        ContentDisposition=f'attachment; filename="{lock.filename}"',
    )
    upload_id = created.get("UploadId") if isinstance(created, Mapping) else None
    if not isinstance(upload_id, str) or not upload_id:
        raise ReleaseVerificationError("create_multipart_upload did not return a valid UploadId")

    parts: list[dict[str, Any]] = []
    uploaded_bytes = 0
    uploaded_hash = hashlib.sha256()
    try:
        with snapshot_path.open("rb") as snapshot:
            part_number = 0
            while True:
                chunk = snapshot.read(MULTIPART_PART_SIZE)
                if not chunk:
                    break
                part_number += 1
                uploaded_bytes += len(chunk)
                uploaded_hash.update(chunk)
                part_response = client.upload_part(
                    Bucket=lock.bucket,
                    Key=lock.key,
                    UploadId=upload_id,
                    PartNumber=part_number,
                    Body=chunk,
                )
                etag = part_response.get("ETag") if isinstance(part_response, Mapping) else None
                if not isinstance(etag, str) or not etag:
                    raise ReleaseVerificationError(
                        f"upload_part {part_number} did not return a valid ETag"
                    )
                parts.append({"PartNumber": part_number, "ETag": etag})

        if (
            not parts
            or uploaded_bytes != lock.bytes
            or not hmac.compare_digest(uploaded_hash.hexdigest(), lock.sha256)
        ):
            raise ReleaseVerificationError(
                "Private snapshot changed during multipart upload; aborting"
            )

        completed = client.complete_multipart_upload(
            Bucket=lock.bucket,
            Key=lock.key,
            UploadId=upload_id,
            MultipartUpload={"Parts": parts},
            IfNoneMatch="*",
        )
    except BaseException:
        client.abort_multipart_upload(
            Bucket=lock.bucket,
            Key=lock.key,
            UploadId=upload_id,
        )
        raise

    etag = completed.get("ETag") if isinstance(completed, Mapping) else None
    return etag if isinstance(etag, str) and etag else None


def verify_remote_archive(client: S3CompatibleClient) -> RemoteVerificationResult:
    """Stream-verify the remote GET body of the pinned protected archive against the exact lock."""
    lock = PROTECTED_MECH_RELEASE
    response = client.get_object(Bucket=lock.bucket, Key=lock.key)
    body = response.get("Body") if isinstance(response, Mapping) else None
    if body is None or not hasattr(body, "read"):
        raise ReleaseVerificationError("Remote get_object response missing streaming Body")

    hasher = hashlib.sha256()
    total_bytes = 0
    try:
        while True:
            chunk = body.read(STREAM_CHUNK_SIZE)
            if not chunk:
                break
            total_bytes += len(chunk)
            if total_bytes > lock.bytes:
                raise ReleaseVerificationError(
                    f"Remote archive exceeds pinned size of {lock.bytes} bytes"
                )
            hasher.update(chunk)
    finally:
        close = getattr(body, "close", None)
        if callable(close):
            close()

    digest = hasher.hexdigest()
    if total_bytes != lock.bytes or not hmac.compare_digest(digest, lock.sha256):
        raise ReleaseVerificationError(
            f"Remote archive body does not match pinned {lock.version} lock: "
            f"got {total_bytes} bytes / {digest}, "
            f"expected {lock.bytes} bytes / {lock.sha256}"
        )

    etag = response.get("ETag")
    if lock.etag is not None:
        normalized_etag = _normalize_strong_etag(etag)
        if normalized_etag is None or not hmac.compare_digest(normalized_etag, lock.etag):
            raise ReleaseVerificationError(
                f"Remote archive ETag does not match pinned {lock.version} lock: "
                f"got {etag!r}, expected {lock.etag!r}"
            )
    return RemoteVerificationResult(
        bucket=lock.bucket,
        key=lock.key,
        bytes=total_bytes,
        sha256=digest,
        etag=etag if isinstance(etag, str) and etag else None,
    )


def publish_mech_archive(
    client: S3CompatibleClient,
    source_path: Path | str,
    *,
    temp_dir: Path | str | None = None,
) -> tuple[str | None, RemoteVerificationResult]:
    """Verify source on a private snapshot, upload immutably, and stream-verify remote GET."""
    lock = PROTECTED_MECH_RELEASE
    archive_etag = _stage_and_upload_archive(client, Path(source_path), lock, temp_dir=temp_dir)
    verification = verify_remote_archive(client)
    return archive_etag, verification


def _stage_and_upload_archive(
    client: S3CompatibleClient,
    source_path: Path,
    lock: ProtectedMechReleaseLock | MechReleaseLock,
    *,
    temp_dir: Path | str | None = None,
) -> str | None:
    # Copy to a private temp directory so the bytes we hash are the exact bytes we upload.
    with tempfile.TemporaryDirectory(prefix="mw3-mech-release-", dir=temp_dir) as work_dir:
        snapshot_path = Path(work_dir) / lock.filename
        _stage_verified_snapshot(source_path, snapshot_path, lock)
        return _upload_snapshot_multipart(client, snapshot_path, lock)


def _validate_listing_prefixes(listing_prefixes: Sequence[str]) -> tuple[str, ...]:
    if not listing_prefixes:
        raise ReleaseVerificationError("At least one approved listing prefix is required")
    seen: set[str] = set()
    validated: list[str] = []
    for prefix in listing_prefixes:
        if prefix not in ALLOWED_LISTING_PREFIXES:
            raise ReleaseVerificationError(
                f"Disallowed listing prefix {prefix!r}; "
                f"only {ALLOWED_LISTING_PREFIXES} may be updated"
            )
        if prefix in seen:
            raise ReleaseVerificationError(f"Duplicate listing prefix: {prefix!r}")
        seen.add(prefix)
        validated.append(prefix)
    return tuple(validated)


def _update_sha256sums(
    existing_text: str,
    lock: ProtectedMechReleaseLock | MechReleaseLock,
) -> tuple[str, bool]:
    newline = "\r\n" if "\r\n" in existing_text else "\n"
    approved_line = lock.protected_listing_checksum_line()
    exact_matches = 0
    for raw_line in existing_text.splitlines():
        stripped = raw_line.strip()
        if not stripped:
            continue
        parts = stripped.split(None, 1)
        if len(parts) != 2:
            if lock.filename in stripped or lock.key in stripped:
                raise ReleaseVerificationError(
                    f"Conflicting SHA256SUMS.txt line for {lock.key}: {raw_line!r}"
                )
            continue
        digest, name = parts[0], parts[1].lstrip("*")
        basename = name.rsplit("/", 1)[-1]
        if (
            name in {lock.key, lock.filename}
            or basename == lock.filename
            or digest.lower() == lock.sha256
        ):
            if raw_line == approved_line:
                exact_matches += 1
                continue
            raise ReleaseVerificationError(
                f"Conflicting SHA256SUMS.txt entry for {lock.key}: {raw_line!r}"
            )
    if exact_matches > 1:
        raise ReleaseVerificationError(
            f"Duplicate SHA256SUMS.txt entries exist for {lock.key}"
        )
    if exact_matches == 1:
        return existing_text, False
    if not existing_text:
        return approved_line + newline, True
    suffix = existing_text if existing_text.endswith(("\n", "\r\n")) else existing_text + newline
    return approved_line + newline + suffix, True


def _update_packs_json(
    existing_text: str,
    lock: ProtectedMechReleaseLock | MechReleaseLock,
) -> tuple[str, bool]:
    try:
        data = _strict_json_loads(existing_text, context="packs.json")
    except CatalogDriftError as exc:
        raise ReleaseVerificationError(str(exc)) from exc

    if not isinstance(data, dict) or not isinstance(data.get("packs"), list):
        raise ReleaseVerificationError("packs.json must be a JSON object with a 'packs' list")

    packs = data["packs"]
    approved_row = lock.protected_listing_json_row()
    exact_matches = 0
    for row in packs:
        if not isinstance(row, dict):
            continue
        row_sha = row.get("sha256")
        matches_release = (
            row.get("file") == lock.filename
            or row.get("filename") == lock.filename
            or row.get("key") == lock.key
            or row.get("url") == lock.protected_site_url
            or (isinstance(row_sha, str) and row_sha.lower() == lock.sha256)
            or (row.get("id") == lock.pack_id and row.get("version") == lock.version)
        )
        if not matches_release:
            continue
        if set(row.keys()) == set(approved_row.keys()) and all(
            row[k] == v and type(row[k]) is type(v) for k, v in approved_row.items()
        ):
            exact_matches += 1
        else:
            raise ReleaseVerificationError(
                "Conflicting packs.json entry already exists for official mech release"
            )

    if exact_matches > 1:
        raise ReleaseVerificationError(
            "Duplicate packs.json entries exist for official mech release"
        )
    if exact_matches == 1:
        return existing_text, False

    packs.insert(0, approved_row)
    return json.dumps(data, indent=2) + "\n", True


def _update_index_html(
    existing_text: str,
    lock: ProtectedMechReleaseLock | MechReleaseLock,
) -> tuple[str, bool]:
    newline = "\r\n" if "\r\n" in existing_text else "\n"
    tbody_match = re.search(
        r"(<tbody\b[^>]*>)(.*?)(</tbody>)",
        existing_text,
        flags=re.IGNORECASE | re.DOTALL,
    )
    if tbody_match is None:
        raise ReleaseVerificationError("Unsupported index.html layout: expected <tbody>...</tbody>")

    approved_row = lock.protected_listing_html_table_row()
    exact_matches = 0
    version_marker = f"Version {lock.version}"
    for tr_match in re.finditer(
        r"<tr\b[^>]*>.*?</tr>",
        existing_text,
        flags=re.IGNORECASE | re.DOTALL,
    ):
        tr_html = tr_match.group(0)
        if tr_html == approved_row:
            if not (
                tbody_match.start(2) <= tr_match.start()
                and tr_match.end() <= tbody_match.end(2)
            ):
                raise ReleaseVerificationError(
                    "Official mech index.html row found outside <tbody>"
                )
            exact_matches += 1
            continue
        is_release_row = (
            lock.filename in tr_html
            or lock.key in tr_html
            or lock.protected_site_url in tr_html
            or (lock.name in tr_html and version_marker in tr_html)
        )
        if is_release_row:
            raise ReleaseVerificationError(
                "Conflicting index.html entry already exists for official mech release"
            )

    remainder = existing_text.replace(approved_row, "")
    if (
        lock.filename in remainder
        or lock.key in remainder
        or lock.protected_site_url in remainder
    ):
        raise ReleaseVerificationError(
            "Conflicting index.html reference already exists for official mech release"
        )

    if exact_matches > 1:
        raise ReleaseVerificationError(
            "Duplicate index.html entries exist for official mech release"
        )
    if exact_matches == 1:
        return existing_text, False

    insert_at = tbody_match.end(1)
    updated = existing_text[:insert_at] + newline + approved_row + existing_text[insert_at:]
    return updated, True


def _fetch_live_listing(client: S3CompatibleClient, bucket: str, key: str) -> tuple[str, str]:
    response = client.get_object(Bucket=bucket, Key=key)
    if not isinstance(response, Mapping):
        raise ReleaseVerificationError(f"Invalid get_object response for listing {key}")
    etag = response.get("ETag")
    if not isinstance(etag, str) or not etag:
        raise ReleaseVerificationError(f"Listing {key} response missing required ETag for IfMatch")
    body = response.get("Body")
    if body is None or not hasattr(body, "read"):
        raise ReleaseVerificationError(f"Listing {key} response missing readable Body")
    raw_bytes = _read_streaming_body(body)
    try:
        return raw_bytes.decode("utf-8"), etag
    except UnicodeDecodeError as exc:
        raise ReleaseVerificationError(f"Listing {key} is not valid UTF-8: {exc}") from exc


def promote_protected_listings(
    client: S3CompatibleClient,
    *,
    listing_prefixes: Sequence[str] = ALLOWED_LISTING_PREFIXES,
) -> tuple[RemoteVerificationResult, tuple[ListingPromotionResult, ...]]:
    """Verify remote archive GET body, then idempotently prepend approved rows on R1/R2 listings."""
    lock = PROTECTED_MECH_RELEASE
    prefixes = _validate_listing_prefixes(listing_prefixes)

    # Stream-verify the remote archive body against the pin before reading or writing any listing.
    remote_verification = verify_remote_archive(client)

    planned_writes: list[tuple[str, str, bytes, str, str]] = []
    unchanged_by_prefix: dict[str, list[str]] = {prefix: [] for prefix in prefixes}
    updated_by_prefix: dict[str, list[str]] = {prefix: [] for prefix in prefixes}

    listing_specs = (
        ("index.html", "text/html; charset=utf-8", _update_index_html),
        ("packs.json", "application/json; charset=utf-8", _update_packs_json),
        ("SHA256SUMS.txt", "text/plain; charset=utf-8", _update_sha256sums),
    )

    # Read and validate all live listings before issuing any put_object write.
    for prefix in prefixes:
        for filename, content_type, updater in listing_specs:
            key = f"{prefix}/{filename}"
            existing_text, etag = _fetch_live_listing(client, lock.bucket, key)
            new_text, changed = updater(existing_text, lock)
            if changed:
                planned_writes.append((prefix, key, new_text.encode("utf-8"), content_type, etag))
            else:
                unchanged_by_prefix[prefix].append(key)

    for prefix, key, payload_bytes, content_type, etag in planned_writes:
        client.put_object(
            Bucket=lock.bucket,
            Key=key,
            Body=payload_bytes,
            ContentType=content_type,
            CacheControl="no-store",
            IfMatch=etag,
        )
        updated_by_prefix[prefix].append(key)

    results = tuple(
        ListingPromotionResult(
            prefix=prefix,
            updated_keys=tuple(updated_by_prefix[prefix]),
            unchanged_keys=tuple(unchanged_by_prefix[prefix]),
        )
        for prefix in prefixes
    )
    return remote_verification, results


def publish_protected_release(
    client: S3CompatibleClient,
    source_path: Path | str,
    *,
    listing_prefixes: Sequence[str] = ALLOWED_LISTING_PREFIXES,
    temp_dir: Path | str | None = None,
) -> ProtectedReleaseResult:
    """End-to-end fail-closed publication: snapshot verify, immutable upload, remote GET, listings."""
    lock = PROTECTED_MECH_RELEASE
    prefixes = _validate_listing_prefixes(listing_prefixes)
    archive_etag = _stage_and_upload_archive(client, Path(source_path), lock, temp_dir=temp_dir)
    remote_verification, listing_results = promote_protected_listings(
        client,
        listing_prefixes=prefixes,
    )
    return ProtectedReleaseResult(
        archive_etag=archive_etag,
        remote_verification=remote_verification,
        listing_results=listing_results,
    )


def _decode_standard_base64_payload(payload_b64: Any) -> dict[str, Any]:
    if not isinstance(payload_b64, str) or not payload_b64:
        raise CatalogDriftError("Catalog envelope 'payload' must be a non-empty base64 string")
    if not payload_b64.isascii() or any(ch.isspace() for ch in payload_b64):
        raise CatalogDriftError("Catalog envelope 'payload' must be canonical standard base64")
    try:
        raw_bytes = base64.b64decode(payload_b64.encode("ascii"), validate=True)
    except ValueError as exc:
        raise CatalogDriftError(
            f"Catalog envelope 'payload' is not valid standard base64: {exc}"
        ) from exc
    if base64.b64encode(raw_bytes).decode("ascii") != payload_b64:
        raise CatalogDriftError("Catalog envelope 'payload' is not canonical standard base64")
    try:
        payload_text = raw_bytes.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise CatalogDriftError(f"Decoded catalog payload is not valid UTF-8: {exc}") from exc

    payload = _strict_json_loads(payload_text, context="decoded catalog payload")
    if not isinstance(payload, dict):
        raise CatalogDriftError("Decoded catalog payload must be a JSON object")
    return payload


def _reject_official_namespace_reuse(entry: Mapping[str, Any], lock: MechReleaseLock) -> None:
    archive = entry.get("archive")
    if not isinstance(archive, Mapping):
        return

    reserved_prefixes = (
        lock.release_prefix.casefold(),
        PROTECTED_MECH_RELEASE.release_prefix.casefold(),
    )
    reserved_sha256s = (
        lock.sha256.casefold(),
        PROTECTED_MECH_RELEASE.sha256.casefold(),
    )

    filename = archive.get("filename")
    if isinstance(filename, str):
        folded_name = filename.strip().casefold()
        if (
            folded_name == lock.filename.casefold()
            or folded_name == PROTECTED_MECH_RELEASE.filename.casefold()
            or folded_name.startswith(OFFICIAL_ARCHIVE_NAME_PREFIX)
        ):
            raise CatalogDriftError(
                f"Unrelated entry {entry.get('id')!r} reuses official mech filename {filename!r}"
            )

    url = archive.get("url")
    if isinstance(url, str):
        parsed_path = urlsplit(url).path
        for candidate in (parsed_path, unquote(parsed_path)):
            norm_path = candidate.lstrip("/").casefold()
            for release_prefix in reserved_prefixes:
                if norm_path == release_prefix or norm_path.startswith(f"{release_prefix}/"):
                    raise CatalogDriftError(
                        f"Unrelated entry {entry.get('id')!r} reuses official release path {url!r}"
                    )
            basename = norm_path.rsplit("/", 1)[-1]
            if (
                basename == lock.filename.casefold()
                or basename == PROTECTED_MECH_RELEASE.filename.casefold()
                or basename.startswith(OFFICIAL_ARCHIVE_NAME_PREFIX)
            ):
                raise CatalogDriftError(
                    f"Unrelated entry {entry.get('id')!r} reuses official mech archive URL {url!r}"
                )

    sha256 = archive.get("sha256")
    if isinstance(sha256, str) and sha256.casefold() in reserved_sha256s:
        raise CatalogDriftError(
            f"Unrelated entry {entry.get('id')!r} reuses official mech archive SHA-256"
        )


def _validate_official_entry(entry: Mapping[str, Any], lock: MechReleaseLock) -> None:
    if entry.get("id") != lock.pack_id:
        raise CatalogDriftError(
            f"Expected official pack id {lock.pack_id!r}, got {entry.get('id')!r}"
        )
    if entry.get("game_id") != lock.game_id:
        raise CatalogDriftError(
            f"Expected game_id {lock.game_id!r}, got {entry.get('game_id')!r}"
        )
    if entry.get("version") != lock.version:
        raise CatalogDriftError(
            f"Expected version {lock.version!r}, got {entry.get('version')!r}"
        )

    # Keep every supported predecessor eligible for the same signed upgrade.
    if entry.get("minimum_runtime_version") != "1.0.72":
        raise CatalogDriftError("Official mech minimum runtime changed")
    if entry.get("installed_manifest_sha256s") != [
        "1960eae900483b570f0ec2c91743068be0dc9b152ac96122f5c6fe2070e361a6",
        "269961f27e218e6887e124ec983d703c90c415d9ab4458d7814d973f8ad0543c",
        "25a8c05dcb9b0e8c5fb8e4290386aefb6deb4d8d6b06d2ba3b298150bb29ed1b",
        "0ae652e865ea0c6088e45dcfa81e1b377c6164eb0c97f41b06dd06098c9caadb",
        "9721c44ae673be2af0f1c2e0c4b82ccec821b4d5595b459141ccb0ac0006d7db",
        "34751d60bdf9239b08702f937f8a4d804d191b66509f81aebdcb258733b9e1f2",
    ]:
        raise CatalogDriftError("Official mech upgrade lineage changed")

    archive = entry.get("archive")
    if not isinstance(archive, Mapping):
        raise CatalogDriftError("Official mech entry missing 'archive' object")

    expected_archive = {
        "filename": lock.filename,
        "url": lock.signed_catalog_url,
        "bytes": lock.bytes,
        "sha256": lock.sha256,
    }
    for field, expected_value in expected_archive.items():
        if field not in archive:
            raise CatalogDriftError(f"Official mech entry archive missing required field {field!r}")
        actual_value = archive[field]
        if isinstance(expected_value, int):
            if not _is_exact_int(actual_value) or actual_value != expected_value:
                raise CatalogDriftError(
                    f"Official mech archive {field!r} mismatch: "
                    f"got {actual_value!r}, expected {expected_value!r}"
                )
        elif actual_value != expected_value:
            raise CatalogDriftError(
                f"Official mech archive {field!r} mismatch: "
                f"got {actual_value!r}, expected {expected_value!r}"
            )

    capabilities = entry.get("bundled_runtime_capabilities")
    if not isinstance(capabilities, Mapping):
        raise CatalogDriftError(
            "Official mech entry missing 'bundled_runtime_capabilities' object"
        )
    expected_caps = dict(lock.bundled_runtime_capabilities)
    if set(capabilities.keys()) != set(expected_caps.keys()):
        raise CatalogDriftError(
            "Official mech entry bundled_runtime_capabilities keys mismatch: "
            f"got {sorted(capabilities.keys())!r}, expected {sorted(expected_caps.keys())!r}"
        )
    for cap_name, expected_level in expected_caps.items():
        actual_level = capabilities[cap_name]
        if not _is_exact_int(actual_level) or actual_level != expected_level:
            raise CatalogDriftError(
                f"Official mech capability {cap_name!r} mismatch: "
                f"got {actual_level!r}, expected {expected_level!r}"
            )


def verify_catalog_envelope_text(envelope_text: str) -> dict[str, Any]:
    """Validate a signed catalog JSON envelope text against the pinned 1.5.6 mech lock."""
    lock = OFFICIAL_MECH_RELEASE
    envelope = _strict_json_loads(envelope_text, context="catalog envelope")
    if not isinstance(envelope, dict):
        raise CatalogDriftError("Catalog envelope must be a JSON object")
    for field in ("key_id", "payload", "signature"):
        value = envelope.get(field)
        if not isinstance(value, str) or not value:
            raise CatalogDriftError(
                f"Catalog envelope missing required non-empty string field {field!r}"
            )

    payload = _decode_standard_base64_payload(envelope["payload"])
    if "packs" not in payload or not isinstance(payload["packs"], list):
        raise CatalogDriftError("Decoded catalog payload missing required 'packs' list")

    official_entries: list[dict[str, Any]] = []
    for index, entry in enumerate(payload["packs"]):
        if not isinstance(entry, dict):
            raise CatalogDriftError(f"Catalog pack entry at index {index} must be a JSON object")
        entry_id = entry.get("id")
        if not isinstance(entry_id, str) or not entry_id:
            raise CatalogDriftError(f"Catalog pack entry at index {index} missing valid 'id'")

        if entry_id.casefold() == lock.pack_id.casefold():
            if entry_id != lock.pack_id:
                raise CatalogDriftError(
                    f"Case-aliased official pack id {entry_id!r} (expected {lock.pack_id!r})"
                )
            official_entries.append(entry)
        else:
            _reject_official_namespace_reuse(entry, lock)

    if len(official_entries) == 0:
        raise CatalogDriftError(
            f"Catalog payload missing required official entry {lock.pack_id!r}"
        )
    if len(official_entries) > 1:
        raise CatalogDriftError(
            f"Catalog payload contains {len(official_entries)} entries for {lock.pack_id!r}; "
            "expected exactly 1"
        )

    _validate_official_entry(official_entries[0], lock)
    return payload


def verify_catalog_file(catalog_path: Path | str = DEFAULT_CATALOG_PATH) -> dict[str, Any]:
    """Read and validate the staged signed catalog file before Wrangler deploy."""
    path = Path(catalog_path)
    if not path.is_file():
        raise CatalogDriftError(f"Signed catalog file not found: {path}")
    try:
        text = path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        raise CatalogDriftError(f"Could not read catalog file {path}: {exc}") from exc
    return verify_catalog_envelope_text(text)


def main(argv: Sequence[str] | None = None) -> int:
    """Wrangler custom build gate entry point (defaults to assets/channels/playtest/catalog.json)."""
    args = list(sys.argv[1:] if argv is None else argv)
    if not args:
        target = DEFAULT_CATALOG_PATH
    elif len(args) == 1 and not args[0].startswith("-"):
        target = Path(args[0])
    else:
        print(
            "Usage: python mech_release.py [path/to/catalog.json]",
            file=sys.stderr,
        )
        return 2

    try:
        verify_catalog_file(target)
    except MechReleaseError as exc:
        print(f"mech_release: BLOCKED: {exc}", file=sys.stderr)
        return 1

    print(
        f"mech_release: OK ({OFFICIAL_MECH_RELEASE.pack_id} "
        f"{OFFICIAL_MECH_RELEASE.version} verified in {target})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
